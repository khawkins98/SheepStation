#!/usr/bin/env python3
"""Exact-PID custody supervisor for one child process, emitting `supervision.jsonl`.

WHY THIS EXISTS (#1232, part of #1151). Accepted #1151 QEMU evidence packets are
attributed to a per-run supervisor that lived in a `/private/tmp` packet directory
and was erased by the OS purge. `docs/newworld-boot/I1151-QEMU-EXPLORATORY-20260908.md`
cites its `supervision.jsonl` five times; nothing in the tree emitted it. A receipt
may not depend on an instrument that exists only inside a purge-eligible run
directory, so the mechanism lives here instead.

WHAT THIS IS NOT. This tool is NEW. It did not produce the historical packets and
does not make them reproducible. Its record shape is derived from what those packets
CLAIM (exact-PID ownership, argv custody, a bounded stop, an interrupted terminal
phase, honest `UNAVAILABLE` wait status, `unresolved=` custody), not from the lost
source. Where the prose was ambiguous the narrower reading was taken; see
`SheepShaver/tools/README.md` and the "Deliberate non-features" list below.

WHAT IT DOES
  * Launches exactly one child, records its PID, and signals ONLY that PID.
  * Stops it boundedly: SIGTERM first (so the child's own exit telemetry runs),
    then SIGKILL after a grace interval, recording which was used and the measured
    stopping latency.
  * Bounds the captured output with a real byte cap and a real line cap, enforced by
    a reader that stops WRITING at the cap (it keeps draining the pipe so the child
    is not blocked into a different run, and reports how much it saw past the cap).
  * Offers an early stop -- elapsed seconds, or a caller-supplied marker in the
    child's output -- so a caller can interrupt a wrapper BEFORE its terminal phase
    (`qemu-rig.sh`'s ladder still runs `run_probe_stage`/`capture_device_tree`/
    `screendump` at its TIMEOUT stage; stopping the rig early is the only way those
    probes do not fire).
  * Records the child's true wait status when it has one, and the explicit string
    UNAVAILABLE when it does not. The supervisor's own exit code is NEVER
    substituted for the child's.

DELIBERATE NON-FEATURES (each was a live temptation; naming them keeps a later agent
from widening the tool by accident):
  * It cannot be pointed at a PID it did not start. There is no flag that takes a PID
    to signal, and `Custody.signal()` refuses any PID outside the owned set. It never
    uses `pkill`, `killall`, process names, or process groups -- other agents'
    emulators run on this host and have been killed that way before.
  * `--observe-pid-file` is READ-ONLY: it records a grandchild's PID (e.g. the rig's
    `qemu.pid`) and whether that exact PID is present or absent, using signal 0, which
    sends nothing. It never stops it, and it never claims that PID's wait status.
  * No monitor/QMP interaction, no `lsof` clone-holder check, no source-image
    hashing. Those belong to the rig and to the packet's own receipts.

USAGE
    python3 qemu-supervise.py --out-dir DIR [options] -- COMMAND [ARGS...]

Exit codes: 0 custody resolved; 3 custody UNRESOLVED (child not reaped);
2 usage error. These describe the SUPERVISOR, not the child.
"""

import argparse
import json
import os
import signal
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone

SCHEMA = "qemu-supervise/1"

# Named so a reader can check the mechanism, not just the number.
DEFAULT_MAX_BYTES = 16 * 1024 * 1024
DEFAULT_MAX_LINES = 200000
DEFAULT_TERM_GRACE = 10.0
POLL_INTERVAL = 0.02
READ_CHUNK = 65536


class NotOwnedError(RuntimeError):
    """Raised when something asks to signal a PID this supervisor did not start."""


def utc_now():
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%fZ")


