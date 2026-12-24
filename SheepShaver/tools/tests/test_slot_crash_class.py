#!/usr/bin/env python3
"""Offline contracts for ``ss-slot-boot.sh`` crash-signature classification (#2974).

When the wrapper retains a macOS crash report (#1608, #2964), it prints one
``crash_class=term-race|fault|unknown`` token (with ``term_signal=<n> (<name>)`` for the first two)
and ``route=installed|absent|unknown``, and records them in the run's ``launch`` file. The class
comes from STRUCTURED fields, never display strings:

* ``term-race``: the crashed thread's exception is EXC_BAD_ACCESS with SIGBUS or SIGSEGV, and
  ``termination`` is namespace SIGNAL with a code that is not that fault's own signal: the #2958
  teardown race (model: SIGTERM, SIGALRM, SIGUSR1; never SIGINT, SIGQUIT, SIGHUP).
* ``fault``: the same exception ended by its own signal (10 or 11).
* ``unknown``: everything else, including truncated or non-JSON reports, missing objects,
  EXC_CRASH, or a faultingThread that is not the triggered thread. Never ``fault`` by default.
* ``route`` comes from the run's own ``[TERM-ROUTE] installed: <signals>`` receipt; a term-race
  whose signal that receipt lists is printed as REFUTING the route.

Fixture reports are synthetic and minimal, with exception/termination values copied from the
#2958/#2974 model reports (EXC_BAD_ACCESS/SIGBUS with codes 15, 14 and 10; EXC_CRASH/SIGQUIT and
EXC_BAD_ACCESS/SIGQUIT with code 3). ``RECEIPT_LIST`` is a hypothetical receipt naming more
signals than today's (SIGTERM only), so the refutation is shown to follow the receipt's list. No
emulator runs and the real DiagnosticReports is never read (``NS_SLOT_CRASH_REPORT_DIRS``). The
fake binary ends by SIGKILL, or by ``exit 139`` standing in for SIGSEGV: a real SIGSEGV would
make ReportCrash write a bash report into the developer's DiagnosticReports.
"""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
BANNER = "PowerPC CPU emulator by crash-class-fixture"
NOW = '$(date "+%Y-%m-%d %H:%M:%S.00 %z")'

RECEIPT_LIST = ("[TERM-ROUTE] installed: SIGTERM SIGINT SIGQUIT are taken on a dedicated "
                "thread (NS_TERM_ROUTE=0 restores the default action)")
RECEIPT_2971 = ("[TERM-ROUTE] installed: SIGTERM is taken on a dedicated thread "
                "(NS_TERM_ROUTE=0 restores the default action)")
LEGACY = "[TERM-ROUTE] legacy: SIGTERM SIGINT SIGQUIT keep the default action (NS_TERM_ROUTE=0)"

SIGBUS_EXC = {"type": "EXC_BAD_ACCESS", "signal": "SIGBUS",
              "subtype": "KERN_PROTECTION_FAILURE at 0x0000000100f80000"}
SEGV_EXC = {"type": "EXC_BAD_ACCESS", "signal": "SIGSEGV",
            "subtype": "KERN_INVALID_ADDRESS at 0x0000000000000008"}
QUIT_EXC = {"type": "EXC_CRASH", "signal": "SIGQUIT"}
QUIT_ON_FAULT_EXC = {"type": "EXC_BAD_ACCESS", "signal": "SIGQUIT"}


def _term(indicator, code):
    return {"flags": 0, "code": code, "namespace": "SIGNAL", "indicator": indicator}


