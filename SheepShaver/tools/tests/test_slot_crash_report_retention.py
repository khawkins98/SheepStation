#!/usr/bin/env python3
"""Offline contracts for ``ss-slot-boot.sh`` macOS crash-report retention (#1608).

When the emulator dies by a signal, ReportCrash writes
``SheepShaver-<date>.ips`` into DiagnosticReports. The wrapper copies a report
whose body ``pid`` equals the run's ``emu_pid`` and whose capture time is at or
after the launch into ``<RUNDIR>/crash-report-<pid>.ips``. These tests pin the
match rule (pid, never recency; launch-time lower bound), the explicit
"none found" line after an abnormal exit, and that a normal exit never waits.

No emulator is launched and the real ~/Library is never read. Structured fakes
install their disposition first and idle on a private FIFO without helper children.
A parent-owned observer authenticates the lease/generation before intentional KILL
or watchdog TERM, observes actual exit, then publishes after the real report delay.
The real watchdog clock is unchanged; an uncoordinated self-kill case remains.
"""

import os
import signal
import subprocess
import tempfile
import threading
import time
import unittest
from unittest.mock import Mock, patch
from pathlib import Path
from slot_crash_fixture import CausalCrashFixture, _parse_proc_stat


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
BANNER = "PowerPC CPU emulator by crash-report-fixture"

# Shell that writes a two-part .ips (header line + JSON body) into $REPORTS;
# {pid}, {when} and {tag} are substituted by _report().
WRITE_REPORT = (
    'printf \'{"app_name":"SheepShaver","timestamp":"%s"}\\n'
    '{\\n  "pid" : %s,\\n  "captureTime" : "%s"\\n}\\n\' '
    '"{when}" "{pid}" "{when}" > "$REPORTS/SheepShaver-{tag}.ips"'
)
NOW = '$(date "+%Y-%m-%d %H:%M:%S.00 %z")'
OLD = "2001-12-19 10:00:00.00 +0000"


