#!/usr/bin/env python3
"""Offline unit tests for ss-slot-boot.sh [SHEEPSTATION-TESTBENCH] verdicts."""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
HANG_S = 120
BANNER = "PowerPC CPU emulator by testbench-fixture"


class SlotTestbenchVerdictTest(unittest.TestCase):
    def _run(self, root: Path, *, body: str, args=(), timeout="0"):
        template = root / "t.prefs"
        if not template.exists():
            template.write_text("machine newworld\n", encoding="utf-8")
        emu = root / "fake-emu"
        emu.write_text(
            "#!/bin/bash\n"
            f"echo '{BANNER}'\n"
            f"{body}\n",
            encoding="utf-8",
        )
        emu.chmod(0o755)
        result = subprocess.run(
            [str(SLOT_BOOT), "--slot", "0", "--timeout", timeout,
             "--binary", str(emu), "--prefs", str(template), *args],
            text=True,
            capture_output=True,
            check=False,
            env={
                **os.environ,
                "NS_SLOTS_ROOT": str(root / "slots"),
                "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                "NS_HOST_EXCLUSIVE_TOKEN": "",
                "NS_BOOT_LOCK_ROOT": str(root / "boot-lock"),
            },
            timeout=HANG_S,
        )
        provenance = [ln for ln in result.stdout.splitlines() if ln.startswith("SLOT=")]
        self.assertTrue(provenance, f"missing SLOT= line:\n{result.stdout}\n{result.stderr}")
        fields = dict(part.split("=", 1) for part in provenance[-1].split())
        return result, Path(fields["RUNDIR"])

    def test_matching_rc0_and_auto_nonce_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root,
                body=(
                    'echo "env_tb=${NS_TESTBENCH:-} env_nonce=${NS_TESTBENCH_NONCE:-}"\n'
                    'echo "[TESTBENCH] rc=0 nonce=${NS_TESTBENCH_NONCE}" >&2\n'
                    'exit 200\n'
                ),
                args=["--testbench"],
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: PASS rc=0", result.stdout)
            verdict_text = (rundir / "verdict").read_text(encoding="utf-8")
            self.assertIn("verdict=PASS", verdict_text)
            self.assertIn("line=GUEST-VERDICT: PASS rc=0", verdict_text)
            launch_text = (rundir / "launch").read_text(encoding="utf-8")
            self.assertIn("testbench_nonce=", launch_text)

    def test_matching_nonzero_rc_fails_with_exit_3(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root,
                body='echo "[TESTBENCH] rc=7 nonce=deadbeef1234" >&2\nexit 207\n',
                args=["--testbench-nonce", "deadbeef1234"],
            )
            self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: FAIL rc=7", result.stdout)
            self.assertIn("verdict=FAIL", (rundir / "verdict").read_text(encoding="utf-8"))

    def test_missing_receipt_refuses_as_unmeasured_never_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root,
                body="exit 200\n",
                args=["--testbench-nonce", "run123"],
            )
            self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: UNMEASURED", result.stdout)
            self.assertIn("REFUSE", result.stdout)
            self.assertNotIn("PASS", result.stdout)
            self.assertIn("verdict=UNMEASURED", (rundir / "verdict").read_text(encoding="utf-8"))

    def test_mismatched_nonce_refuses_as_unmeasured(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, _ = self._run(
                root,
                body='echo "[TESTBENCH] rc=0 nonce=stale_other_run" >&2\nexit 200\n',
                args=["--testbench-nonce", "expected_nonce"],
            )
            self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: UNMEASURED", result.stdout)
            self.assertIn("REFUSE", result.stdout)
            self.assertNotIn("PASS", result.stdout)

    def test_mismatched_rc_refuses_as_unmeasured(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, _ = self._run(
                root,
                body='echo "[TESTBENCH] rc=0 nonce=n1" >&2\nexit 201\n',
                args=["--testbench-nonce", "n1"],
            )
            self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: UNMEASURED", result.stdout)
            self.assertIn("REFUSE", result.stdout)
            self.assertNotIn("PASS", result.stdout)

    def test_non_testbench_exit_under_testbench_mode_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, _ = self._run(
                root,
                body="exit 0\n",
                args=["--testbench-nonce", "n1"],
            )
            self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: UNMEASURED", result.stdout)
            self.assertIn("REFUSE", result.stdout)
            self.assertNotIn("PASS", result.stdout)

    def test_exit_200_without_testbench_flag_or_nonce_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, _ = self._run(
                root,
                body='echo "[TESTBENCH] rc=0 nonce=abc" >&2\nexit 200\n',
            )
            self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
            self.assertIn("GUEST-VERDICT: UNMEASURED", result.stdout)
            self.assertIn("REFUSE", result.stdout)
            self.assertNotIn("PASS", result.stdout)


if __name__ == "__main__":
    unittest.main()
