"""Custody of a WebView-created VM across a native installer journey."""
from __future__ import annotations

import fcntl
import os
import signal
import stat
import subprocess
import threading
import time
import uuid
from contextlib import ExitStack, contextmanager
from pathlib import Path

from . import session
from .library_manifest import read_manifest
from .siliconsheep import AcceptanceError, PackagedAcceptance


class InstallProcess(subprocess.Popen[str]):
    """Observe the supervisor's exit while keeping its private group ID pinned."""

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
    """Claim the bundle before profile discovery, then claim the writable inode.

    The same open-file descriptions travel with packaged children. Close our
    copies, never LOCK_UN: a launcher still unwinding must retain its claim.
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
        self.home_fd = self._lock(self.home, os.O_DIRECTORY)
        try:
            profile = next(p for p in read_manifest(self.library) if p["id"] == vm_id)
            self.bind_disk(Path(profile["system_disk"]))
        except (OSError, ValueError, KeyError, TypeError, StopIteration) as exc:
            raise AcceptanceError(f"cannot identify existing install disk: {exc}") from exc

    def _lock(self, path: Path, flags: int) -> int:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | flags)
        self.custody.callback(os.close, fd)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise AcceptanceError(f"existing install already owns {path}") from exc
        return fd

    def bind_disk(self, disk: Path) -> None:
        if not disk.is_relative_to(self.home) or disk.resolve(strict=True) != disk:
            raise AcceptanceError(f"existing install disk is outside its bundle or an alias: {disk}")
        info = disk.stat()
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise AcceptanceError(f"existing install disk must be a private regular file: {disk}")
        fd = self._lock(disk, 0)
        held = os.fstat(fd)
        if _file_id(held) != _file_id(info) or held.st_nlink != 1:
            raise AcceptanceError(f"existing install disk changed during claim: {disk}")
        self.disk, self.disk_fd = disk, fd
        self.verify()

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
        return self.home_fd, self.disk_fd


class ClaimedAcceptance(PackagedAcceptance):
    def __init__(self, binary: Path, claim: ExistingInstall, *, emulator: Path):
        super().__init__(binary, claim.library, emulator=emulator)
        self.claim = claim
        self.started: dict[subprocess.Popen[str], int] = {}
        self.leases: dict[subprocess.Popen[str], session.LifecycleLeaseGuard] = {}
        self.tokens: dict[subprocess.Popen[str], str] = {}

    def child_options(self) -> dict:
        self.claim.verify()
        return {"pass_fds": self.claim.fds}

    def launch(self, vm_id: str, overlays: dict[str, str]) -> subprocess.Popen[str]:
        started = int(time.time())
        token = uuid.uuid4().hex

        def spawn(*args, env, **options):
            home_fd, disk_fd = self.claim.fds
            env["NS_E2E_INSTALL_CLAIM_FDS"] = f"{home_fd},{disk_fd}"
            env["NS_E2E_INSTALL_CLAIM_DISK"] = str(self.claim.disk)
            env["NS_E2E_INSTALL_CLAIM_TOKEN"] = token
            with _defer_launch_cancellation():
                proc = InstallProcess(*args, env=env, start_new_session=True, **options)
                self.started[proc] = started
                self.tokens[proc] = token
            return proc

        return super().launch(vm_id, overlays, launcher=spawn)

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

    def wait_for_boot(self, proc: subprocess.Popen[str], previous: Path | None,
                      timeout: float, *, expected_generation: int = 1) -> Path:
        root = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots")).resolve()
        deadline = time.monotonic() + timeout
        options = self._lease_options(proc)
        while proc.poll() is None and time.monotonic() < deadline:
            processes = session._host_processes()
            candidates = []
            for path in root.glob("slot*/lease"):
                try:
                    identity = session.lifecycle_lease_identity(
                        path, processes=processes, **options)
                    self._current_slot(proc, identity)
                except (OSError, AcceptanceError, session.LifecycleLeaseError):
                    continue
                candidates.append(identity)
            if len(candidates) > 1:
                raise AcceptanceError("multiple live slot leases belong to the install supervisor")
            if candidates:
                identity, = candidates
                log = identity.run_dir / "boot.log"
                ready = False
                if log != previous:
                    ready = True
                elif expected_generation >= 2:
                    try:
                        text = log.read_text(errors="replace")
                    except OSError:
                        text = ""
                    if text.count("[RESTART] machine reset/rebind complete") >= (expected_generation - 1):
                        ready = True
                if ready:
                    guard = session.LifecycleLeaseGuard(identity, **options)
                    try:
                        guard.verify()
                    except session.LifecycleLeaseError as exc:
                        raise AcceptanceError(str(exc)) from exc
                    self.leases[proc] = guard
                    return log
            time.sleep(0.2)
        raise AcceptanceError("no new live slot lease from the install supervisor")

    def emulator_pid(self, proc: subprocess.Popen[str], boot_log: Path) -> int:
        self.claim.verify()
        guard = self.leases.get(proc)
        if (proc.poll() is not None or guard is None
                or guard.identity.run_dir / "boot.log" != boot_log):
            raise AcceptanceError("install action lacks its pinned live boot generation")
        try:
            guard.verify()
            self._current_slot(proc, guard.identity)
        except (OSError, session.LifecycleLeaseError) as exc:
            raise AcceptanceError(f"install slot changed: {exc}") from exc
        return guard.identity.emulator_pid

    def pid_for_log(self, boot_log: Path) -> int:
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
                            capture_output=True, text=True, check=True)
    for row in result.stdout.splitlines():
        pid, group, state = row.split()
        if (int(group) == leader and int(pid) != leader
                and not session._is_lease_exiting({"stat": state})):
            return True
    return False
