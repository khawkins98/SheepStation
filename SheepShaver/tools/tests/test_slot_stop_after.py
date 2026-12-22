#!/usr/bin/env python3
"""Offline controls for ss-slot-boot.sh --stop-after-ready (opt-in).

No emulator or guest is launched. A fake child prints the CPU banner and the real
`[READY] desktop settled ...` line shape, then plays one guest: one that honours the
SIGUSR1 Shut Down request (prints the emulator's power-off receipt, exits 0), one that
ignores it (the wrapper falls back to the watchdog's TERM path), one that exits without
the receipt, one that leaves a modal dialog in front, and ones that exit early. What this
does NOT establish: that a real guest's Shut Down dialog is confirmed; that is the
emulator's SIGUSR1 path, measured by boots (README-slots.md).
"""

import os
import signal
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
BANNER = "PowerPC CPU emulator by stop-after-fixture"
READY = "print(\"[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=120 (2.0s)\", flush=True)\n"
WATCHDOG_S = 300   # never reached by a healthy case; each ends on the child's own exit
HANG_S = 240

ON_TERM_DRAIN = (
    "def on_term(_s, _f):\n"
    "    print('[DUMP-DONE] atexit dumps complete', flush=True)\n"
    "    raise SystemExit(0)\n"
    "signal.signal(signal.SIGTERM, on_term)\n")
CHILD = {
    "clean": (
        "def on_usr1(_s, _f):\n"
        "    print('[BOOT] host shutdown requested (SIGUSR1)', flush=True)\n"
        "    print('[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.', flush=True)\n"
        "    raise SystemExit(0)\n"
        "signal.signal(signal.SIGUSR1, on_usr1)\n" + READY),
    "ignore": "signal.signal(signal.SIGUSR1, signal.SIG_IGN)\n" + ON_TERM_DRAIN + READY,
    "unacknowledged": (
        "def on_usr1(_s, _f):\n"
        "    raise SystemExit(0)\n"   # exits without the guest's power-off receipt
        "signal.signal(signal.SIGUSR1, on_usr1)\n" + READY),
    # A modal dialog came up during the settle: the request must NOT be sent. SIGUSR1's
    # default disposition would kill this child, so EXIT=0 also proves no request.
    "modal": READY + (
        "print(\"[APP] frontApp='Finder' modal=1 win=0x1 title='' ticks=130\", flush=True)\n"
        "time.sleep(4)\nraise SystemExit(0)\n"),
    "early-exit": "raise SystemExit(0)\n",
    "exit-during-settle": READY + "time.sleep(1)\nraise SystemExit(0)\n",
}


