"""Custody of a WebView-created VM across a native installer journey."""
from __future__ import annotations

import fcntl
import json
import os
import re
import signal
import stat
import subprocess
import threading
import time
import uuid
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass
from pathlib import Path

from . import session
from .library_manifest import read_manifest
from .siliconsheep import AcceptanceError, PackagedAcceptance


class InstallProcess(subprocess.Popen[str]):
    """Observe the supervisor's exit while keeping its private group ID pinned."""

    install_claim: ExistingInstall | None = None

    def poll(self) -> int | None:
        if self.returncode is not None:
            return self.returncode
        result = os.waitid(os.P_PID, self.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
        if result is None:
            return None
        return result.si_status if result.si_code == os.CLD_EXITED else -result.si_status

    def wait(self, timeout=None) -> int:
        deadline = None if timeout is None else time.monotonic() + timeout
        while (code := self.poll()) is None:
            if deadline is not None and time.monotonic() >= deadline:
                raise subprocess.TimeoutExpired(self.args, timeout)
            time.sleep(0.02)
        # A stopped-image check, backup or restore must never race a new writer.
        # Reclaim only on the successful wait path. Cleanup must still be able
        # to drain a failed supervisor and any surviving workers.
        if code == 0 and self.install_claim is not None:
            self.install_claim.claim_stopped_disk()
            self.install_claim = None
        return code

    def reap(self) -> int:
        return super().wait(timeout=5)


def _file_id(info: os.stat_result) -> tuple[int, int]:
    return info.st_dev, info.st_ino


@contextmanager
def _defer_launch_cancellation():
    # The supervisor starts in a new session, so register it before the
    # caller can unwind. Defer Python handlers without masking child signals.
    pending = []
    handlers = {}
    if threading.current_thread() is threading.main_thread():
        for signum in (signal.SIGINT, signal.SIGTERM):
            handler = signal.getsignal(signum)
            if callable(handler):
                handlers[signum] = signal.signal(
                    signum, lambda received, frame: pending.append((received, frame)))
    try:
        yield
    finally:
        for signum, handler in handlers.items():
            signal.signal(signum, handler)
        if pending:
            signum, frame = pending[0]
            handlers[signum](signum, frame)


class ExistingInstall:
    """Reserve the bundle and pin the private disk for the entire journey.

    The engine takes the exclusive image flock while live (#402). Keep it
    here only while stopped. Close our copies, never LOCK_UN: a child still
    unwinding must retain its claim. The directory lock never changes hands.
    A restore publishes a replacement disk inside this already-claimed bundle.
    External disk aliases are inadmissible, including hard links to either disk.
    """

    def __init__(self, library: Path, vm_id: str, custody: ExitStack):
        if not vm_id or vm_id in {".", ".."} or any(c in vm_id for c in "/\\\0"):
            raise AcceptanceError("invalid existing install VM ID")
        self.library = library.resolve(strict=True)
        self.home = (self.library / vm_id).resolve(strict=True)
        if self.home.parent != self.library or self.home.name != vm_id:
            raise AcceptanceError("existing install VM is an alias outside its library entry")
        self.custody = custody
        self.home_fd = self._pin(self.home, os.O_DIRECTORY)
        self._lock(self.home, self.home_fd)
        self._stopped = None
        try:
            profile = next(p for p in read_manifest(self.library) if p["id"] == vm_id)
            self.bind_disk(Path(profile["system_disk"]))
        except (OSError, ValueError, KeyError, TypeError, StopIteration) as exc:
            raise AcceptanceError(f"cannot identify existing install disk: {exc}") from exc

    def _pin(self, path: Path, flags: int = 0) -> int:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | flags)
        self.custody.callback(os.close, fd)
        return fd

    @staticmethod
    def _lock(path: Path, fd: int) -> None:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise AcceptanceError(f"existing install already owns {path}") from exc

    def bind_disk(self, disk: Path) -> None:
        if hasattr(self, "disk_fd") and self._stopped is None:
            raise AcceptanceError("cannot replace a live install disk")
        if not disk.is_relative_to(self.home) or disk.resolve(strict=True) != disk:
            raise AcceptanceError(f"existing install disk is outside its bundle or an alias: {disk}")
        info = disk.stat()
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise AcceptanceError(f"existing install disk must be a private regular file: {disk}")
        fd = self._pin(disk)
        held = os.fstat(fd)
        if _file_id(held) != _file_id(info) or held.st_nlink != 1:
            raise AcceptanceError(f"existing install disk changed during claim: {disk}")
        self.disk, self.disk_fd, self._stopped = disk, fd, None
        self.claim_stopped_disk()

    def claim_stopped_disk(self) -> None:
        # Use a distinct open description for the offline flock. The read-only
        # identity descriptor stays open even while the engine owns the writer
        # lock. Either side must refuse contention, including at the handoff.
        self.verify()
        fd = os.open(self.disk, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        lock = os.fdopen(fd, "rb", buffering=0)
        try:
            if _file_id(os.fstat(fd)) != _file_id(os.fstat(self.disk_fd)):
                raise AcceptanceError("existing install disk changed during handoff")
            self._lock(self.disk, fd)
            self.verify()
            self._stopped = self.custody.enter_context(lock)
        except BaseException:
            lock.close()
            raise

    def require_stopped(self) -> None:
        if self._stopped is None:
            raise AcceptanceError("existing install requires a stopped disk")

    def hand_off_to_engine(self) -> None:
        self.verify()
        self.require_stopped()
        self._stopped.close()
        self._stopped = None

    def verify(self, disk: Path | None = None) -> None:
        if disk is not None and disk != self.disk:
            raise AcceptanceError("packaged profile disagrees with the claimed install disk")
        for path, fd in ((self.home, self.home_fd), (self.disk, self.disk_fd)):
            info = path.stat(follow_symlinks=False)
            if (path.resolve(strict=True) != path or _file_id(info) != _file_id(os.fstat(fd))
                    or (fd == self.disk_fd and info.st_nlink != 1)):
                raise AcceptanceError(f"existing install claim changed: {path}")

    @property
    def fds(self) -> tuple[int, int]:
        # Offline helpers inherit the lock. Launch inherits only the inode pin.
        return self.home_fd, self.disk_fd if self._stopped is None else self._stopped.fileno()


@dataclass(frozen=True)
class _NativeClaimIdentity:
    receipt_path: Path
    token: str
    supervisor_pid: int
    emulator_pid: int
    log_path: Path


class ClaimedAcceptance(PackagedAcceptance):
    def __init__(self, binary: Path, claim: ExistingInstall, *, emulator: Path):
        super().__init__(binary, claim.library, emulator=emulator)
        self.claim = claim
        self.started: dict[subprocess.Popen[str], int] = {}
        self.leases: dict[subprocess.Popen[str], session.LifecycleLeaseGuard] = {}
        self.native_claims: dict[subprocess.Popen[str], _NativeClaimIdentity] = {}
        self.tokens: dict[subprocess.Popen[str], str] = {}

    def child_options(self) -> dict:
        self.claim.verify()
        return {"pass_fds": self.claim.fds}

    def one_shot(self, action: str, *args: str, timeout: float | None = None) -> dict:
        if action != "profile":
            self.claim.require_stopped()
        return super().one_shot(action, *args, timeout=timeout)

    def launch(self, vm_id: str, overlays: dict[str, str]) -> subprocess.Popen[str]:
        if vm_id != self.claim.home.name:
            raise AcceptanceError("launch does not match the claimed VM")
        started = int(time.time())
        token = uuid.uuid4().hex

        def spawn(*args, env, **options):
            home_fd, disk_fd = self.claim.fds
            env["NS_E2E_INSTALL_CLAIM_FDS"] = f"{home_fd},{disk_fd}"
            env["NS_E2E_INSTALL_CLAIM_DISK"] = str(self.claim.disk)
            env["NS_E2E_INSTALL_CLAIM_TOKEN"] = token
            proc = InstallProcess(*args, env=env, start_new_session=True, **options)
            proc.install_claim = self.claim
            self.started[proc] = started
            self.tokens[proc] = token
            return proc

        with _defer_launch_cancellation():
            self.claim.hand_off_to_engine()
            try:
                return super().launch(vm_id, overlays, launcher=spawn)
            except BaseException:
                self.claim.claim_stopped_disk()
                raise

    def restore(self, vm_id: str, backup_id: str) -> dict:
        event = super().restore(vm_id, backup_id)
        self.claim.bind_disk(Path(event["profile"]["system_disk"]))
        return event

    def _lease_options(self, proc: subprocess.Popen[str]) -> dict:
        return dict(invocation_pid=proc.pid, invocation_start=self.started[proc],
                    expected_binary=self.emulator, expected_label="siliconsheep")

    def _current_slot(self, proc, identity: session.LifecycleLeaseIdentity) -> None:
        owner = identity.lease_path.parent / "lock" / "wrapper_pid"
        log = identity.run_dir / "boot.log"
        record = identity.lease_path.read_text().splitlines()
        tokens = [line for line in record if line.startswith("install_claim=")]
        if (owner.read_text().strip() != str(identity.wrapper_pid)
                or tokens != [f"install_claim={self.tokens[proc]}"]
                or log.is_symlink() or not log.is_file()):
            raise AcceptanceError("install slot lacks the matching claim, wrapper or boot log")

    def _read_native_claim(
        self,
        proc: subprocess.Popen[str],
        processes: dict[int, dict[str, object]],
    ) -> _NativeClaimIdentity:
        token = self.tokens.get(proc)
        if not token or not re.fullmatch(r"[0-9a-f]{32}", token):
            raise AcceptanceError("install claim lacks the matching claim token")
        receipt_path = self.claim.home / f".acceptance-install-claim-{token}.json"
        fd = os.open(receipt_path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
        with os.fdopen(fd, encoding="utf-8", errors="strict") as handle:
            if not stat.S_ISREG(os.fstat(handle.fileno()).st_mode):
                raise AcceptanceError("install claim receipt is not a regular file")
            data = json.loads(handle.read())
        if not isinstance(data, dict):
            raise AcceptanceError("install claim receipt must be a JSON object")
        if data.get("token") != token:
            raise AcceptanceError("install claim lacks the matching claim token")
        supervisor_pid = data.get("supervisor_pid")
        if type(supervisor_pid) is not int or supervisor_pid != proc.pid:
            raise AcceptanceError("install claim supervisor PID does not match launcher")
        emu_pid = data.get("emulator_pid")
        if type(emu_pid) is not int or emu_pid <= 1:
            raise AcceptanceError("install claim lacks a valid emulator PID")
        raw_log = data.get("log_path")
        if not isinstance(raw_log, str) or not raw_log:
            raise AcceptanceError("install claim lacks a valid boot log path")
        raw_log_path = Path(raw_log)
        logs_dir = self.claim.home / "logs"
        if (not raw_log_path.is_absolute()
                or ".." in raw_log_path.parts
                or not logs_dir.is_dir()
                or logs_dir.is_symlink()
                or raw_log_path.parent.is_symlink()
                or not raw_log_path.parent.samefile(logs_dir)
                or raw_log_path.is_symlink()
                or not raw_log_path.is_file()):
            raise AcceptanceError("install claim boot log is missing, a symlink, or outside VM logs")
        log_path = logs_dir / raw_log_path.name
        emu_proc = processes.get(emu_pid)
        if (emu_proc is None
                or session._is_lease_exiting(emu_proc)
                or session._is_exiting_comm(emu_proc, self.emulator)):
            raise AcceptanceError("install claim names an exited emulator")
        if not session._is_descendant(emu_pid, proc.pid, processes):
            raise AcceptanceError("install claim emulator is not a descendant of the supervisor")
        if not session._lease_binary_matches(emu_proc, self.emulator):
            raise AcceptanceError("install claim emulator command differs from the expected binary")
        if not session.HostExclusiveLease._pid_alive(emu_pid):
            raise AcceptanceError("install claim emulator is not alive")
        return _NativeClaimIdentity(
            receipt_path=receipt_path,
            token=token,
            supervisor_pid=supervisor_pid,
            emulator_pid=emu_pid,
            log_path=log_path,
        )

    @staticmethod
    def _log_ready(log: Path, previous: Path | None, expected_generation: int) -> bool:
        same_log = log == previous or (
            previous is not None and previous.exists() and log.samefile(previous)
        )
        if not same_log:
            return True
        if expected_generation >= 2:
            try:
                text = log.read_text(errors="replace")
            except OSError:
                text = ""
            if text.count("[RESTART] machine reset/rebind complete") >= (expected_generation - 1):
                return True
        return False

    def wait_for_boot(self, proc: subprocess.Popen[str], previous: Path | None,
                      timeout: float, *, expected_generation: int = 1) -> Path:
        root = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots")).resolve()
        deadline = time.monotonic() + timeout
        options = self._lease_options(proc)
        while proc.poll() is None and time.monotonic() < deadline:
            processes = session._host_processes()
            native_candidates: list[_NativeClaimIdentity] = []
            slot_candidates: list[session.LifecycleLeaseIdentity] = []
            if proc in self.tokens:
                try:
                    native_candidates.append(self._read_native_claim(proc, processes))
                except (OSError, ValueError, AcceptanceError):
                    pass
            for path in root.glob("slot*/lease"):
                try:
                    identity = session.lifecycle_lease_identity(
                        path, processes=processes, **options)
                    self._current_slot(proc, identity)
                except (OSError, AcceptanceError, session.LifecycleLeaseError):
                    continue
                slot_candidates.append(identity)
            if len(native_candidates) + len(slot_candidates) > 1:
                raise AcceptanceError("multiple live slot leases belong to the install supervisor")
            if native_candidates:
                native_id, = native_candidates
                log = native_id.log_path
                if self._log_ready(log, previous, expected_generation):
                    self.claim.verify()
                    rechecked = self._read_native_claim(proc, session._host_processes())
                    if rechecked != native_id:
                        raise AcceptanceError("install claim changed during boot verification")
                    self.leases.pop(proc, None)
                    self.native_claims[proc] = native_id
                    return log
            elif slot_candidates:
                identity, = slot_candidates
                log = identity.run_dir / "boot.log"
                if self._log_ready(log, previous, expected_generation):
                    guard = session.LifecycleLeaseGuard(identity, **options)
                    try:
                        guard.verify()
                    except session.LifecycleLeaseError as exc:
                        raise AcceptanceError(str(exc)) from exc
                    self.native_claims.pop(proc, None)
                    self.leases[proc] = guard
                    return log
            time.sleep(0.2)
        raise AcceptanceError("no new live slot lease from the install supervisor")

    def emulator_pid(self, proc: subprocess.Popen[str], boot_log: Path) -> int:
        self.claim.verify()
        if proc.poll() is not None:
            raise AcceptanceError("install action lacks its pinned live boot generation")
        native_id = self.native_claims.get(proc)
        if native_id is not None:
            if native_id.log_path != boot_log:
                raise AcceptanceError("install action lacks its pinned live boot generation")
            try:
                current = self._read_native_claim(proc, session._host_processes())
            except (OSError, ValueError) as exc:
                raise AcceptanceError(f"install claim changed: {exc}") from exc
            if current != native_id:
                raise AcceptanceError("install claim changed during pinned boot generation")
            return native_id.emulator_pid
        guard = self.leases.get(proc)
        if guard is None or guard.identity.run_dir / "boot.log" != boot_log:
            raise AcceptanceError("install action lacks its pinned live boot generation")
        try:
            guard.verify()
            self._current_slot(proc, guard.identity)
        except (OSError, session.LifecycleLeaseError) as exc:
            raise AcceptanceError(f"install slot changed: {exc}") from exc
        return guard.identity.emulator_pid

    def pid_for_log(self, boot_log: Path) -> int:
        for proc, native_id in self.native_claims.items():
            if native_id.log_path == boot_log:
                return self.emulator_pid(proc, boot_log)
        for proc, guard in self.leases.items():
            if guard.identity.run_dir / "boot.log" == boot_log:
                return self.emulator_pid(proc, boot_log)
        raise AcceptanceError("no install generation owns this boot log")

    def cleanup(self) -> None:
        for proc in self.started:
            if proc.returncode is not None:
                continue
            # Keep the session leader unreaped while waiting for the group.
            # The kernel cannot recycle its group ID during this teardown.
            if _group_alive(proc):
                _signal_group(proc, signal.SIGTERM)
                if not _wait_for_group(proc, 20):
                    _signal_group(proc, signal.SIGKILL)
                    if not _wait_for_group(proc, 5):
                        raise AcceptanceError("owned install group did not drain after SIGKILL")
            proc.reap()


def _group_alive(proc: InstallProcess) -> bool:
    return proc.poll() is None or _session_has_workers(proc.pid)


def _signal_group(proc: InstallProcess, sig: signal.Signals) -> None:
    try:
        os.killpg(proc.pid, sig)
    except (ProcessLookupError, PermissionError):
        # Darwin can return EPERM for a group containing only zombies. Recheck
        # liveness so a real permission failure with a surviving worker fails.
        if _group_alive(proc):
            raise


def _wait_for_group(proc: InstallProcess, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while _group_alive(proc):
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.1)
    return True


def _session_has_workers(leader: int) -> bool:
    result = subprocess.run(["ps", "-axo", "pid=,pgid=,stat="],
                            capture_output=True, text=True, errors="replace",
                            timeout=30, check=True)
    for row in result.stdout.splitlines():
        pid, group, state = row.split()
        if (int(group) == leader and int(pid) != leader
                and not session._is_lease_exiting({"stat": state})):
            return True
    return False