class CrashReportRetentionCase(unittest.TestCase):
    def _run(self, root: Path, body: str, *, wait="3", timeout="0", dirs=None):
        reports = root / "reports"
        reports.mkdir(exist_ok=True)
        template = root / "t.prefs"
        template.write_text("machine newworld\n", encoding="utf-8")
        emulator = root / "fake-emulator"
        fixture = CausalCrashFixture(root, body, BANNER) if isinstance(body, dict) else None
        program = fixture.program() if fixture else (
            "#!/bin/bash\n" + f"REPORTS='{reports}'\necho '{BANNER}'\n{body}\n")
        emulator.write_text(program, encoding="utf-8")
        self._last_fixture = fixture
        emulator.chmod(0o755)
        env = {**os.environ,
               "NS_SLOTS_ROOT": str(root / "slots"), "NS_HOST_EXCLUSIVE_ROOT": str(root / "slots") + "-hostx",
               "NS_SLOT_CRASH_REPORT_DIRS": dirs(reports) if dirs else str(reports),
               "NS_SLOT_CRASH_REPORT_WAIT": wait}
        if fixture:
            env.update(fixture.environment(env))
        started, invoked = time.monotonic(), time.time()
        proc = subprocess.Popen(
            [str(SLOT_BOOT), "--slot", "0", "--timeout", timeout,
             "--binary", str(emulator), "--prefs", str(template)],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
        )
        try:
            if fixture:
                fixture.start(proc, invoked)
            stdout, stderr = fixture.collect() if fixture else proc.communicate(timeout=120)
            result = subprocess.CompletedProcess(proc.args, proc.returncode, stdout, stderr)
            if fixture:
                fixture.finish()
        finally:
            if fixture:
                fixture.final_packet = fixture.snapshot()
                fixture.close()
                self.assertFalse(fixture.thread.is_alive(), "fixture observer leaked")
            elif proc.poll() is None:
                proc.terminate()
                proc.communicate(timeout=15)
        elapsed = time.monotonic() - started
        provenance = [ln for ln in result.stdout.splitlines()
                      if ln.startswith("SLOT=")]
        self.assertTrue(provenance, f"no SLOT= line:\n{result.stdout}\n{result.stderr}")
        fields = dict(part.split("=", 1) for part in provenance[-1].split())
        lease = dict(line.split("=", 1) for line in
                     (root / "slots/slot0/lease").read_text().splitlines() if "=" in line)
        self.assertEqual(int(lease["wrapper_pid"]), proc.pid)
        self.assertGreaterEqual(int(lease["start"]), int(invoked))
        rundir = Path(lease["rundir"])
        self.assertEqual(rundir.parent, root / "slots/slot0/runs")
        self.assertEqual(fields["RUNDIR"], str(rundir))
        return result, rundir, reports, elapsed

    @staticmethod
    def _report(pid: str, when: str, tag: str) -> str:
        return (WRITE_REPORT.replace("{pid}", pid).replace("{when}", when)
                .replace("{tag}", tag))

    def test_matching_pid_is_retained_and_original_untouched(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Parent publishes AFTER authenticated actual exit, as ReportCrash does,
            # so this pins the bounded poll rather than a lucky single scan.
            body = {"mode": "kill", "reports": [{"delay": 1, "tag": "match"}]}
            result, rundir, reports, _ = self._run(Path(tmp), body, wait="5")
            copies = sorted(rundir.glob("crash-report-*.ips"))
            self.assertEqual(len(copies), 1, result.stderr)
            original = reports / "SheepShaver-match.ips"
            self.assertTrue(original.is_file(), "original report must be left in place")
            self.assertEqual(copies[0].read_bytes(), original.read_bytes())
            pid = copies[0].name[len("crash-report-"):-len(".ips")]
            self.assertIn(f'"pid" : {pid},', original.read_text())
            self.assertIn(f"macOS crash report retained -> {copies[0]}", result.stderr)
            self.assertNotIn("no macOS crash report found", result.stderr)
            self.assertIn("EXIT=137", result.stdout)

    def test_different_pid_is_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            body = self._report("$(( $$ + 1 ))", NOW, "other") + "\nkill -KILL $$"
            result, rundir, reports, _ = self._run(Path(tmp), body, wait="1")
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])
            self.assertTrue((reports / "SheepShaver-other.ips").is_file())
            self.assertIn("no macOS crash report found", result.stderr)

    def test_report_older_than_the_launch_is_ignored(self):
        """Same pid but captured before this run started = pid reuse, not ours."""
        with tempfile.TemporaryDirectory() as tmp:
            body = self._report("$$", OLD, "old") + "\nkill -KILL $$"
            result, rundir, _, _ = self._run(Path(tmp), body, wait="1")
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])
            self.assertIn("no macOS crash report found", result.stderr)

    def test_abnormal_exit_without_report_prints_explicit_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, rundir, _, elapsed = self._run(Path(tmp), "kill -KILL $$", wait="2")
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])
            lines = [ln for ln in result.stderr.splitlines()
                     if "no macOS crash report found" in ln]
            self.assertEqual(len(lines), 1, result.stderr)
            self.assertIn("after 2s", lines[0])
            self.assertIn("exit=137", lines[0])
            self.assertGreaterEqual(elapsed, 2.0, "the bounded wait must actually poll")

    def test_normal_exit_does_not_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, rundir, _, elapsed = self._run(Path(tmp), "exit 0", wait="300")
            self.assertIn("EXIT=0", result.stdout)
            self.assertLess(elapsed, 150.0, "a normal exit must not pay the 300s poll")
            self.assertNotIn("crash report", result.stderr)
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])

    def test_plain_nonzero_exit_does_not_wait(self):
        """exit(1) is not a signal death; ReportCrash writes nothing to wait for."""
        with tempfile.TemporaryDirectory() as tmp:
            result, _, _, elapsed = self._run(Path(tmp), "exit 1", wait="300")
            self.assertIn("EXIT=1", result.stdout)
            self.assertLess(elapsed, 150.0, "a plain exit must not pay the 300s poll")
            self.assertNotIn("no macOS crash report found", result.stderr)


    def test_watchdog_timeout_does_not_wait(self):
        """The watchdog's own TERM/KILL is not a crash; a timeout must not pay the poll."""
        with tempfile.TemporaryDirectory() as tmp:
            result, _, _, elapsed = self._run(Path(tmp), "exec sleep 30", wait="300",
                                              timeout="1")
            self.assertIn("TIMED_OUT=1", result.stdout)
            self.assertLess(elapsed, 150.0, "a timeout must not pay the 300s poll")
            self.assertNotIn("no macOS crash report found", result.stderr)