class CrashClassCase(unittest.TestCase):
    def _run(self, *, receipt, exception=None, termination=None, raw_body=None,
             drop_bootlog=False, end="kill -KILL $$", extra=None, expect_exit="137"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            reports = root / "reports"
            reports.mkdir()
            template = root / "t.prefs"
            template.write_text("machine newworld\n", encoding="utf-8")
            if raw_body is None:
                fields = {"pid": "__PID__", "captureTime": "__WHEN__",
                          "procName": "SheepShaver"}
                if exception is not None:
                    fields["exception"] = exception
                if termination is not None:
                    fields["termination"] = termination
                fields.update(extra or {})
                raw_body = json.dumps(fields)
            body_file = root / "body.json"
            body_file.write_text(raw_body + "\n", encoding="utf-8")
            # The prefs path ($2) is inside RUNDIR, next to boot.log; deleting boot.log there
            # leaves the wrapper's open descriptor writing to an unlinked file, which is how
            # the "no readable log" case (route=unknown) is reached.
            drop = 'rm -f "$(dirname "$2")/boot.log"\n' if drop_bootlog else ""
            emulator = root / "fake-emulator"
            emulator.write_text(
                "#!/bin/bash\n"
                f"echo '{BANNER}'\n"
                + (f"echo '{receipt}' >&2\n" if receipt else "")
                + drop
                + f"report='{reports}/SheepShaver-x.ips'\n"
                "echo '{\"app_name\":\"SheepShaver\"}' > \"$report\"\n"
                f"sed -e \"s/\\\"__PID__\\\"/$$/\" -e \"s/__WHEN__/{NOW}/\" '{body_file}'"
                " >> \"$report\"\n"
                f"{end}\n",
                encoding="utf-8")
            emulator.chmod(0o755)
            env = {**os.environ,
                   "NS_SLOTS_ROOT": str(root / "slots"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(root / "slots") + "-hostx",
                   "NS_SLOT_CRASH_REPORT_DIRS": str(reports),
                   "NS_SLOT_CRASH_REPORT_WAIT": "5"}
            result = subprocess.run(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                 "--binary", str(emulator), "--prefs", str(template)],
                text=True, capture_output=True, check=False, env=env, timeout=120)
            line = [ln for ln in result.stdout.splitlines() if ln.startswith("SLOT=")]
            self.assertTrue(line, f"no SLOT= line:\n{result.stdout}\n{result.stderr}")
            fields = dict(part.split("=", 1) for part in line[-1].split())
            rundir = Path(fields["RUNDIR"])
            copies = list(rundir.glob("crash-report-*.ips"))
            self.assertEqual(len(copies), 1, result.stderr)
            launch = (rundir / "launch").read_text()
            self.assertEqual(fields.get("EXIT"), expect_exit, "classification must not change EXIT")
            return result.stderr, launch, fields

    def _assert_class(self, stderr, launch, cls, route, term_signal=None):
        lines = [ln for ln in stderr.splitlines() if "ss-slot-boot: crash_class=" in ln]
        self.assertEqual(len(lines), 1, stderr)
        self.assertIn(f"crash_class={cls} route={route}", lines[0])
        self.assertIn(f"crash_class={cls}\n", launch)
        self.assertIn(f"crash_route={route}\n", launch)
        if term_signal is None:
            self.assertNotIn("term_signal=", lines[0])
            self.assertNotIn("crash_term_signal=", launch)
        else:
            self.assertIn(f"term_signal={term_signal} (", lines[0])
            self.assertIn(f"crash_term_signal={term_signal}\n", launch)

    def test_term_race_on_routed_run_is_flagged_as_refuting(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Terminated: 15", 15))
        self._assert_class(stderr, launch, "term-race", "installed", 15)
        self.assertIn("term_signal=15 (SIGTERM)", stderr)
        self.assertIn("this REFUTES the #2958 route", stderr)
        self.assertIn("crash_route_refuted=1", launch)

    def test_classification_ignores_the_display_string(self):
        """Code 15 with a nonsense indicator is still the race; the text is not read."""
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("anything", 15))
        self._assert_class(stderr, launch, "term-race", "installed", 15)

    def test_sigalrm_race_on_routed_run_is_not_a_refutation(self):
        """Measured in the model (10 reports, "Alarm clock: 14"); today's route covers SIGTERM."""
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Alarm clock: 14", 14))
        self._assert_class(stderr, launch, "term-race", "installed", 14)
        self.assertNotIn("REFUTES", stderr)
        self.assertNotIn("crash_route_refuted", launch)
        self.assertIn("did not cover SIGALRM", stderr)

    def test_interrupt_race_refutes_only_when_the_receipt_routes_sigint(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_LIST, exception=SIGBUS_EXC,
                                      termination=_term("Interrupt: 2", 2))
        self._assert_class(stderr, launch, "term-race", "installed", 2)
        self.assertIn("REFUTES", stderr)
        # Today's binaries route SIGTERM only: the same signature does not refute them.
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Interrupt: 2", 2))
        self._assert_class(stderr, launch, "term-race", "installed", 2)
        self.assertNotIn("REFUTES", stderr)
        self.assertIn("did not cover SIGINT", stderr)

    def test_sigsegv_race_with_exit_139_reaches_the_classifier(self):
        """An invalid-address fault maps to SIGSEGV; the race may read SIGSEGV + 15."""
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SEGV_EXC,
                                      termination=_term("Terminated: 15", 15),
                                      end="exit 139", expect_exit="139")
        self._assert_class(stderr, launch, "term-race", "installed", 15)
        self.assertIn("REFUTES", stderr)

    def test_genuine_bus_error_is_a_fault(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Bus error: 10", 10))
        self._assert_class(stderr, launch, "fault", "installed", 10)
        self.assertNotIn("REFUTES", stderr)
        self.assertNotIn("crash_route_refuted", launch)

    def test_genuine_segfault_is_a_fault(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SEGV_EXC,
                                      termination=_term("Segmentation fault: 11", 11),
                                      end="exit 139", expect_exit="139")
        self._assert_class(stderr, launch, "fault", "installed", 11)

    def test_crashed_thread_must_be_the_triggered_one_when_reported(self):
        threads = [{"triggered": False}, {"triggered": True}]
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Terminated: 15", 15),
                                      extra={"faultingThread": 0, "threads": threads})
        self._assert_class(stderr, launch, "unknown", "installed")
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Terminated: 15", 15),
                                      extra={"faultingThread": 1, "threads": threads})
        self._assert_class(stderr, launch, "term-race", "installed", 15)

    def test_sigquit_reports_are_unknown(self):
        """EXC_CRASH (SIGQUIT), and a QUIT on the faulting thread (EXC_BAD_ACCESS with signal
        SIGQUIT, #2974 model): neither is a SIGBUS/SIGSEGV fault, so the wrapper cannot tell."""
        for exc in (QUIT_EXC, QUIT_ON_FAULT_EXC):
            stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=exc,
                                          termination=_term("Quit: 3", 3))
            self._assert_class(stderr, launch, "unknown", "installed")

    def test_non_signal_namespace_is_unknown(self):
        term = {"namespace": "CODESIGNING", "code": 2, "indicator": "Invalid Page"}
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=term)
        self._assert_class(stderr, launch, "unknown", "installed")

    def test_legacy_receipt_is_route_absent_and_race_is_not_refuting(self):
        stderr, launch, _ = self._run(receipt=LEGACY, exception=SIGBUS_EXC,
                                      termination=_term("Terminated: 15", 15))
        self._assert_class(stderr, launch, "term-race", "absent", 15)
        self.assertNotIn("REFUTES", stderr)

    def test_no_receipt_is_route_absent(self):
        """NS_TERM_DUMP/native-wire drains and pre-#2971 binaries print no install line."""
        stderr, launch, _ = self._run(receipt=None, exception=SIGBUS_EXC,
                                      termination=_term("Bus error: 10", 10))
        self._assert_class(stderr, launch, "fault", "absent", 10)

    def test_unreadable_boot_log_is_route_unknown(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_2971, exception=SIGBUS_EXC,
                                      termination=_term("Terminated: 15", 15),
                                      drop_bootlog=True)
        self._assert_class(stderr, launch, "term-race", "unknown", 15)
        self.assertNotIn("REFUTES", stderr)

    def test_report_without_exception_fields_is_unknown_not_a_fault(self):
        stderr, launch, _ = self._run(receipt=RECEIPT_2971)
        self._assert_class(stderr, launch, "unknown", "installed")
        self.assertNotIn("Traceback", stderr)



