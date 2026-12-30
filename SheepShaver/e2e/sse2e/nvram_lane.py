"""Typed CLI handoff and lease-bound monitoring shared by native-NVRAM stages."""
from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass
import functools
import json
import os
import re
import shutil
import signal
import stat
import threading
import time
from pathlib import Path

from sse2e import session
from sse2e.nvram_storage import CONTEXT

RECEIPT_FILE = "launch-receipt.json"
MAX_RECEIPT_BYTES = 16384
MAX_ROM_SOURCE_BYTES = 65536
MAX_DIRECT_LOG_BYTES = 64 * 1024 * 1024
DIRECT_LOG_RE = re.compile(r"^\d+(?:-\d+)?\.log$")


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _lstat_regular_dir(path: Path, label: str) -> os.stat_result:
    try:
        meta = os.lstat(path)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"{label} unavailable: {exc}") from exc
    if not stat.S_ISDIR(meta.st_mode):
        raise session.LifecycleLeaseError(f"{label} is not a real directory")
    return meta


def _read_regular_file_bytes(path: Path, *, max_bytes: int = MAX_DIRECT_LOG_BYTES) -> bytes:
    """Read a regular non-symlink, single-link file non-blockingly with a size cap."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"unable to open {path.name}: {exc}") from exc
    with os.fdopen(fd, "rb") as stream:
        meta = os.fstat(stream.fileno())
        if not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1 or meta.st_size > max_bytes:
            raise session.LifecycleLeaseError(f"{path.name} is not a bounded regular file")
        raw = stream.read(max_bytes + 1)
    if len(raw) > max_bytes:
        raise session.LifecycleLeaseError(f"{path.name} exceeded bounded read cap")
    return raw


def _read_bounded_receipt_json(path: Path, *, max_bytes: int = MAX_RECEIPT_BYTES) -> dict:
    raw = _read_regular_file_bytes(path, max_bytes=max_bytes)
    try:
        data = json.loads(raw.decode("utf-8"), object_pairs_hook=_reject_duplicate_json_keys)
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise session.LifecycleLeaseError(f"invalid launch receipt JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise session.LifecycleLeaseError("launch receipt JSON must be an object")
    return data


def _resolve_direct_boot_log(vm_home: Path) -> tuple[Path, tuple[int, int], tuple[int, int]]:
    """Resolve `<vm_home>/last_run.log` to a pinned run log inside `<vm_home>/logs`."""
    _lstat_regular_dir(vm_home, "direct launch vm home")
    logs_dir = vm_home / "logs"
    try:
        dir_fd = os.open(logs_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"direct launch logs directory unavailable: {exc}") from exc
    try:
        logs_meta = os.fstat(dir_fd)
        logs_stat = (logs_meta.st_dev, logs_meta.st_ino)
        link = vm_home / "last_run.log"
        try:
            link_meta = os.lstat(link)
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch last_run.log unavailable: {exc}") from exc
        if not stat.S_ISLNK(link_meta.st_mode):
            raise session.LifecycleLeaseError("direct launch last_run.log is not a symlink")
        try:
            raw_target_str = os.readlink(link)
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch last_run.log unreadable: {exc}") from exc
        if raw_target_str.endswith("/"):
            raise session.LifecycleLeaseError("direct launch last_run.log target is not a valid run log")
        raw_target = Path(raw_target_str)
        if (not DIRECT_LOG_RE.fullmatch(raw_target.name)
                or ".." in raw_target.parts):
            raise session.LifecycleLeaseError("direct launch last_run.log target is not a valid run log")
        target_parent = (raw_target if raw_target.is_absolute() else vm_home / raw_target).parent
        parent_meta = _lstat_regular_dir(target_parent, "direct launch last_run.log parent")
        if (parent_meta.st_dev, parent_meta.st_ino) != logs_stat:
            raise session.LifecycleLeaseError("direct launch last_run.log escapes vm logs directory")
        try:
            log_fd = os.open(
                raw_target.name,
                os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC,
                dir_fd=dir_fd,
            )
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch log open failed: {exc}") from exc
        try:
            log_meta = os.fstat(log_fd)
        finally:
            os.close(log_fd)
        if not stat.S_ISREG(log_meta.st_mode) or log_meta.st_nlink != 1:
            raise session.LifecycleLeaseError("direct launch log is not a single-link regular file")
        boot_log_stat = (log_meta.st_dev, log_meta.st_ino)
        try:
            resolved = (logs_dir / raw_target.name).resolve(strict=True)
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch log resolve failed: {exc}") from exc
        return resolved, logs_stat, boot_log_stat
    finally:
        os.close(dir_fd)


def _read_direct_boot_log_bytes(identity: "DirectLaunchIdentity") -> bytes:
    """Read the pinned run log via `dir_fd` + `O_NOFOLLOW`, verifying directory and file inodes."""
    try:
        dir_fd = os.open(identity.run_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"direct launch logs directory unavailable: {exc}") from exc
    try:
        dir_meta = os.fstat(dir_fd)
        if (dir_meta.st_dev, dir_meta.st_ino) != identity.logs_dir_stat:
            raise session.LifecycleLeaseError("direct launch logs directory inode changed")
        # Let FileNotFoundError propagate so _retain can distinguish a missing log from tampering.
        log_fd = os.open(
            identity.boot_log.name,
            os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC,
            dir_fd=dir_fd,
        )
        with os.fdopen(log_fd, "rb") as stream:
            meta = os.fstat(stream.fileno())
            if (not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1
                    or meta.st_size > MAX_DIRECT_LOG_BYTES):
                raise session.LifecycleLeaseError("direct launch log is not a bounded regular file")
            if (meta.st_dev, meta.st_ino) != identity.boot_log_stat:
                raise session.LifecycleLeaseError("direct launch log inode changed")
            raw = stream.read(MAX_DIRECT_LOG_BYTES + 1)
        if len(raw) > MAX_DIRECT_LOG_BYTES:
            raise session.LifecycleLeaseError("direct launch log exceeded bounded read cap")
        after_dir = os.fstat(dir_fd)
        after_log = os.lstat(identity.boot_log.name, dir_fd=dir_fd)
        if ((after_dir.st_dev, after_dir.st_ino) != identity.logs_dir_stat
                or (after_log.st_dev, after_log.st_ino) != identity.boot_log_stat
                or not stat.S_ISREG(after_log.st_mode)
                or after_log.st_nlink != 1):
            raise session.LifecycleLeaseError("direct launch log changed during read")
        return raw
    except FileNotFoundError:
        raise
    except OSError as exc:
        raise session.LifecycleLeaseError(f"direct launch log read failed: {exc}") from exc
    finally:
        os.close(dir_fd)


def _normalize_previous_logs(previous_log: Path | Iterable[Path] | None) -> set[Path]:
    if previous_log is None:
        return set()
    if isinstance(previous_log, Path):
        return {previous_log.resolve()}
    if isinstance(previous_log, (str, bytes)):
        return {Path(os.fsdecode(previous_log)).resolve()}
    result: set[Path] = set()
    for item in previous_log:
        if item is not None:
            result.add(Path(item).resolve())
    return result


@dataclass(frozen=True)
class DirectLaunchIdentity:
    """Immutable claim from SheepStation's direct-Rust `<vm_home>/launch-receipt.json`."""

    lease_path: Path
    vm_home: Path
    vm_id: str
    boot_log: Path
    run_dir: Path
    rundir_text: str
    wrapper_pid: int
    emulator_pid: int
    start: int
    started_unix_ms: int
    label: str
    binary: Path
    logs_dir_stat: tuple[int, int]
    boot_log_stat: tuple[int, int]

    @property
    def boot_log_path(self) -> Path:
        return self.boot_log

    def snapshot(self) -> tuple[str, str, int, int, int, str, tuple[int, int], tuple[int, int]]:
        return (
            self.vm_id,
            str(self.boot_log),
            self.wrapper_pid,
            self.emulator_pid,
            self.started_unix_ms,
            str(self.binary),
            self.logs_dir_stat,
            self.boot_log_stat,
        )

    def to_dict(self) -> dict[str, object]:
        return {
            "lease": str(self.lease_path),
            "rundir": self.rundir_text,
            "wrapper_pid": self.wrapper_pid,
            "emu_pid": self.emulator_pid,
            "start": self.start,
            "label": self.label,
            "binary": str(self.binary),
            "backend": "direct-rust",
            "vm_home": str(self.vm_home),
            "vm_id": self.vm_id,
            "boot_log": str(self.boot_log),
            "started_unix_ms": self.started_unix_ms,
            "logs_dir_stat": list(self.logs_dir_stat),
            "boot_log_stat": list(self.boot_log_stat),
        }


