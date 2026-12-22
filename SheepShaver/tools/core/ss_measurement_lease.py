"""Bind small measurement scripts to the slot lease owned by their launcher.

The shared slot root is busy: recency and labels alone cannot identify a run.
Only a lease whose wrapper descends from our ``sheep boot`` process may authorize
reading its log or signalling its wrapper.
"""
from __future__ import annotations

import os
import signal
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path


class LeaseError(RuntimeError):
    """Run ownership was not proved; no guest result may be scored."""


def stop_unadmitted_launcher(proc: subprocess.Popen) -> None:
    """Stop only this probe's private process group after lease admission fails.

    Both probes start ``sheep boot`` with ``start_new_session=True``. Its wrapper
    and emulator remain descendants in that group, even when admission failed
    before a trustworthy slot lease existed. Signalling an unverified lease PID
    could instead kill another agent's guest; the launcher's private group is
    the only ownership token available at this point.
    """
    # wait_for_run() may already have reaped a launcher that exited on its own.
    # It waits for its wrapper, so there is then no live child to stop, and its
    # former process-group number is no longer safe to signal.
    if proc.returncode is not None:
        return
    try:
        group = os.getpgid(proc.pid)
    except ProcessLookupError:
        proc.wait(timeout=5)
        return
    if group != proc.pid:
        # Guard against a future caller forgetting start_new_session: a group
        # signal here could otherwise stop the diagnostic owner's own shell.
        proc.terminate()
        proc.wait(timeout=5)
        raise LeaseError("launcher did not own a private process group")
    try:
        os.killpg(proc.pid, signal.SIGTERM)
    except (ProcessLookupError, PermissionError):
        proc.wait(timeout=5)
        return
    # Do not reap the launcher yet: its reserved PID prevents this process-group
    # number being reused while descendants get a short TERM grace.
    time.sleep(2)
    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        # macOS returns EPERM for a group containing only defunct children.
        pass
    proc.wait(timeout=5)


def vnc_guard_source(path: Path, wrapper_pid: int, emu_pid: int, start: int,
                     rundir: Path, label: str) -> str:
    """Source for the VNC child to refuse missing or changed lease identity."""
    return f'''
lease_path = Path({str(path)!r})
expected = ({wrapper_pid}, {emu_pid}, {start}, {str(rundir)!r}, {label!r})
def check_lease():
    try:
        values = dict(line.split("=", 1) for line in lease_path.read_text().splitlines()
                      if "=" in line)
    except (OSError, UnicodeError) as exc:
        raise RuntimeError("LEASE_IDENTITY_LOST: unreadable lease before VNC input") from exc
    actual = (values.get("wrapper_pid"), values.get("emu_pid"), values.get("start"),
              values.get("rundir"), values.get("label"))
    if actual != tuple(str(value) for value in expected):
        raise RuntimeError("LEASE_IDENTITY_LOST before VNC input")
'''


def _fields(path: Path) -> dict[str, str]:
    try:
        text = path.read_text()
    except OSError as exc:
        raise LeaseError(f"cannot read run identity file {path}: {exc}") from exc
    return dict(line.split("=", 1) for line in text.splitlines() if "=" in line)


def _processes() -> dict[int, tuple[int, str]]:
    try:
        result = subprocess.run(["ps", "-axo", "pid=,ppid=,stat="],
                                capture_output=True, text=True, check=True, timeout=30)
    except subprocess.TimeoutExpired as exc:
        raise LeaseError(f"process census timed out after {exc.timeout}s") from exc
    rows = {}
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[0].isdigit() and parts[1].isdigit():
            rows[int(parts[0])] = (int(parts[1]), parts[2])
    return rows


def _descends(pid: int, ancestor: int, rows: dict[int, tuple[int, str]]) -> bool:
    visited = set()
    while pid in rows and pid not in visited:
        if pid == ancestor:
            return True
        visited.add(pid)
        pid = rows[pid][0]
    return False