class LateReportAfterTimeoutCase(unittest.TestCase):
    """#2958: the emulator's OWN signal death must be captured even after a timeout,
    with a late (3 s / 9 s) report, and an unusable reports directory must be loud.

    ``exit 138`` stands in for SIGBUS: the wrapper sees one wait status either way,
    and a real SIGBUS from the fixture would make ReportCrash write a bash report
    into the developer's real DiagnosticReports."""

    # TERM from the watchdog arrives while the child waits; it then "dies" 138.
    # timeout=5s gives loaded CI runners margin beyond #3463's timeout=2s (which
    # still lost the lease-bind race in Contabo run 47368989208 job 145296772101)
    # without altering the production fork-based watchdog clock.
    WATCHDOG_TIMEOUT_S = "5"
    _run = CrashReportRetentionCase._run
    _report = CrashReportRetentionCase.__dict__["_report"]
    DIES_ON_TERM = {"mode": "term", "reports": []}

    def _late(self, delay, *, wait=None, pid="$me", body_extra="", when=NOW):
        assert not body_extra, "structured report fields must be explicit"
        body = {"mode": "term", "reports": [{"delay": delay, "tag": "late",
                "pid_delta": 0 if pid == "$me" else 1, "when": None if when == NOW else when}]}
        kw = {"timeout": self.WATCHDOG_TIMEOUT_S}
        if wait is not None:
            kw["wait"] = wait
        return body, kw

    def _run_default(self, root, body, **kw):
        # empty wait = not numeric = the wrapper's own default (15 s), which is under test
        return self._run(root, body, wait="", **kw)

    def _launch(self, rundir):
        return (rundir / "launch").read_text()

    def test_report_after_3s_is_captured_after_a_timeout(self):
        with tempfile.TemporaryDirectory() as tmp:
            body, kw = self._late(3)
            result, rundir, _, elapsed = self._run_default(Path(tmp), body, **kw)
            self.assertIn("TIMED_OUT=1", result.stdout)
            self.assertIn("EXIT=138", result.stdout)
            self.assertEqual(len(list(rundir.glob("crash-report-*.ips"))), 1, result.stderr)
            self.assertIn("macOS crash report retained", result.stderr)
            self.assertIn("crash_report=captured", self._launch(rundir))
            self.assertGreaterEqual(elapsed, 3.0)

    def test_report_after_9s_is_captured_with_the_default_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            body, kw = self._late(9)
            result, rundir, _, elapsed = self._run_default(Path(tmp), body, **kw)
            self.assertEqual(len(list(rundir.glob("crash-report-*.ips"))), 1, result.stderr)
            self.assertIn("crash_report=captured", self._launch(rundir))
            self.assertGreaterEqual(elapsed, 9.0)

    def test_foreign_pid_report_is_not_taken_and_default_wait_is_15s(self):
        with tempfile.TemporaryDirectory() as tmp:
            body, kw = self._late(1, pid="$(( $$ + 1 ))")
            result, rundir, reports, elapsed = self._run_default(Path(tmp), body, **kw)
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])
            self.assertTrue((reports / "SheepShaver-late.ips").is_file())
            self.assertIn("after 15s", result.stderr)
            self.assertIn("crash_report=none-after-15s", self._launch(rundir))
            self.assertGreaterEqual(elapsed, 15.0)

    def test_same_pid_other_process_name_is_not_taken(self):
        with tempfile.TemporaryDirectory() as tmp:
            body = {"mode": "term", "reports": [{"delay": 1, "tag": "name",
                    "header": {"app_name": "x"}, "body": {"procName": "Finder"}}]}
            result, rundir, _, _ = self._run(Path(tmp), body, wait="3",
                                             timeout=self.WATCHDOG_TIMEOUT_S)
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])
            self.assertIn("no macOS crash report found", result.stderr)

    def test_report_from_the_future_is_not_taken(self):
        with tempfile.TemporaryDirectory() as tmp:
            body, kw = self._late(1, when="2099-01-01 00:00:00.00 +0000")
            result, rundir, _, _ = self._run(Path(tmp), body, wait="3", **kw)
            self.assertEqual(list(rundir.glob("crash-report-*.ips")), [])

    def test_wrapper_term_after_timeout_pays_no_wait(self):
        """143 -> 124 is our own signal; the 15 s poll must not be added to it."""
        with tempfile.TemporaryDirectory() as tmp:
            # A 300 s poll with a bound of 150 s: the separation is wide enough that
            # a slow host (the wrapper's own startup took >10 s at load 40+) cannot
            # reach the bound, yet a wrongly-paid wait cannot hide. A correct run
            # never pays the poll, so the wide gap costs no test time.
            result, _, _, elapsed = self._run(Path(tmp), "exec sleep 120", wait="300", timeout="1")
            self.assertIn("EXIT=124", result.stdout)
            self.assertLess(elapsed, 150.0)
            self.assertNotIn("crash report", result.stderr)

    def _mode_dir(self, root, name, mode):
        d = root / name
        d.mkdir()
        d.chmod(mode)
        return d

    def test_every_directory_unreadable_is_reported_loudly_without_the_wait(self):
        if os.geteuid() == 0:
            self.skipTest("root ignores directory modes")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            d1 = self._mode_dir(root, "d1", 0o000)
            d2 = self._mode_dir(root, "d2", 0o000)
            try:
                result, rundir, _, elapsed = self._run(
                    root, self.DIES_ON_TERM, wait="300", timeout=self.WATCHDOG_TIMEOUT_S,
                    dirs=lambda reports: f"{d1}:{d2}")
            finally:
                d1.chmod(0o755); d2.chmod(0o755)
            self.assertEqual(result.stderr.count("WARNING crash-report directory UNUSABLE"), 2)
            self.assertIn("every reports directory is unreadable", result.stderr)
            self.assertNotIn("no macOS crash report found", result.stderr)
            self.assertIn("crash_report=dir-unreadable", self._launch(rundir))
            self.assertLess(elapsed, 150.0, "nothing can arrive; the 300 s wait must be skipped")

    def test_one_unreadable_directory_still_polls_the_usable_one(self):
        """The root:_analyticsusers 770 /Library directory must not cost the ~/Library report."""
        if os.geteuid() == 0:
            self.skipTest("root ignores directory modes")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bad = self._mode_dir(root, "bad", 0o000)
            body, kw = self._late(3)
            try:
                result, rundir, _, elapsed = self._run(
                    root, body, wait="30", dirs=lambda reports: f"{bad}:{reports}", **kw)
            finally:
                bad.chmod(0o755)
            self.assertEqual(len(list(rundir.glob("crash-report-*.ips"))), 1, result.stderr)
            self.assertIn(f"UNUSABLE: {bad}", result.stderr)
            self.assertIn("crash_report=captured", self._launch(rundir))
            self.assertGreaterEqual(elapsed, 3.0)

    def test_the_wrapper_never_writes_into_the_reports_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, rundir, reports, _ = self._run(Path(tmp), self.DIES_ON_TERM,
                                                   wait="1", timeout=self.WATCHDOG_TIMEOUT_S)
            self.assertEqual(list(reports.iterdir()), [])
            self.assertIn("crash_report=none-after-1s", self._launch(rundir))

    def test_nonobject_header_does_not_abort_the_scan(self):
        with tempfile.TemporaryDirectory() as tmp:
            body = {"mode": "term", "reports": [
                {"delay": 0, "tag": "a", "header": [1], "capture": False},
                {"delay": 1, "tag": "b"}]}
            result, rundir, _, _ = self._run(Path(tmp), body, wait="5",
                                             timeout=self.WATCHDOG_TIMEOUT_S)
            self.assertEqual(len(list(rundir.glob("crash-report-*.ips"))), 1, result.stderr)
            self.assertNotIn("Traceback", result.stderr)

    def test_wrapper_kill_after_ignored_term_pays_no_wait(self):
        """The emulator ignores TERM, so the wrapper escalates to KILL: EXIT=137 is ours."""
        with tempfile.TemporaryDirectory() as tmp:
            body = {"mode": "ignore", "reports": []}
            result, rundir, _, elapsed = self._run(Path(tmp), body, wait="300",
                                                   timeout=self.WATCHDOG_TIMEOUT_S)
            self.assertIn("EXIT=137", result.stdout)
            self.assertIn("TIMED_OUT=1", result.stdout)
            self.assertNotIn("crash report", result.stderr)
            self.assertNotIn("crash_report=", self._launch(rundir))
            self.assertLess(elapsed, 150.0)