class ClassifierDirectCase(unittest.TestCase):
    """Reports the wrapper's retention scan would not copy (it parses the body itself), run
    through the wrapper's own classifier code, extracted from ss-slot-boot.sh verbatim. Covers a
    copy that is truncated or not JSON by the time it is classified: still never `fault`."""

    @classmethod
    def setUpClass(cls):
        text = SLOT_BOOT.read_text(encoding="utf-8")
        start = text.index("read -r -d '' CRASH_CLASS_PY <<'PY'")
        body = text[text.index("\n", start) + 1:]
        cls.code = body[:body.index("\nPY\n")]

    def _classify(self, content):
        with tempfile.TemporaryDirectory() as tmp:
            report, log = Path(tmp) / "r.ips", Path(tmp) / "boot.log"
            report.write_text(content, encoding="utf-8")
            log.write_text(RECEIPT_2971 + "\n", encoding="utf-8")
            out = subprocess.run([sys.executable, "-c", self.code, str(report), str(log)],
                                 text=True, capture_output=True, check=True, timeout=120)
            return out.stdout.strip().split("|")

    def test_truncated_report_is_unknown(self):
        full = json.dumps({"pid": 1, "exception": SIGBUS_EXC,
                           "termination": _term("Terminated: 15", 15)})
        self.assertEqual(self._classify('{"app_name":"SheepShaver"}\n' + full)[0], "term-race")
        self.assertEqual(self._classify('{"app_name":"SheepShaver"}\n' + full[:-30])[0], "unknown")

    def test_non_json_report_is_unknown(self):
        self.assertEqual(self._classify("Process: SheepShaver\nException Type: EXC_BAD_ACCESS\n")[0],
                         "unknown")

    def test_non_object_body_is_unknown(self):
        self.assertEqual(self._classify('{}\n[1, 2]\n')[0], "unknown")


if __name__ == "__main__":
    unittest.main()
