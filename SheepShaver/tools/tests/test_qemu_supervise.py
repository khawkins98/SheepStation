#!/usr/bin/env python3
"""Tests for qemu-supervise.py -- the exact-PID custody supervisor (#1232).

Every child here is a fake: a short `python3 -c` script this test owns end to end.
NOTHING in this file launches QEMU, boots a guest, or touches qemu-rig.sh. That is a
design requirement of the tool, not a limitation of the tests: a custody instrument
whose only proof is a guest run is an instrument nobody can re-audit.

Run: python3 SheepShaver/tools/test_qemu_supervise.py
"""

import contextlib
import importlib.util
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
TOOL = HERE / "qemu_oracle/qemu-supervise.py"

_spec = importlib.util.spec_from_file_location("qemu_supervise", TOOL)
qs = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(qs)


# Hang-only bound for one supervisor run (#2063). Each run returns as soon as the
# supervisor exits, so a healthy run never spends it. The stops under test are
# ordered by events the fake child announces (--stop-on-marker), not by how fast
# a loaded host starts a Python child.
HANG_S = 600


def run_tool(args, timeout=HANG_S):
    return subprocess.run(
        [sys.executable, str(TOOL)] + args,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout,
    )


def read_jsonl(out_dir):
    path = Path(out_dir) / "supervision.jsonl"
    rows = []
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line:
                rows.append(json.loads(line))
    return rows


def event(rows, name):
    for row in rows:
        if row["event"] == name:
            return row
    return None


def events(rows, name):
    return [row for row in rows if row["event"] == name]


# --- fake children -----------------------------------------------------------------
# Kept as source strings so each test names exactly the behaviour it depends on.
# Every long-lived fake sleeps 60s, not forever: if a test ever fails BEFORE its
# cleanup runs, the leftover process expires on its own instead of sitting on a
# shared host that other agents' emulators are also using.

CHILD_EXIT_7 = "import sys; print('hello'); sys.exit(7)"

CHILD_IGNORES_TERM = (
    "import signal, sys, time\n"
    "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
    "print('armed', flush=True)\n"
    "time.sleep(60)\n"
)

CHILD_FLOOD = (
    "import sys\n"
    "for i in range(200000):\n"
    "    sys.stdout.write('LINE%08d-padding-padding-padding\\n' % i)\n"
    "sys.stdout.flush()\n"
)

CHILD_MARKER_THEN_SLEEP = (
    "import sys, time\n"
    "print('warming', flush=True)\n"
    "time.sleep(0.3)\n"
    "print('READY-MARKER', flush=True)\n"
    "time.sleep(60)\n"
)

CHILD_SLEEP_LONG = "import time; print('up', flush=True); time.sleep(60)"

CHILD_WRITES_PIDFILE = (
    "import os, sys, time\n"
    "open(sys.argv[1], 'w').write(str(os.getpid()))\n"
    "print('pidfile written', flush=True)\n"
    "time.sleep(60)\n"
)


class TerminalStatusTests(unittest.TestCase):
    def test_child_that_exits_on_its_own_keeps_its_real_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = run_tool(["--out-dir", tmp, "--", sys.executable, "-c", CHILD_EXIT_7])
            rows = read_jsonl(tmp)
            final = event(rows, "custody_final")
            self.assertEqual(final["stop_trigger"], "child-exited")
            self.assertEqual(final["stop_method"], "self-exit")
            self.assertTrue(final["child_wait_status"]["available"])
            self.assertEqual(final["child_wait_status"]["exit_code"], 7)
            self.assertFalse(final["unresolved"])
            # The supervisor's own code is 0 while the child's is 7: they are separate
            # facts and the record must not conflate them.
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(event(rows, "supervisor_exit")["supervisor_exit_code"], 0)

    def test_signal_death_is_reported_as_a_signal_not_an_exit_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--stop-after", "0.3", "--term-grace", "2",
                      "--", sys.executable, "-c", CHILD_SLEEP_LONG])
            final = event(read_jsonl(tmp), "custody_final")
            status = final["child_wait_status"]
            self.assertTrue(status["available"])
            self.assertIsNone(status["exit_code"])
            self.assertEqual(status["signal_name"], "SIGTERM")

    def test_unavailable_is_spelled_out(self):
        # Constructed directly: the honest-receipt path must be reachable and must say
        # UNAVAILABLE rather than borrowing a number from somewhere else.
        class Stub:
            returncode = None

            def wait(self, timeout=None):
                raise subprocess.TimeoutExpired("child", timeout)

        status = qs.wait_status_record(Stub(), timeout=0.01)
        self.assertFalse(status["available"])
        self.assertEqual(status["value"], "UNAVAILABLE")