def direct_launch_identity(
    vm_home: Path,
    *,
    invocation_pid: int,
    invocation_start: int,
    expected_binary: Path,
    expected_label: str,
    processes: dict[int, dict[str, object]],
    require_live: bool = True,
    previous_log: Path | Iterable[Path] | None = None,
    invocation_start_ms: int | None = None,
) -> DirectLaunchIdentity:
    """Validate direct-Rust `<vm_home>/launch-receipt.json` and `last_run.log`.

    `expected_label` is caller-supplied context recorded on the identity; the
    direct-Rust receipt does not contain a harness label field.
    """
    _lstat_regular_dir(vm_home, "direct launch vm home")
    try:
        vm_home_resolved = vm_home.resolve(strict=True)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"direct launch vm home unavailable: {exc}") from exc
    if not vm_home_resolved.is_dir() or vm_home_resolved.name != vm_home.name:
        raise session.LifecycleLeaseError("direct launch vm home does not match its directory name")
    receipt_path = vm_home_resolved / RECEIPT_FILE
    receipt = _read_bounded_receipt_json(receipt_path)
    schema = receipt.get("schema")
    if type(schema) is not int or schema != 1:
        raise session.LifecycleLeaseError("direct launch receipt has unsupported schema")
    vm_id = receipt.get("vmId")
    if not isinstance(vm_id, str) or not vm_id or vm_id in (".", "..") or vm_id != vm_home_resolved.name:
        raise session.LifecycleLeaseError("direct launch receipt vmId does not match vm home")
    launcher_uid = receipt.get("launcherUid")
    if type(launcher_uid) is not int or launcher_uid != os.geteuid():
        raise session.LifecycleLeaseError("direct launch receipt launcherUid does not match current user")
    launcher_pid = receipt.get("launcherPid")
    if type(launcher_pid) is not int or launcher_pid <= 1:
        raise session.LifecycleLeaseError("direct launch receipt has no valid launcherPid")
    emulator_pid = receipt.get("emulatorPid")
    if type(emulator_pid) is not int or emulator_pid <= 1 or emulator_pid == launcher_pid:
        raise session.LifecycleLeaseError("direct launch receipt has no valid emulatorPid")
    started_unix_ms = receipt.get("startedUnixMs")
    if type(started_unix_ms) is not int or started_unix_ms <= 0:
        raise session.LifecycleLeaseError("direct launch receipt has no valid startedUnixMs")
    if invocation_start_ms is not None and started_unix_ms < invocation_start_ms:
        raise session.LifecycleLeaseError("direct launch receipt predates this lifecycle invocation (ms)")
    start = started_unix_ms // 1000
    if start < invocation_start:
        raise session.LifecycleLeaseError("direct launch receipt predates this lifecycle invocation")
    emulator_path_text = receipt.get("emulatorPath")
    if not isinstance(emulator_path_text, str) or not emulator_path_text or not Path(emulator_path_text).is_absolute():
        raise session.LifecycleLeaseError("direct launch receipt has no valid emulatorPath")
    try:
        resolved_expected = expected_binary.resolve(strict=True)
        resolved_recorded = Path(emulator_path_text).resolve(strict=True)
    except OSError as exc:
        raise session.LifecycleLeaseError(f"direct launch emulator binary unresolved: {exc}") from exc
    if resolved_recorded != resolved_expected:
        raise session.LifecycleLeaseError("direct launch receipt binary differs from expected binary")
    boot_log, logs_dir_stat, boot_log_stat = _resolve_direct_boot_log(vm_home_resolved)
    if boot_log in _normalize_previous_logs(previous_log):
        raise session.LifecycleLeaseError("direct launch last_run.log still points to previous run")
    wrapper = processes.get(launcher_pid)
    emulator = processes.get(emulator_pid)
    if (
        wrapper is not None
        and session._is_lease_exiting(wrapper)
        and not str(wrapper.get("stat", "")).startswith("Z")
    ):
        if not session._is_descendant(launcher_pid, invocation_pid, processes):
            raise session.LifecycleLeaseError("direct launch exiting wrapper left its pinned process tree")
    emulator_exiting = emulator is not None and (
        session._is_lease_exiting(emulator) or session._is_exiting_comm(emulator, expected_binary)
    )
    if emulator_exiting and not str(emulator.get("stat", "")).startswith("Z"):
        if wrapper is not None and not session._is_descendant(emulator_pid, launcher_pid, processes):
            raise session.LifecycleLeaseError("direct launch exiting emulator left its pinned process tree")
    if wrapper is not None and session._is_lease_exiting(wrapper):
        wrapper = None
    if emulator_exiting:
        emulator = None
    if wrapper is None or emulator is None:
        if require_live or wrapper is not None or emulator is not None:
            raise session.LifecycleLeaseExited("direct launch names an exited launcher or emulator")
    else:
        if not session._is_descendant(launcher_pid, invocation_pid, processes):
            raise session.LifecycleLeaseError("direct launch launcher is not a descendant of this invocation")
        if not session._is_descendant(emulator_pid, launcher_pid, processes):
            raise session.LifecycleLeaseError("direct launch emulator is not a descendant of its launcher")
        if not session._lease_binary_matches(emulator, expected_binary):
            raise session.LifecycleLeaseError("direct launch emulator command differs from the expected binary")
        if require_live and (
            not session.HostExclusiveLease._pid_alive(launcher_pid)
            or not session.HostExclusiveLease._pid_alive(emulator_pid)
        ):
            raise session.LifecycleLeaseExited("direct launch names an exited launcher or emulator")
    logs_dir = vm_home_resolved / "logs"
    return DirectLaunchIdentity(
        lease_path=receipt_path,
        vm_home=vm_home_resolved,
        vm_id=vm_id,
        boot_log=boot_log,
        run_dir=logs_dir,
        rundir_text=str(logs_dir),
        wrapper_pid=launcher_pid,
        emulator_pid=emulator_pid,
        start=start,
        started_unix_ms=started_unix_ms,
        label=expected_label,
        binary=resolved_expected,
        logs_dir_stat=logs_dir_stat,
        boot_log_stat=boot_log_stat,
    )


