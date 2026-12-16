"""Typed CLI handoff and lease-bound monitoring shared by native-NVRAM stages."""
from __future__ import annotations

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
             *, timeout: float = 900):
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
                if identity is not None:
                    break
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise session.LifecycleLeaseNotPublished(
                        f"no new exact lease before launch deadline: {last}")
                time.sleep(min(.05, max(0, deadline-time.monotonic())))
            guard = session.LifecycleLeaseGuard(identity, proc.pid, started, self.binary, label)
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

    def _retain(self, row):
        if row["retained"]:
            return
        # Retention is evidence copying, not a current-generation guest score.
        # A later lease may already own the slot, but never this unique run dir.
        source = row["guard"].identity.run_dir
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
                        text = guard.read_text(guard.identity.run_dir / "boot.log")
                    except session.LifecycleLeaseExited:
                        if guard.identity.wrapper_pid in session._host_processes():
                            continue  # final dumps still belong to the exiting wrapper
                        self._retain(row)
                        row["ended"] = True
                        continue
                    except session.LifecycleLeaseError:
                        processes = session._host_processes()
                        if guard.identity.emulator_pid not in processes:
                            self._retain(row)
                            row["ended"] = True
                            continue
                        raise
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
            if guard.identity.emulator_pid in processes:
                try:
                    guard.verify()
                    os.kill(guard.identity.emulator_pid, signal.SIGTERM)
                    self.errors.append("owned guest required exceptional cleanup")
                except session.LifecycleLeaseError as exc:
                    self.errors.append(f"cleanup identity refused: {exc}")
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                processes = session._host_processes()
                live = [processes[pid] for pid in (guard.identity.emulator_pid,
                        guard.identity.wrapper_pid) if pid in processes
                        and not session._is_lease_exiting(processes[pid])
                        and not (pid == guard.identity.emulator_pid
                                 and session._is_exiting_comm(processes[pid], self.binary))]
                if not live:
                    break
                time.sleep(.1)
            if live:
                self.errors.append("owned process cleanup did not settle")
            self._retain(row)
        (self.artifacts / "monitor.json").write_text(json.dumps({
            "errors": self.errors, "runs": [r["guard"].identity.to_dict() for r in self.rows],
            "launch_custody": [{"pid": p.pid, "settled": p.closed,
                                "directory": str(p.status.parent)} for p in self.pending],
            "load5_after": os.getloadavg()[1]}, indent=2)+"\n")