class BoundedStopTests(unittest.TestCase):
    def test_sigterm_first_then_sigkill_when_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Stop on the child's own "armed" line, printed after SIG_IGN is
            # installed. The old --stop-after 0.5 raced Python start-up: on a
            # loaded host SIGTERM landed before SIG_IGN, the child died of it,
            # and the escalation this test exists to see never happened (#2063).
            proc = run_tool(["--out-dir", tmp, "--stop-on-marker", "armed",
                             "--term-grace", "1.0",
                             "--", sys.executable, "-c", CHILD_IGNORES_TERM])
            rows = read_jsonl(tmp)
            sent = [row["signal"] for row in events(rows, "signal_sent")]
            self.assertEqual(sent, ["SIGTERM", "SIGKILL"])
            final = event(rows, "custody_final")
            self.assertEqual(final["stop_method"], "sigkill")
            self.assertEqual(final["child_wait_status"]["signal_name"], "SIGKILL")
            self.assertIsNotNone(final["stop_latency_s"])
            # The stop is bounded: the child ignores SIGTERM and would otherwise sleep
            # its full 60 s and exit 0 on its own. A SIGKILL wait status (asserted
            # above) is the event-level proof that escalation happened, so no wall
            # clock is needed for it. The grace lower bound only grows under load.
            self.assertGreaterEqual(final["stop_latency_s"], 1.0)
            self.assertFalse(final["unresolved"])
            self.assertEqual(proc.returncode, 0)

    def test_a_child_that_honours_sigterm_is_not_escalated(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--stop-after", "0.3", "--term-grace", "5",
                      "--", sys.executable, "-c", CHILD_SLEEP_LONG])
            rows = read_jsonl(tmp)
            sent = [row["signal"] for row in events(rows, "signal_sent")]
            self.assertEqual(sent, ["SIGTERM"])
            self.assertEqual(event(rows, "custody_final")["stop_method"], "sigterm")


class CaptureBoundTests(unittest.TestCase):
    def test_byte_cap_bounds_the_captured_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--max-bytes", "4096", "--max-lines", "10000000",
                      "--", sys.executable, "-c", CHILD_FLOOD])
            size = os.path.getsize(Path(tmp) / "child-output.log")
            self.assertLessEqual(size, 4096)
            summary = event(read_jsonl(tmp), "capture_summary")
            self.assertTrue(summary["capped"])
            self.assertEqual(summary["cap_reason"], "byte-cap")
            self.assertLessEqual(summary["bytes_written"], 4096)
            # The cap is on what is KEPT; the child kept producing and the record says so.
            self.assertGreater(summary["bytes_seen"], summary["bytes_written"])

    def test_line_cap_bounds_the_captured_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--max-lines", "25", "--max-bytes", "100000000",
                      "--", sys.executable, "-c", CHILD_FLOOD])
            text = (Path(tmp) / "child-output.log").read_bytes()
            self.assertEqual(text.count(b"\n"), 25)
            summary = event(read_jsonl(tmp), "capture_summary")
            self.assertTrue(summary["capped"])
            self.assertEqual(summary["cap_reason"], "line-cap")
            self.assertEqual(summary["lines_written"], 25)
            self.assertGreater(summary["lines_seen"], 25)

    def test_uncapped_run_is_not_labelled_capped(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--", sys.executable, "-c", CHILD_EXIT_7])
            summary = event(read_jsonl(tmp), "capture_summary")
            self.assertFalse(summary["capped"])
            self.assertIsNone(summary["cap_reason"])
            self.assertEqual(summary["bytes_written"], summary["bytes_seen"])


class EarlyStopTests(unittest.TestCase):
    def test_marker_stop_is_attributed_to_the_marker(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--stop-on-marker", "READY-MARKER",
                      "--term-grace", "5",
                      "--", sys.executable, "-c", CHILD_MARKER_THEN_SLEEP])
            rows = read_jsonl(tmp)
            trigger = event(rows, "early_stop_triggered")
            self.assertEqual(trigger["trigger"], "marker")
            self.assertEqual(trigger["marker"], "READY-MARKER")
            self.assertEqual(event(rows, "custody_final")["stop_trigger"], "marker")

    def test_elapsed_stop_is_attributed_to_the_deadline(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--stop-after", "0.4", "--term-grace", "5",
                      "--", sys.executable, "-c", CHILD_SLEEP_LONG])
            rows = read_jsonl(tmp)
            self.assertEqual(event(rows, "early_stop_triggered")["trigger"],
                             "elapsed-deadline")

    def test_self_exit_is_not_attributed_to_an_early_stop(self):
        with tempfile.TemporaryDirectory() as tmp:
            # --stop-after is far past any plausible start-up: the event under test
            # is the child exiting first, and a loaded host must not reorder it.
            run_tool(["--out-dir", tmp, "--stop-after", "300",
                      "--stop-on-marker", "NEVER-APPEARS",
                      "--", sys.executable, "-c", CHILD_EXIT_7])
            rows = read_jsonl(tmp)
            self.assertIsNone(event(rows, "early_stop_triggered"))
            self.assertEqual(events(rows, "signal_sent"), [])
            self.assertEqual(event(rows, "custody_final")["stop_trigger"], "child-exited")