class StopAfterCase(unittest.TestCase):
    def run_wrapper(self, mode: str, *flags: str, timeout: int = WATCHDOG_S,
                    interrupt_after: float | None = None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            prefs = root / "fixture.prefs"
            prefs.write_text("machine newworld\n", encoding="utf-8")
            child_pid = root / "child.pid"
            emulator = root / "fake-emulator"
            emulator.write_text(
                "#!/usr/bin/env python3\nimport os, signal, time\n"
                f"open({str(child_pid)!r}, 'w').write(str(os.getpid()))\n"
                f"print({BANNER!r}, flush=True)\n"
                + CHILD[mode]  # handlers are armed BEFORE the marker prints
                + "while True:\n    time.sleep(1)\n", encoding="utf-8")
            emulator.chmod(0o755)
            env = {**os.environ, "NS_SLOTS_ROOT": str(root / "slots"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                   "NS_SLOT_DUMP_GRACE": "2", "NS_SLOT_CRASH_REPORT_WAIT": "0"}
            started = time.monotonic()
            proc = subprocess.Popen(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", str(timeout), "--grace", "2",
                 "--binary", str(emulator), "--prefs", str(prefs), *flags],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                start_new_session=True, env=env)
            leftovers = []
            try:
                if interrupt_after is not None:
                    time.sleep(interrupt_after)
                    proc.send_signal(signal.SIGTERM)   # the wrapper's own on_signal path
                out, err = proc.communicate(timeout=HANG_S)
                time.sleep(1)
                # Any shutdown_wait.py still running for THIS run's log is an orphan.
                ps = subprocess.run(["ps", "-axo", "pid=,command="], text=True,
                                    capture_output=True, timeout=60).stdout
                leftovers = [l for l in ps.splitlines()
                             if "shutdown_wait.py" in l and str(root) in l]
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait(timeout=30)
                raise
            finally:
                if child_pid.exists():  # never leak the fixture child
                    try:
                        os.kill(int(child_pid.read_text()), signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                for line in leftovers:  # nor an orphaned waiter (exact PID)
                    try:
                        os.kill(int(line.split()[0]), signal.SIGKILL)
                    except (ProcessLookupError, ValueError):
                        pass
            elapsed = time.monotonic() - started
            rundir = [t.split("=", 1)[1] for t in out.split() if t.startswith("RUNDIR=")]
            launch = wait_json = ""
            if rundir:
                rd = Path(rundir[0])
                launch = (rd / "launch").read_text() if (rd / "launch").exists() else ""
                wait_json = (rd / "shutdown-wait.json").read_text() \
                    if (rd / "shutdown-wait.json").exists() else ""
            return proc.returncode, out, err, elapsed, launch, wait_json, leftovers

    def test_off_by_default_prints_nothing_new(self):
        rc, out, err, _, launch, _, _ = self.run_wrapper("early-exit")
        self.assertEqual(rc, 0, out + err)
        self.assertNotIn("SHUTDOWN=", out)
        self.assertNotIn("shutdown=", launch)

    def test_clean_guest_shutdown_ends_the_run_at_ready(self):
        rc, out, err, elapsed, launch, wait_json, _ = self.run_wrapper(
            "clean", "--stop-after-ready", "--stop-settle", "0", "--stop-shutdown-wait", "30")
        self.assertEqual(rc, 0, out + err)
        self.assertIn("EXIT=0 TIMED_OUT=0", out)
        self.assertIn("SHUTDOWN=clean STOP_AFTER=[READY]", out)
        self.assertIn("shutdown=clean", launch)
        self.assertIn('"outcome": "exited"', wait_json)
        self.assertIn('"requestSeenInLog": true', wait_json)
        self.assertLess(elapsed, WATCHDOG_S / 2)

    def test_ignored_request_falls_back_to_the_watchdog_path(self):
        rc, out, err, elapsed, launch, wait_json, _ = self.run_wrapper(
            "ignore", "--stop-after-ready", "--stop-settle", "0", "--stop-shutdown-wait", "2")
        # Exactly what a watchdog end reports: the drain's exit 0, TIMED_OUT=1.
        self.assertEqual(rc, 0, out + err)
        self.assertIn("EXIT=0 TIMED_OUT=1", out)
        self.assertIn("SHUTDOWN=timeout", out)
        self.assertIn("shutdown=timeout", launch)
        self.assertIn('"outcome": "timeout"', wait_json)
        self.assertLess(elapsed, WATCHDOG_S / 2)

    def test_watchdog_during_the_stop_wait_is_timeout(self):
        # --timeout fires inside a long stop wait: the run ended by the watchdog, so the
        # value is `timeout`, never `unacknowledged`.
        rc, out, err, _, launch, _, _ = self.run_wrapper(
            "ignore", "--stop-after-ready", "--stop-settle", "0", "--stop-shutdown-wait", "120",
            timeout=6)
        self.assertIn("TIMED_OUT=1", out, out + err)
        self.assertIn("SHUTDOWN=timeout", out)

    def test_exit_without_power_off_receipt_is_unacknowledged(self):
        rc, out, err, _, launch, _, _ = self.run_wrapper(
            "unacknowledged", "--stop-after-ready", "--stop-settle", "0")
        self.assertIn("EXIT=0 TIMED_OUT=0", out, out + err)
        self.assertIn("SHUTDOWN=unacknowledged", out)
        self.assertIn("shutdown=unacknowledged", launch)

    def test_modal_in_front_refuses_the_request(self):
        rc, out, err, _, launch, wait_json, _ = self.run_wrapper(
            "modal", "--stop-after-ready", "--stop-settle", "1")
        self.assertIn("EXIT=0 TIMED_OUT=0", out, out + err)   # SIGUSR1 would have killed it
        self.assertIn("SHUTDOWN=n/a STOP_AFTER=[READY] STOP_REASON=front-not-finder-or-modal", out)
        self.assertIn("shutdown_reason=front-not-finder-or-modal", launch)
        self.assertEqual(wait_json, "")

    def test_marker_never_seen_is_not_applicable(self):
        rc, out, err, _, launch, wait_json, _ = self.run_wrapper(
            "early-exit", "--stop-after-ready", "--stop-settle", "0")
        self.assertEqual(rc, 0, out + err)
        self.assertIn("SHUTDOWN=n/a STOP_AFTER=[READY] STOP_REASON=marker-not-seen", out)
        self.assertIn("shutdown=n/a", launch)
        self.assertEqual(wait_json, "")

    def test_exit_during_settle_is_not_applicable(self):
        rc, out, err, _, _, wait_json, _ = self.run_wrapper(
            "exit-during-settle", "--stop-after-ready", "--stop-settle", "5")
        self.assertIn("SHUTDOWN=n/a STOP_AFTER=[READY] STOP_REASON=exited-during-settle", out, out + err)
        self.assertEqual(wait_json, "")

    def test_interrupt_during_stop_wait_leaves_no_orphan_waiter(self):
        # #1894 pattern: TERM to the stop watcher must also stop its python child.
        _, out, err, _, _, _, leftovers = self.run_wrapper(
            "ignore", "--stop-after-ready", "--stop-settle", "0", "--stop-shutdown-wait", "120",
            interrupt_after=6)
        self.assertEqual(leftovers, [], out + err)

    def test_arbitrary_marker_and_bad_values_refuse(self):
        r = subprocess.run([str(SLOT_BOOT), "--stop-after", "[SYSV]", "--print-resolved"],
                           text=True, capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 2)
        self.assertIn("--stop-after-ready", r.stderr)
        r = subprocess.run([str(SLOT_BOOT), "--stop-after-ready", "--stop-shutdown-wait", "0",
                            "--print-resolved"], text=True, capture_output=True, timeout=120)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("--stop-shutdown-wait", r.stderr)


if __name__ == "__main__":
    unittest.main()