@dataclass
class DirectLaunchGuard:
    """Revalidation guard for direct-Rust launches backed by `launch-receipt.json`."""

    identity: DirectLaunchIdentity
    invocation_pid: int
    invocation_start: int
    expected_binary: Path
    expected_label: str

    def verify(self, *, require_live: bool = True) -> None:
        processes = session._host_processes()
        receipt_path = self.identity.lease_path
        receipt_exists = True
        try:
            os.lstat(receipt_path)
        except FileNotFoundError:
            receipt_exists = False
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch receipt stat failed: {exc}") from exc
        if not receipt_exists:
            emulator = processes.get(self.identity.emulator_pid)
            emulator_exiting = emulator is not None and (
                session._is_lease_exiting(emulator)
                or session._is_exiting_comm(emulator, self.expected_binary)
            )
            if (emulator is not None and not emulator_exiting
                    and session._lease_binary_matches(emulator, self.expected_binary)):
                raise session.LifecycleLeaseError(
                    "direct launch receipt missing while emulator is still live"
                )
            if require_live:
                raise session.LifecycleLeaseExited("direct launch exited and removed its receipt")
            # supervisor.rs calls remove_launch_receipt before callers call join_reaped_threads;
            # acceptance_cli emits stopped only after join_reaped_threads, so require_live=False
            # requires the launcher itself to be absent/exiting too before trusting the final log.
            wrapper = processes.get(self.identity.wrapper_pid)
            if (wrapper is not None and not session._is_lease_exiting(wrapper)
                    and session._is_descendant(self.identity.wrapper_pid, self.invocation_pid, processes)):
                raise session.LifecycleLeaseExited("direct launch launcher is still exiting")
            resolved_log, logs_stat, log_stat = _resolve_direct_boot_log(self.identity.vm_home)
            if (resolved_log != self.identity.boot_log
                    or logs_stat != self.identity.logs_dir_stat
                    or log_stat != self.identity.boot_log_stat):
                raise session.LifecycleLeaseError(
                    "direct launch last_run.log rolled over or inode changed after exit"
                )
            return
        current = direct_launch_identity(
            self.identity.vm_home,
            invocation_pid=self.invocation_pid,
            invocation_start=self.invocation_start,
            expected_binary=self.expected_binary,
            expected_label=self.expected_label,
            processes=processes,
            require_live=require_live,
        )
        if current.snapshot() != self.identity.snapshot():
            raise session.LifecycleLeaseError(
                "direct launch receipt rolled over or changed during this lifecycle run"
            )

    def read_text(self, path: Path, *, require_live: bool = True) -> str:
        self.verify(require_live=require_live)
        try:
            resolved = path.resolve(strict=True)
        except OSError as exc:
            raise session.LifecycleLeaseError(f"direct launch boot log unresolved: {exc}") from exc
        if resolved != self.identity.boot_log:
            raise session.LifecycleLeaseError("direct launch read_text path does not match bound boot log")
        try:
            raw = _read_direct_boot_log_bytes(self.identity)
        except FileNotFoundError as exc:
            raise session.LifecycleLeaseError(f"direct launch boot log disappeared: {exc}") from exc
        text = raw.decode("utf-8", errors="replace")
        self.verify(require_live=require_live)
        return text

    def action(self, callback, *, allow_clean_exit: bool = False):
        self.verify()
        result = callback()
        self.verify(require_live=not allow_clean_exit)
        return result

