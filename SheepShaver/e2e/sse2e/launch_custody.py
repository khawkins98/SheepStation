"""Private launch-group custody before a guest has published an admissible lease.

The custodian stays an unreaped direct child until close(), even after the backend
exits. Its reserved PID therefore cannot become somebody else's group number.
This licenses cancellation only; guest observation still needs the exact slot lease.
The trusted launch chain must keep helpers in this group; deliberately detached
services (such as the optional measurement gate holder) are outside its custody.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import time


PENDING_LIMIT = 355.0  # includes prelaunch/admission; cleanup finishes before six minutes.
TERM_GRACE = 3.0


def _live_group_members(group, *, exclude=None, timeout=None):
    # A census run by the custodian must not count its own ps as a survivor.
    result = subprocess.run(["ps", "-axo", "pgid=,pid=,stat="],
                            capture_output=True, text=True, check=True, timeout=timeout,
                            start_new_session=exclude is not None)
    group_id, excluded_pid = str(group), str(exclude)
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) != 3:
            continue
        pgid, pid, state = fields
        if (pgid == group_id and pid != excluded_pid
                and not state.startswith("Z") and "E" not in state[1:]):
            return True
    return False


class LaunchCustody:
    def __init__(self, command, *, directory: Path, pending_limit=PENDING_LIMIT, **kwargs):
        directory.mkdir()
        self.status = directory / "exit.json"
        self.launched_at = time.monotonic()
        self.pending_limit = pending_limit
        self.args = command
        self.returncode = None
        self.closed = False
        self._bound = False
        self._output, self._reader = [], None
        read_fd, self.control = os.pipe()
        inherited = tuple(kwargs.pop("pass_fds", ()))
        try:
            self.owner = subprocess.Popen(
                [sys.executable, str(Path(__file__).resolve()), str(read_fd), str(self.status),
                 json.dumps(inherited), str(pending_limit), *map(str, command)],
                start_new_session=True, pass_fds=(read_fd, *inherited), **kwargs)
        except BaseException:
            os.close(self.control)
            raise
        finally:
            os.close(read_fd)
        self.pid, self.stdout = self.owner.pid, self.owner.stdout
        try:
            (directory / "custody.json").write_text(json.dumps({
                "group_leader": self.pid, "pending_limit_s": pending_limit,
                "launched_monotonic": self.launched_at}) + "\n")
        except BaseException:
            self.close()
            raise

    def poll(self):
        # Never poll/reap owner here: an exited backend can leave live helpers.
        if self.returncode is None and self.status.exists():
            self.returncode = json.loads(self.status.read_text())["exit"]
        return self.returncode

    def wait(self, timeout=None):
        deadline = None if timeout is None else time.monotonic() + timeout
        while self.poll() is None:
            if deadline is not None and time.monotonic() >= deadline:
                raise subprocess.TimeoutExpired(self.args, timeout)
            time.sleep(.02)
        return self.returncode

    def binding_deadline(self, timeout):
        # Restart gets one new pending window, not a renewed window on every poll.
        if self._bound:
            self.launched_at = time.monotonic()
            self._bound = False
        deadline = min(time.monotonic() + timeout, self.launched_at + self.pending_limit)
        self._update_deadline(deadline)
        return deadline

    def bound(self):
        # Exact lease observation now owns the existing 355s per-boot watchdog.
        self._update_deadline(None)
        self._bound = True

    def _update_deadline(self, deadline):
        if self.control is not None:
            try:
                os.write(self.control, (json.dumps(deadline) + "\n").encode())
            except BrokenPipeError:
                pass  # expired custodian; bind must still refuse missing identity

    def terminate(self):
        self.close()

    def close(self):
        if self.closed:
            return
        if self.control is not None:
            os.close(self.control)  # EOF also cancels if the harness itself exits.
            self.control = None
        # Keep the leader unreaped through fallback too: an unexpected custodian
        # death must not strand a helper, and its reserved PID still owns this
        # group number. A reaped leader can no longer license any group signal.
        began = time.monotonic()
        deadline = began + 10
        fallback_sent = False
        while self._group_live():
            if not fallback_sent and time.monotonic() - began >= 4:
                if self.owner.returncode is not None:
                    raise RuntimeError("launch custody leader was prematurely reaped")
                try:
                    os.killpg(self.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                fallback_sent = True
            if time.monotonic() >= deadline:
                raise RuntimeError("owned launch group cleanup did not settle")
            time.sleep(.02)
        self.owner.wait(timeout=1)
        self.closed = True
        if self.returncode is None:
            self.poll()
            if self.returncode is None:
                self.returncode = self.owner.returncode
        (self.status.parent / "settled.json").write_text(json.dumps({
            "group_leader": self.pid, "group_settled": True,
            "backend_exit": self.returncode, "custodian_exit": self.owner.returncode}) + "\n")

    def _group_live(self):
        return _live_group_members(self.pid)

    def communicate(self, timeout=None):
        # app_refusal captures output without an OutputReader. The custodian
        # closes its copies of the output descriptors when the backend exits.
        import threading
        if self._reader is None:
            self._reader = threading.Thread(
                target=lambda: self._output.append(self.stdout.read()), daemon=True)
            self._reader.start()
        thread = self._reader
        self.wait(timeout)
        thread.join(timeout=2)
        if thread.is_alive():
            raise subprocess.TimeoutExpired(self.args, timeout)
        return "".join(self._output), None


def _supervise(control, status, inherited, pending_limit, command):
    # Caught (not ignored) signals reset to defaults in exec'd children. The
    # custodian itself must survive TERM until it has killed surviving helpers.
    # Preserve the offline suite's real-launch tripwire in this fresh interpreter.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import sse2e  # noqa: F401
    if os.getpgrp() != os.getpid():
        raise RuntimeError("launch custodian must own its private group")
    signal.signal(signal.SIGTERM, lambda *_: None)
    signal.signal(signal.SIGINT, lambda *_: None)
    try:
        child = subprocess.Popen(command, pass_fds=inherited)
        for fd in inherited:
            os.close(fd)
        published = False
        deadline = time.monotonic() + pending_limit
        buffered = b""
        reason = "control-eof"
        while True:
            if deadline is not None and time.monotonic() >= deadline:
                reason = "pending-deadline"
                break
            if select.select([control], [], [], .02)[0]:
                chunk = os.read(control, 4096)
                if not chunk:
                    break
                buffered += chunk
                while b"\n" in buffered:
                    record, buffered = buffered.split(b"\n", 1)
                    deadline = json.loads(record)
            code = child.poll()
            if code is not None and not published:
                temporary = status.with_suffix(".tmp")
                temporary.write_text(json.dumps({"exit": code}) + "\n")
                temporary.replace(status)
                published = True
                os.close(1)
                os.close(2)
    except BaseException as exc:
        temporary = status.with_suffix(".tmp")
        temporary.write_text(json.dumps({"exit": 127, "error": repr(exc)}) + "\n")
        temporary.replace(status)
    finally:
        try:
            (status.parent / "stop.json").write_text(json.dumps({
                "group_leader": os.getpid(),
                "reason": locals().get("reason", "supervisor-error")}) + "\n")
        except OSError:
            pass  # evidence-write failure must never skip group teardown
        # The group leader is this still-running process, so even a backend
        # parent that died before publishing a lease cannot escape cancellation.
        group = os.getpgrp()
        os.killpg(group, signal.SIGTERM)
        deadline = time.monotonic() + TERM_GRACE
        # Backends can exit before their helpers. Only a group census can
        # shorten the grace period, and a failed census retains the full cap.
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                if not _live_group_members(group, exclude=os.getpid(), timeout=remaining):
                    break
            except (OSError, subprocess.SubprocessError):
                time.sleep(max(0.0, deadline - time.monotonic()))
                break
            time.sleep(min(.05, max(0.0, deadline - time.monotonic())))
        # Keep the final group signal while this custodian still owns the
        # PGID, including when a helper was missed by the process census.
        os.killpg(group, signal.SIGKILL)


if __name__ == "__main__":
    _supervise(int(sys.argv[1]), Path(sys.argv[2]), tuple(json.loads(sys.argv[3])),
               float(sys.argv[4]), sys.argv[5:])