def ps_start(pid):
    """Process start time as `ps` reports it, or None.

    A bare PID is not an identity: PIDs are reused, so "PID N is live" at the end of a
    run does not prove it is the SAME process seen at the start. Recording the start
    time at both ends turns that into a checkable claim instead of an assumed one.
    """
    try:
        out = subprocess.run(
            ["ps", "-p", str(pid), "-o", "lstart="],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=5,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    text = out.stdout.decode("utf-8", "replace").strip()
    return text or None


class Custody:
    """The only thing in this tool allowed to send a signal.

    Ownership is structural: `adopt()` is called exactly once, with the PID returned by
    our own fork/exec. Anything else raises. This is the negative control -- there is no
    code path, and no command-line flag, by which an arbitrary PID reaches `os.kill`
    with a real signal.
    """

    def __init__(self):
        self._owned = set()

    def adopt(self, pid):
        self._owned.add(int(pid))

    def owns(self, pid):
        return int(pid) in self._owned

    def signal(self, pid, sig):
        if int(sig) == 0:
            # Signal 0 is a liveness probe, not a stop; it belongs to `probe()` so that
            # "we signalled it" can never quietly mean "we looked at it".
            raise NotOwnedError("signal 0 is a probe; use Custody.probe()")
        if not self.owns(pid):
            raise NotOwnedError(
                "refusing to signal PID %s: this supervisor did not start it" % pid
            )
        os.kill(int(pid), int(sig))

    @staticmethod
    def probe(pid):
        """True if the PID exists. Sends NOTHING (signal 0). Safe on unowned PIDs.

        EPERM means the PID exists but belongs to someone else -- still 'present', and
        still not ours to touch.
        """
        try:
            os.kill(int(pid), 0)
        except ProcessLookupError:
            return False
        except PermissionError:
            return True
        except OSError:
            return True
        return True


class Journal:
    """Append-only JSONL, flushed per record.

    Flushed per record on purpose: a supervisor that is itself killed must still leave a
    usable custody record. Buffering the run and writing at exit would lose exactly the
    evidence the tool exists to produce.
    """

    def __init__(self, path, t0_mono):
        self._path = path
        self._t0 = t0_mono
        self._seq = 0
        self._lock = threading.Lock()
        self._stream = open(path, "a", encoding="utf-8")

    def record(self, event, **fields):
        with self._lock:
            self._seq += 1
            row = {
                "schema": SCHEMA,
                "seq": self._seq,
                "event": event,
                "t_wall": utc_now(),
                "t_rel": round(time.monotonic() - self._t0, 6),
            }
            row.update(fields)
            self._stream.write(json.dumps(row, sort_keys=False) + "\n")
            self._stream.flush()
        return row

    def close(self):
        with self._lock:
            self._stream.close()


class BoundedCapture:
    """Reader thread with a byte cap and a line cap, plus optional marker detection.

    THE CAP IS ON WHAT IS KEPT, NOT ON WHAT THE CHILD PRODUCES. Once either cap is
    reached the reader stops writing to the capture file but keeps draining the pipe,
    counting what it drops. Refusing to drain would block the child on a full pipe and
    silently change the run being observed -- a different experiment, not a bound. The
    record reports `bytes_seen` vs `bytes_written` so the difference is visible rather
    than implied.
    """

    def __init__(self, stream, out_path, max_bytes, max_lines, marker=None):
        self._stream = stream
        self._out = open(out_path, "wb")
        self._max_bytes = int(max_bytes)
        self._max_lines = int(max_lines)
        self._marker = marker.encode("utf-8") if marker else None
        self.bytes_seen = 0
        self.bytes_written = 0
        self.lines_seen = 0
        self.lines_written = 0
        self.capped = False
        self.cap_reason = None
        self.marker_hit = threading.Event()
        self.marker_t_rel = None
        self._tail = b""
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._t0 = time.monotonic()

    def start(self):
        self._thread.start()

    def join(self, timeout=None):
        self._thread.join(timeout)

    def _scan_marker(self, chunk):
        if self._marker is None or self.marker_hit.is_set():
            return
        # Carry the last marker-1 bytes so a marker split across two reads is still found.
        window = self._tail + chunk
        if self._marker in window:
            self.marker_t_rel = round(time.monotonic() - self._t0, 6)
            self.marker_hit.set()
        keep = len(self._marker) - 1
        self._tail = window[-keep:] if keep > 0 else b""

    def _write_bounded(self, chunk):
        if self.capped:
            return
        room = self._max_bytes - self.bytes_written
        if room <= 0:
            self.capped, self.cap_reason = True, "byte-cap"
            return
        piece = chunk[:room]
        # Line cap: keep whole lines only, so the capped file never ends mid-record in a
        # way a consumer would read as a short line.
        newlines = piece.count(b"\n")
        if self.lines_written + newlines >= self._max_lines:
            allowed = self._max_lines - self.lines_written
            cut = 0
            for _ in range(allowed):
                cut = piece.index(b"\n", cut) + 1
            piece = piece[:cut]
            self._out.write(piece)
            self._out.flush()
            self.bytes_written += len(piece)
            self.lines_written += piece.count(b"\n")
            self.capped, self.cap_reason = True, "line-cap"
            return
        self._out.write(piece)
        self._out.flush()
        self.bytes_written += len(piece)
        self.lines_written += newlines
        if len(piece) < len(chunk):
            self.capped, self.cap_reason = True, "byte-cap"

    def _run(self):
        # read1(): return whatever is already available. Plain read(n) blocks until n
        # bytes or EOF, which would delay marker detection by however long the child
        # takes to produce a full buffer -- the early stop would then fire late and the
        # measured stopping latency would be the buffer's, not the tool's.
        reader = getattr(self._stream, "read1", self._stream.read)
        try:
            while True:
                chunk = reader(READ_CHUNK)
                if not chunk:
                    break
                self.bytes_seen += len(chunk)
                self.lines_seen += chunk.count(b"\n")
                self._scan_marker(chunk)
                self._write_bounded(chunk)
        except (OSError, ValueError):
            pass
        finally:
            for handle in (self._out, self._stream):
                # Close BOTH ends here: the child's pipe read end is this thread's, and
                # leaving it open leaks a descriptor for the life of the supervisor.
                try:
                    handle.close()
                except (OSError, ValueError):
                    pass

    def summary(self):
        return {
            "bytes_seen": self.bytes_seen,
            "bytes_written": self.bytes_written,
            "lines_seen": self.lines_seen,
            "lines_written": self.lines_written,
            "byte_cap": self._max_bytes,
            "line_cap": self._max_lines,
            "capped": self.capped,
            "cap_reason": self.cap_reason,
            "cap_is_on_captured_output_only": True,
        }


def wait_status_record(proc, timeout):
    """The child's TRUE terminal status, or an explicit UNAVAILABLE.

    `proc.returncode` is negative when the child died on a signal. There is deliberately
    no fallback to the supervisor's own exit code: substituting it is exactly the
    "wrapper0 is not QEMU0" error the #1151 packets had to keep flagging by hand.
    """
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        return {"available": False, "value": "UNAVAILABLE",
                "reason": "child not reaped within the bounded final wait"}
    rc = proc.returncode
    if rc is None:
        return {"available": False, "value": "UNAVAILABLE",
                "reason": "wait returned no status"}
    if rc < 0:
        return {"available": True, "terminated_by_signal": -rc,
                "signal_name": signal.Signals(-rc).name, "exit_code": None}
    return {"available": True, "terminated_by_signal": None,
            "signal_name": None, "exit_code": rc}


def supervise(args):
    t0_mono = time.monotonic()
    out_dir = os.path.abspath(args.out_dir)
    os.makedirs(out_dir, exist_ok=True)
    jsonl_path = os.path.join(out_dir, "supervision.jsonl")
    if os.path.exists(jsonl_path) and not args.append:
        sys.stderr.write(
            "qemu-supervise: %s already exists; refusing to mix two runs in one record "
            "(pass --append if that is genuinely what you want)\n" % jsonl_path)
        return 2
    capture_path = os.path.join(out_dir, args.capture_name)

    journal = Journal(jsonl_path, t0_mono)
    custody = Custody()

    journal.record(
        "supervisor_start",
        tool="qemu-supervise.py",
        supervisor_pid=os.getpid(),
        out_dir=out_dir,
        command=list(args.command),
        capture_file=capture_path,
        policy={
            "stop_after_s": args.stop_after,
            "stop_on_marker": args.stop_on_marker,
            "term_grace_s": args.term_grace,
            "max_bytes": args.max_bytes,
            "max_lines": args.max_lines,
            "observe_pid_file": args.observe_pid_file,
        },
        note="supervisor exit code is not the child's exit code",
    )

    try:
        proc = subprocess.Popen(
            list(args.command),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            # Own session: a stray Ctrl-C on the controlling terminal must not stop the
            # child behind the supervisor's back, or the custody record would describe a
            # stop it did not make.
            start_new_session=True,
        )
    except OSError as exc:
        journal.record("child_start_failed", error=str(exc))
        journal.record("custody_final", unresolved=True,
                       child_wait_status={"available": False, "value": "UNAVAILABLE",
                                          "reason": "child never started"})
        journal.close()
        return 2

    custody.adopt(proc.pid)
    journal.record("child_started", child_pid=proc.pid,
                   child_ps_start=ps_start(proc.pid), command=list(args.command))

    capture = BoundedCapture(proc.stdout, capture_path, args.max_bytes,
                             args.max_lines, args.stop_on_marker)
    capture.start()

    observed = {"pid": None, "ps_start": None}

    def poll_observed():
        if not args.observe_pid_file or observed["pid"] is not None:
            return
        try:
            with open(args.observe_pid_file, "r", encoding="utf-8") as handle:
                text = handle.read().strip()
        except OSError:
            return
        if not text.isdigit():
            return
        pid = int(text)
        observed["pid"] = pid
        observed["ps_start"] = ps_start(pid)
        journal.record("observed_pid", pid=pid, source=args.observe_pid_file,
                       present=Custody.probe(pid), ps_start=observed["ps_start"],
                       owned=False,
                       note="read-only: this supervisor never signals this PID")

    trigger = None
    while True:
        poll_observed()
        if proc.poll() is not None:
            trigger = "child-exited"
            break
        if capture.marker_hit.is_set():
            trigger = "marker"
            break
        if args.stop_after is not None and (time.monotonic() - t0_mono) >= args.stop_after:
            trigger = "elapsed-deadline"
            break
        time.sleep(POLL_INTERVAL)
    # One last read-only look at the pid file before any signal. The loop reads it
    # before checking the stop triggers, so a file written in the same instant as
    # the marker (or just before the child exits) would otherwise go unrecorded,
    # and the record would lack the grandchild PID that exact cleanup needs (#2063).
    poll_observed()

    stop_method = "self-exit"
    stop_latency = None
    if trigger == "child-exited":
        journal.record("child_exited_on_its_own", child_pid=proc.pid)
    else:
        journal.record("early_stop_triggered", trigger=trigger,
                       marker=args.stop_on_marker if trigger == "marker" else None,
                       marker_t_rel=capture.marker_t_rel if trigger == "marker" else None,
                       child_pid=proc.pid)
        stop_started = time.monotonic()
        # SIGTERM first, always: the child's own exit telemetry (a rig's finalization
        # receipt, a plugin's atexit dump) only runs if it is asked rather than shot.
        try:
            custody.signal(proc.pid, signal.SIGTERM)
            journal.record("signal_sent", child_pid=proc.pid, signal="SIGTERM",
                           signal_number=int(signal.SIGTERM), reason=trigger)
            stop_method = "sigterm"
        except (NotOwnedError, ProcessLookupError, OSError) as exc:
            journal.record("signal_failed", child_pid=proc.pid, signal="SIGTERM",
                           error=str(exc))
        deadline = stop_started + args.term_grace
        while time.monotonic() < deadline and proc.poll() is None:
            time.sleep(POLL_INTERVAL)
        if proc.poll() is None:
            try:
                custody.signal(proc.pid, signal.SIGKILL)
                journal.record("signal_sent", child_pid=proc.pid, signal="SIGKILL",
                               signal_number=int(signal.SIGKILL),
                               reason="child still live after SIGTERM grace")
                stop_method = "sigkill"
            except (NotOwnedError, ProcessLookupError, OSError) as exc:
                journal.record("signal_failed", child_pid=proc.pid, signal="SIGKILL",
                               error=str(exc))
            kill_deadline = time.monotonic() + args.term_grace
            while time.monotonic() < kill_deadline and proc.poll() is None:
                time.sleep(POLL_INTERVAL)
        stop_latency = round(time.monotonic() - stop_started, 6)

    status = wait_status_record(proc, timeout=args.term_grace)
    capture.join(timeout=args.term_grace)
    journal.record("child_wait", child_pid=proc.pid, wait_status=status)
    journal.record("capture_summary", **capture.summary())

    child_present = Custody.probe(proc.pid)
    if not status["available"] and proc.poll() is None:
        stop_method = "failed-still-live"

    observed_terminal = None
    if observed["pid"] is not None:
        now_start = ps_start(observed["pid"])
        present = Custody.probe(observed["pid"])
        observed_terminal = {
            "pid": observed["pid"],
            "present": present,
            "ps_start_at_first_sight": observed["ps_start"],
            "ps_start_now": now_start,
            "same_process": (present and now_start is not None
                             and now_start == observed["ps_start"]),
            "wait_status": {"available": False, "value": "UNAVAILABLE",
                            "reason": "not this supervisor's child; never reaped here"},
        }
        journal.record("observed_pid_terminal", **observed_terminal)

    unresolved = not status["available"]
    journal.record(
        "custody_final",
        child_pid=proc.pid,
        stop_trigger=trigger,
        stop_method=stop_method,
        stop_latency_s=stop_latency,
        child_wait_status=status,
        child_present=child_present,
        observed_pid_terminal=observed_terminal,
        unresolved=unresolved,
        total_s=round(time.monotonic() - t0_mono, 6),
    )
    rc = 3 if unresolved else 0
    journal.record("supervisor_exit", supervisor_exit_code=rc,
                   note="this is the supervisor's code, never the child's")
    journal.close()
    return rc


def build_parser():
    parser = argparse.ArgumentParser(
        prog="qemu-supervise.py",
        description="Exact-PID custody supervisor emitting supervision.jsonl.",
        epilog="There is deliberately NO option to signal a PID this tool did not start.",
    )
    parser.add_argument("--out-dir", required=True,
                        help="directory for supervision.jsonl and the capture file")
    parser.add_argument("--capture-name", default="child-output.log",
                        help="capture file name inside --out-dir")
    parser.add_argument("--stop-after", type=float, default=None,
                        help="stop the child this many seconds after launch")
    parser.add_argument("--stop-on-marker", default=None,
                        help="stop the child when this literal string appears in its output")
    parser.add_argument("--term-grace", type=float, default=DEFAULT_TERM_GRACE,
                        help="seconds to wait after SIGTERM before SIGKILL")
    parser.add_argument("--max-bytes", type=int, default=DEFAULT_MAX_BYTES,
                        help="hard cap on CAPTURED bytes")
    parser.add_argument("--max-lines", type=int, default=DEFAULT_MAX_LINES,
                        help="hard cap on CAPTURED lines")
    parser.add_argument("--observe-pid-file", default=None,
                        help="read-only: a file holding a grandchild PID to record "
                             "presence/absence for (never signalled)")
    parser.add_argument("--append", action="store_true",
                        help="append to an existing supervision.jsonl instead of refusing")
    parser.add_argument("command", nargs=argparse.REMAINDER,
                        help="-- COMMAND [ARGS...]")
    return parser


def main(argv):
    parser = build_parser()
    args = parser.parse_args(argv)
    command = list(args.command)
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        parser.error("no command given; use: --out-dir DIR [options] -- COMMAND [ARGS...]")
    args.command = command
    if args.max_bytes <= 0 or args.max_lines <= 0:
        parser.error("--max-bytes and --max-lines must be positive")
    return supervise(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