HANDOFF_ENV = "SHEEP_NVRAM_HANDOFF"
ERROR = re.compile(r"AF0-LIVE .*to=(?!0000|ffff)[0-9a-f]{4}|EXC-NK FATAL|"
                   r"NVRAM-NATIVE-WIRE\] REFUS", re.I)


def handoff(value: str | None = None) -> dict:
    """Decode the Rust creator's argv transport; never construct creation bytes."""
    record = json.loads(value if value is not None else os.environ[HANDOFF_ENV])
    if (type(record) is not dict or set(record) != {"schema", "bundle", "device", "engine_args"}
            or type(record["schema"]) is not int or record["schema"] != 1
            or not isinstance(record["bundle"], str)
            or not Path(record["bundle"]).is_absolute()
            or not isinstance(record["engine_args"], list)
            or not all(isinstance(a, str) for a in record["engine_args"])):
        raise ValueError("invalid shared creator handoff")
    args = record["engine_args"]
    if record["device"] is None:
        if args:
            raise ValueError("legacy handoff has native arguments")
        return record
    if not isinstance(record["device"], str) or not re.fullmatch("[0-9a-f]{32}", record["device"]):
        raise ValueError("invalid native device binding")
    allowed = {"--nvram-id", "--nvram-context-sha256", "--nvram-store-dir",
               "--nvram-transition-fd", "--nvram-create-transaction"}
    if len(args) % 2 or len(set(args[::2])) != len(args[::2]) or set(args[::2]) - allowed:
        raise ValueError("noncanonical native handoff arguments")
    fields = dict(zip(args[::2], args[1::2]))
    if (set(fields) - {"--nvram-create-transaction"} != allowed - {"--nvram-create-transaction"}
            or fields["--nvram-id"] != record["device"]
            or fields["--nvram-context-sha256"] != CONTEXT
            or fields["--nvram-store-dir"] != str(Path(record["bundle"]) / "nvram-state")):
        raise ValueError("native handoff does not bind its own bundle")
    if ("--nvram-create-transaction" in fields
            and not re.fullmatch("[0-9a-f]{32}", fields["--nvram-create-transaction"])):
        raise ValueError("invalid pending creation transaction")
    fd_text = fields["--nvram-transition-fd"]
    if not fd_text.isdecimal() or not 64 <= int(fd_text) <= 2147483647:
        raise ValueError("native handoff needs a dedicated inherited FD")
    held, named = os.fstat(int(fd_text)), os.lstat(Path(record["bundle"]) / ".storage.lock")
    if (not stat.S_ISREG(held.st_mode) or not stat.S_ISREG(named.st_mode)
            or held.st_nlink != 1 or named.st_nlink != 1
            or (held.st_dev, held.st_ino) != (named.st_dev, named.st_ino)):
        raise ValueError("native handoff FD does not name the bundle lease")
    return record