class CausalFixtureCleanupCase(unittest.TestCase):
    def test_identity_refusal_and_signal_race_still_drain_and_join(self):
        # These failures must refuse unverified signals without abandoning the
        # owned wrapper or a reporter that could race temporary-root removal.
        cases = (("generation", AssertionError), ("observation", PermissionError),
                 ("signal-race", ProcessLookupError))
        for kind, error in cases:
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                fixture = CausalCrashFixture(Path(tmp), {"mode": "kill"}, BANNER)
                fixture.proc = Mock(pid=90001)
                fixture.proc.poll.return_value = None
                fixture.pid, fixture.birth = 90002, "bound-generation"
                fixture.thread = threading.Thread(target=fixture.stop.wait)
                fixture.thread.start()
                fixture.thread.join = Mock(wraps=fixture.thread.join)
                if kind == "observation":
                    fixture.identity = Mock(side_effect=PermissionError("unreadable"))
                else:
                    parent = 90000 if kind == "generation" else fixture.proc.pid
                    fixture.identity = Mock(return_value=(parent, fixture.birth, "S"))
                with patch("slot_crash_fixture.os.kill", side_effect=ProcessLookupError) as kill:
                    with self.assertRaises(error):
                        fixture.close()
                    if kind == "signal-race":
                        kill.assert_called_once_with(fixture.pid, signal.SIGKILL)
                    else:
                        kill.assert_not_called()
                fixture.proc.terminate.assert_called_once_with()
                fixture.proc.communicate.assert_called_once_with(timeout=15)
                fixture.thread.join.assert_called_once_with(5)
                self.assertFalse(fixture.thread.is_alive())
                with self.assertRaises(OSError):
                    os.fstat(fixture.fd)

    def test_linux_proc_stat_parser_handles_comm_punctuation_and_rejects_malformed(self):
        tail = " ".join(["0"] * 17) + " 987654321 0 0"
        ppid, birth, state = _parse_proc_stat(f"4076973 (fake (emu) v1) S 4076142 {tail}\n")
        self.assertEqual((ppid, birth, state), (4076142, "proc-starttime:987654321", "S"))
        zombie_ppid, zombie_birth, zombie_state = _parse_proc_stat(
            f"4076973 (fake) Z 4076142 {tail}\n")
        self.assertEqual((zombie_ppid, zombie_birth), (4076142, "proc-starttime:987654321"))
        self.assertTrue(zombie_state.startswith("Z"))
        for bad in ("", "4076973 fake S 4076142 " + tail, "4076973 (fake) S 4076142",
                    f"4076973 (fake) S notapid {tail}"):
            with self.subTest(bad=bad), self.assertRaises(AssertionError):
                _parse_proc_stat(bad)


if __name__ == "__main__":
    unittest.main()