@dataclass(frozen=True)
class RunLease:
    path: Path
    rundir: Path
    wrapper_pid: int
    emu_pid: int
    start: int
    label: str
    invocation_pid: int
    invocation_start: int
    inode: tuple[int, int]

    @property
    def slot(self) -> int:
        return int(self.path.parent.name[4:])

    def revalidate(self) -> None:
        rows = _processes()
        current = _admit(self.path, self.invocation_pid, self.invocation_start,
                         self.label, rows)
        if current is None or (current.rundir, current.wrapper_pid,
                               current.emu_pid, current.start, current.inode) != (
                                   self.rundir, self.wrapper_pid, self.emu_pid,
                                   self.start, self.inode):
            raise LeaseError("owned slot lease changed during measurement")

    def read_log(self) -> str:
        self.revalidate()
        try:
            text = (self.rundir / "boot.log").read_text(errors="replace")
        except FileNotFoundError:
            text = ""
        self.revalidate()
        return text

    def terminate(self) -> None:
        self.revalidate()
        os.kill(self.wrapper_pid, 15)

    def read_final_log(self) -> str:
        # The wrapper may release its lease on exit; the pinned directory and
        # launch record still identify the retained log after that release.
        if self.rundir.is_symlink() or not self.rundir.is_dir():
            raise LeaseError("pinned run directory disappeared or became a symlink")
        stat = self.rundir.stat()
        if (stat.st_dev, stat.st_ino) != self.inode or _fields(
                self.rundir / "launch").get("label") != self.label:
            raise LeaseError("pinned run directory changed before final log read")
        try:
            return (self.rundir / "boot.log").read_text(errors="replace")
        except OSError as exc:
            raise LeaseError(f"cannot read pinned final log: {exc}") from exc


def _admit(path: Path, invocation_pid: int, invocation_start: int,
           label: str, rows: dict[int, tuple[int, str]]) -> RunLease | None:
    if path.is_symlink() or not path.is_file() or not path.parent.name.startswith("slot"):
        return None
    try:
        lease = _fields(path)
    except LeaseError:
        return None  # A foreign lease may disappear while scanning.
    wrapper_text = lease.get("wrapper_pid", "")
    if not wrapper_text.isdigit() or not _descends(int(wrapper_text), invocation_pid, rows):
        return None
    wrapper_pid = int(wrapper_text)
    # Once our wrapper owns a lease, any missing or contradictory field is a
    # refusal. Skipping it could adopt a second boot in the same second.
    for key in ("emu_pid", "start"):
        if not lease.get(key):
            # The wrapper publishes its lease before appending emu_pid.
            return None
        if not lease[key].isdigit():
            raise LeaseError(f"owned slot lease lacks numeric {key}")
    emu_pid, start = int(lease["emu_pid"]), int(lease["start"])
    if lease.get("label") != label or start < invocation_start:
        raise LeaseError("owned slot lease label or start disagrees with invocation")
    rundir = Path(lease.get("rundir", ""))
    if not rundir.is_absolute() or rundir.is_symlink() or not rundir.is_dir():
        raise LeaseError("owned slot lease lacks a real absolute run directory")
    try:
        in_slot = rundir.parent.name == "runs" and rundir.parent.samefile(path.parent / "runs")
    except OSError:
        in_slot = False
    if not in_slot or not rundir.name.endswith(f".{wrapper_pid}"):
        raise LeaseError("owned slot lease names a foreign run directory")
    try:
        launch = _fields(rundir / "launch")
    except LeaseError:
        return None  # Launch is written before emu_pid, but allow that seam.
    if launch.get("label") != label:
        raise LeaseError("owned run launch label disagrees with lease")
    if (emu_pid not in rows or rows[emu_pid][1].startswith("Z") or
            not _descends(emu_pid, wrapper_pid, rows)):
        raise LeaseError("owned slot lease lacks a live child emulator PID")
    stat = rundir.stat()
    return RunLease(path, rundir, wrapper_pid, emu_pid, start, label,
                    invocation_pid, invocation_start, (stat.st_dev, stat.st_ino))


def wait_for_run(proc: subprocess.Popen, label: str, invocation_start: int,
                 *, root: Path = Path("/tmp/ss-slots"), timeout: float = 90) -> RunLease:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rows = _processes()
        owned = [identity for path in sorted(root.glob("slot*/lease"))
                 if (identity := _admit(path, proc.pid, invocation_start, label, rows))]
        if len(owned) > 1:
            raise LeaseError("multiple slot leases belong to this launcher")
        if owned:
            return owned[0]
        if proc.poll() is not None:
            break
        time.sleep(0.25)
    raise LeaseError("launcher exited or no owned live slot lease appeared")
