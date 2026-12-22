#!/usr/bin/env python3
"""Source contract for qemu-rig's opt-in graceful plugin finalization."""
import pathlib
import unittest


SOURCE = (pathlib.Path(__file__).resolve().parents[1] / "qemu_oracle" / "qemu-rig.sh").read_text()


class QemuRigFinalizationTest(unittest.TestCase):
    def setUp(self):
        start = SOURCE.index('if [[ "$QUIT_AT_END" == "1" ]]')
        end = SOURCE.index("# Derived-run post-check", start)
        self.arm = SOURCE[start:end]

    def test_default_remains_leave_running(self):
        self.assertIn("QUIT_AT_END=0", SOURCE)
        self.assertIn('--quit)     QUIT_AT_END=1', SOURCE)
        self.assertIn("Done. QEMU PID $QPID still running.", SOURCE)

    def test_monitor_quit_precedes_graceful_signal_and_last_resort_kill(self):
        order = [
            self.arm.index('"quit"'),
            self.arm.index('kill -TERM "$QPID"'),
            self.arm.index('kill -KILL "$QPID"'),
            self.arm.index('wait "$QPID"'),
        ]
        self.assertEqual(order, sorted(order))
        self.assertIn("wait_qemu_bounded", self.arm)

    def test_only_exact_launched_pid_is_signalled(self):
        self.assertNotIn("pkill", self.arm)
        self.assertNotIn("killall", self.arm)
        self.assertNotIn("kill 0", self.arm)
        self.assertIn('kill -TERM "$QPID"', self.arm)
        self.assertIn('kill -KILL "$QPID"', self.arm)

    def test_zombie_child_is_reaped_without_ten_second_false_liveness(self):
        self.assertIn('ps -p "$QPID" -o stat=', self.arm)
        self.assertIn('"${_state:0:1}" == "Z"', self.arm)
        self.assertIn('process_reaped=$_final_reaped', self.arm)
        self.assertIn('_final_wait_status="UNAVAILABLE"', self.arm)
        self.assertIn('qemu-finalization-wait.stderr', self.arm)
        self.assertIn('wait_diagnostic=$_final_wait_diagnostic', self.arm)
        self.assertIn('wait_status=$_final_wait_status', self.arm)
        self.assertIn('signal-vs-exit-ambiguous', self.arm)
        self.assertIn("qemu-finalization.txt", self.arm)

    def test_final_wait_cannot_block_on_a_still_live_process(self):
        wait = self.arm.index('wait "$QPID"')
        guard = self.arm.rfind("if qemu_process_live", 0, wait)
        otherwise = self.arm.rfind("else", guard, wait)
        self.assertLess(guard, otherwise)
        self.assertLess(otherwise, wait)
        self.assertIn('method="failed-still-live"', self.arm)


if __name__ == "__main__":
    unittest.main()