class JournalTests(unittest.TestCase):
    def test_every_line_is_json_with_schema_and_ordered_sequence(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--", sys.executable, "-c", CHILD_EXIT_7])
            rows = read_jsonl(tmp)
            self.assertGreater(len(rows), 4)
            for index, row in enumerate(rows, start=1):
                self.assertEqual(row["schema"], "qemu-supervise/1")
                self.assertEqual(row["seq"], index)
                self.assertIn("t_wall", row)
                self.assertIn("t_rel", row)

    def test_record_survives_the_supervisor_being_killed_mid_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            sup = subprocess.Popen(
                [sys.executable, str(TOOL), "--out-dir", tmp, "--stop-after", "120",
                 "--", sys.executable, "-c", CHILD_SLEEP_LONG],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            child_pid = None
            deadline = time.monotonic() + HANG_S
            while time.monotonic() < deadline:
                try:
                    rows = read_jsonl(tmp)
                except OSError:
                    rows = []
                started = event(rows, "child_started")
                # Also wait for the child's one output line to reach the capture.
                # Killing the supervisor closes the child's stdout pipe; a child
                # still starting up on a loaded host then died of SIGPIPE on its
                # first print, and the probe below saw no process (#2063). Once
                # "up" is captured the child writes nothing more.
                try:
                    captured = (Path(tmp) / "child-output.log").read_text()
                except OSError:
                    captured = ""
                if started and "up" in captured:
                    child_pid = started["child_pid"]
                    break
                time.sleep(0.05)
            self.assertIsNotNone(child_pid, "child_started or its output never appeared")
            # SIGKILL the supervisor: no atexit, no flush, nothing cooperative.
            os.kill(sup.pid, signal.SIGKILL)
            sup.wait(timeout=HANG_S)
            try:
                rows = read_jsonl(tmp)  # still parses: every record was flushed as written
                self.assertEqual(event(rows, "child_started")["child_pid"], child_pid)
                # And the record is what makes cleanup possible by EXACT PID.
                self.assertTrue(qs.Custody.probe(child_pid))
            finally:
                try:
                    os.kill(child_pid, signal.SIGKILL)
                except OSError:
                    pass


class CustodyNegativeControlTests(unittest.TestCase):
    """The tool must not be usable as a way to kill something it does not own."""

    def test_custody_refuses_a_pid_it_did_not_start(self):
        custody = qs.Custody()
        custody.adopt(os.getpid())
        with self.assertRaises(qs.NotOwnedError):
            custody.signal(os.getpid() + 1, signal.SIGTERM)

    def test_custody_refuses_to_dress_a_probe_up_as_a_signal(self):
        custody = qs.Custody()
        custody.adopt(os.getpid())
        with self.assertRaises(qs.NotOwnedError):
            custody.signal(os.getpid(), 0)

    def test_the_cli_offers_no_way_to_name_a_foreign_pid(self):
        parser = qs.build_parser()
        for flag in ("--pid", "--signal-pid", "--attach", "--kill-pid"):
            with open(os.devnull, "w", encoding="utf-8") as quiet:
                with contextlib.redirect_stderr(quiet):
                    with self.assertRaises(SystemExit):
                        parser.parse_args([flag, "1", "--out-dir", "/tmp/x", "--", "true"])

    def test_the_source_never_kills_by_name(self):
        source = TOOL.read_text(encoding="utf-8")
        for forbidden in ("pkill", "killall", "killpg"):
            self.assertNotIn(forbidden + "(", source)
            self.assertNotIn('"' + forbidden, source)

    def test_an_observed_pid_is_recorded_but_never_signalled(self):
        with tempfile.TemporaryDirectory() as tmp:
            pidfile = os.path.join(tmp, "fake.pid")
            # Stop on the child's line announcing the pid file is written. The old
            # --stop-after 1.0 raced Python start-up: on a loaded host the stop came
            # before the file existed and no observation was recorded (#2063).
            run_tool(["--out-dir", tmp, "--stop-on-marker", "pidfile written",
                      "--term-grace", "5",
                      "--observe-pid-file", pidfile,
                      "--", sys.executable, "-c", CHILD_WRITES_PIDFILE, pidfile])
            rows = read_jsonl(tmp)
            observed = event(rows, "observed_pid")
            self.assertIsNotNone(observed)
            self.assertFalse(observed["owned"])
            # In this fixture the observed PID IS the child, so it is recorded twice:
            # once as the owned child and once as a read-only observation. Signals are
            # attributed to the child record only; the observation carries no wait status.
            terminal = event(rows, "observed_pid_terminal")
            self.assertFalse(terminal["wait_status"]["available"])
            self.assertEqual(terminal["wait_status"]["value"], "UNAVAILABLE")


class UsageTests(unittest.TestCase):
    def test_no_command_is_a_usage_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = run_tool(["--out-dir", tmp])
            self.assertEqual(proc.returncode, 2)

    def test_refuses_to_mix_two_runs_in_one_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_tool(["--out-dir", tmp, "--", sys.executable, "-c", CHILD_EXIT_7])
            again = run_tool(["--out-dir", tmp, "--", sys.executable, "-c", CHILD_EXIT_7])
            self.assertEqual(again.returncode, 2)
            self.assertIn("refusing", again.stderr.decode())


if __name__ == "__main__":
    unittest.main()