class GuardedVnc:
    """Recheck the same lease around every synchronous VNC operation."""
    def __init__(self, vnc, guard):
        self._vnc, self._guard = vnc, guard

    def __getattr__(self, name):
        value = getattr(self._vnc, name)
        if not callable(value) or name == "close":
            return value
        @functools.wraps(value)
        def action(*args, _before_dispatch=None, **kwargs):
            def dispatch():
                if _before_dispatch is not None:
                    _before_dispatch()
                return value(*args, **kwargs)
            return self._guard.action(dispatch)
        return action


class Monitor:
    """Retain only explicitly bound runs; no process-name signaling or log PID discovery.

    An exited generation is expected during authentic Restart. A changed live
    identity is a harness refusal, never permission to adopt or stop its successor.
    """
    def __init__(self, artifacts: Path, binary: Path):
        self.artifacts, self.binary = artifacts, binary.resolve()
        artifacts.mkdir(parents=True, exist_ok=False)
        self.rows, self.errors = [], []
        self.pending = []
        self.lock = threading.RLock()
        self.done = threading.Event()
        self.thread = threading.Thread(target=self._watch, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def launch(self, command, **kwargs):
        """Own cancellation before the backend can spawn an unbound guest."""
        from sse2e.launch_custody import LaunchCustody
        proc = LaunchCustody(command, directory=self.artifacts / f"pending-{len(self.pending)}",
                             **kwargs)
        try:
            self.pending.append(proc)
        except BaseException:
            proc.close()
            raise
        return proc

    def bind(self, proc, label: str, started: int, previous: Path | None = None,
             *, timeout: float = 900, vm_home: Path | None = None,
             previous_log: Path | Iterable[Path] | None = None,
             started_ms: int | None = None):
        deadline = (proc.binding_deadline(timeout) if proc in self.pending
                    else time.monotonic() + min(timeout, 355))
        # Do not use wait_for_lifecycle_lease's admission-drain extension here:
        # this lane owns a single launch deadline, including a Restart successor.
        root = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots")).resolve()
        last = "no admissible lease published"
        try:
            while True:
                if time.monotonic() >= deadline:
                    raise session.LifecycleLeaseNotPublished(
                        f"no new exact lease before launch deadline: {last}")
                processes = session._host_processes()
                identity = None
                for path in sorted(root.glob("slot*/lease")):
                    try:
                        candidate = session.lifecycle_lease_identity(path,
                            invocation_pid=proc.pid, invocation_start=started,
                            expected_binary=self.binary, expected_label=label, processes=processes)
                    except session.LifecycleLeaseError as exc:
                        last = str(exc)
                        continue
                    if previous is None or candidate.run_dir != previous:
                        identity = candidate
                        break
                if identity is None and vm_home is not None:
                    try:
                        identity = direct_launch_identity(
                            vm_home,
                            invocation_pid=proc.pid,
                            invocation_start=started,
                            expected_binary=self.binary,
                            expected_label=label,
                            processes=processes,
                            require_live=True,
                            previous_log=previous_log,
                            invocation_start_ms=started_ms,
                        )
                    except session.LifecycleLeaseError as exc:
                        last = str(exc)
                if identity is not None:
                    break
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise session.LifecycleLeaseNotPublished(
                        f"no new exact lease before launch deadline: {last}")
                time.sleep(min(.05, max(0, deadline-time.monotonic())))
            guard_cls = DirectLaunchGuard if isinstance(identity, DirectLaunchIdentity) else session.LifecycleLeaseGuard
            guard = guard_cls(identity, proc.pid, started, self.binary, label)
            guard.verify()
            with self.lock:
                folder = self.artifacts / str(len(self.rows))
                folder.mkdir()
                (folder / "identity.json").write_text(json.dumps(identity.to_dict(), indent=2)+"\n")
                row = {"guard": guard, "folder": folder, "retained": False,
                       "ended": False, "stop_sent": False}
                self.rows.append(row)
            if proc in self.pending:
                proc.bound()
            return guard
        except BaseException:
            if proc in self.pending:
                proc.close()
            raise

    def _process_live_for_row(self, guard, processes) -> tuple[bool, bool]:
        emu = processes.get(guard.identity.emulator_pid)
        emu_live = (
            emu is not None
            and not session._is_lease_exiting(emu)
            and not session._is_exiting_comm(emu, self.binary)
            and session._lease_binary_matches(emu, self.binary)
        )
        wrap = processes.get(guard.identity.wrapper_pid)
        wrap_live = (
            wrap is not None
            and not session._is_lease_exiting(wrap)
            and session._is_descendant(guard.identity.wrapper_pid, guard.invocation_pid, processes)
        )
        return emu_live, wrap_live

    def _retain(self, row):
        if row["retained"]:
            return
        # Retention is evidence copying, not a current-generation guest score.
        # A later lease may already own the slot, but never this unique run dir.
        identity = row["guard"].identity
        if isinstance(identity, DirectLaunchIdentity):
            dest = row["folder"] / "run"
            dest.mkdir(parents=True, exist_ok=True)
            try:
                log_bytes = _read_direct_boot_log_bytes(identity)
            except FileNotFoundError:
                log_bytes = None
            if log_bytes is not None:
                (dest / "boot.log").write_bytes(log_bytes)
            rom_source = identity.vm_home / "rom-source.json"
            try:
                rom_fd = os.open(rom_source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
            except FileNotFoundError:
                rom_fd = None
            except OSError as exc:
                raise session.LifecycleLeaseError(f"rom-source.json unsafe or unreadable: {exc}") from exc
            if rom_fd is not None:
                with os.fdopen(rom_fd, "rb") as stream:
                    rom_meta = os.fstat(stream.fileno())
                    if (not stat.S_ISREG(rom_meta.st_mode) or rom_meta.st_nlink != 1
                            or rom_meta.st_size > MAX_ROM_SOURCE_BYTES):
                        raise session.LifecycleLeaseError("rom-source.json is not a bounded regular file")
                    rom_raw = stream.read(MAX_ROM_SOURCE_BYTES + 1)
                if len(rom_raw) > MAX_ROM_SOURCE_BYTES:
                    raise session.LifecycleLeaseError("rom-source.json exceeded bounded read cap")
                try:
                    rom_data = json.loads(rom_raw.decode("utf-8"), object_pairs_hook=_reject_duplicate_json_keys)
                except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
                    raise session.LifecycleLeaseError(f"rom-source.json invalid JSON: {exc}") from exc
                if (isinstance(rom_data, dict)
                        and type(rom_data.get("launcher_pid")) is int
                        and rom_data["launcher_pid"] == identity.emulator_pid
                        and type(rom_data.get("launcher_uid")) is int
                        and rom_data["launcher_uid"] == os.geteuid()
                        and type(rom_data.get("launched_at_ms")) is int
                        and rom_data["launched_at_ms"] == identity.started_unix_ms):
                    (dest / "rom-source.json").write_bytes(rom_raw)
            row["retained"] = True
            return
        source = identity.run_dir
        if source.exists():
            shutil.copytree(source, row["folder"] / "run", symlinks=True,
                            ignore=shutil.ignore_patterns("*.dsk", "*.img", "ata-clone-*"))
            row["retained"] = True

    def _watch(self):
        while not self.done.wait(.25):
            try:
                with self.lock:
                    rows = list(self.rows)
                for row in rows:
                    if row["ended"]:
                        continue
                    guard = row["guard"]
                    try:
                        boot_log = getattr(guard.identity, "boot_log_path", guard.identity.run_dir / "boot.log")
                        text = guard.read_text(boot_log)
                    except session.LifecycleLeaseExited:
                        processes = session._host_processes()
                        emu_live, wrap_live = self._process_live_for_row(guard, processes)
                        if emu_live and not wrap_live:
                            raise session.LifecycleLeaseError(
                                "owned launcher exited while emulator remained live"
                            )
                        if wrap_live:
                            continue  # final dumps still belong to the exiting wrapper
                        self._retain(row)
                        row["ended"] = True
                        continue
                    except session.LifecycleLeaseError:
                        processes = session._host_processes()
                        emu_live, wrap_live = self._process_live_for_row(guard, processes)
                        if emu_live or wrap_live:
                            raise
                        if isinstance(guard.identity, DirectLaunchIdentity):
                            # Only settle cleanly after exit if the pinned log is still intact
                            # and any successor receipt/last_run.log is valid (never swallow tampering).
                            _read_direct_boot_log_bytes(guard.identity)
                            receipt_path = guard.identity.lease_path
                            has_successor_receipt = False
                            try:
                                os.lstat(receipt_path)
                            except FileNotFoundError:
                                pass
                            else:
                                _read_bounded_receipt_json(receipt_path)
                                has_successor_receipt = True
                            try:
                                _resolve_direct_boot_log(guard.identity.vm_home)
                            except session.LifecycleLeaseError as resolve_exc:
                                # supervisor.rs replaces last_run.log with remove_file + symlink;
                                # retry once when a valid successor receipt is mid-flip.
                                if has_successor_receipt and isinstance(resolve_exc.__cause__, FileNotFoundError):
                                    time.sleep(0.05)
                                    _resolve_direct_boot_log(guard.identity.vm_home)
                                else:
                                    raise
                        self._retain(row)
                        row["ended"] = True
                        continue
                    hits = [line for line in text.splitlines() if ERROR.search(line)]
                    # App launches have no slot timeout. Leave cleanup margin
                    # inside this lane's hard six-minute maximum; never depend
                    # on a guest READY timeout to stop an unowned survivor.
                    age = time.time() - guard.identity.start
                    if age >= 355:
                        hits.append("native lane per-boot budget reached (355s)")
                    if age >= 359 and row["stop_sent"]:
                        guard.verify()
                        os.kill(guard.identity.emulator_pid, signal.SIGKILL)
                    if hits and not row["stop_sent"]:
                        (row["folder"] / "early-stop.json").write_text(json.dumps({
                            "identity": guard.identity.to_dict(), "hits": hits,
                            "signal": "SIGTERM"}, indent=2)+"\n")
                        guard.verify()
                        os.kill(guard.identity.emulator_pid, signal.SIGTERM)
                        row["stop_sent"] = True
                        self.errors.append("early guest error: " + hits[0])
            except Exception as exc:
                self.errors.append(f"monitor refusal: {exc}")
                return

    def kill(self, guard):
        """One intentional crash, after the caller's recorded guest milestone."""
        (self.artifacts / "crash.json").write_text(json.dumps({
            "identity": guard.identity.to_dict(), "signal": "SIGKILL"}, indent=2)+"\n")
        guard.verify()
        os.kill(guard.identity.emulator_pid, signal.SIGKILL)

    def __exit__(self, *_):
        self.done.set()
        self.thread.join(timeout=5)
        for proc in self.pending:
            try:
                proc.close()
            except Exception as exc:
                self.errors.append(f"pending launch cleanup refused: {exc}")
        for row in self.rows:
            guard = row["guard"]
            processes = session._host_processes()
            emu_live, wrap_live = self._process_live_for_row(guard, processes)
            if emu_live:
                try:
                    guard.verify()
                    os.kill(guard.identity.emulator_pid, signal.SIGTERM)
                    self.errors.append("owned guest required exceptional cleanup")
                except session.LifecycleLeaseError as exc:
                    self.errors.append(f"cleanup identity refused: {exc}")
            deadline = time.monotonic() + 30
            live = emu_live or wrap_live
            while time.monotonic() < deadline:
                processes = session._host_processes()
                emu_live, wrap_live = self._process_live_for_row(guard, processes)
                live = emu_live or wrap_live
                if not live:
                    break
                time.sleep(.1)
            if live:
                self.errors.append("owned process cleanup did not settle")
            try:
                self._retain(row)
            except Exception as exc:
                self.errors.append(f"artifact retention refused: {exc}")
        (self.artifacts / "monitor.json").write_text(json.dumps({
            "errors": self.errors, "runs": [r["guard"].identity.to_dict() for r in self.rows],
            "launch_custody": [{"pid": p.pid, "settled": p.closed,
                                "directory": str(p.status.parent)} for p in self.pending],
            "load5_after": os.getloadavg()[1]}, indent=2)+"\n")
