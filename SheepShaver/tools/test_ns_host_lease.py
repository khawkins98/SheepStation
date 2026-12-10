"""Tests for ns-host-lease front-door classes: shared, exclusive, gui, status (#39)."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TOOLS = Path(__file__).resolve().parent
TOOL = TOOLS / "ns-host-lease"


class HostLeaseTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.env = {
            **os.environ,
            "NS_BOOT_FLOCK_ROOT": str(self.root / "boot-flock"),
            "NS_BOOT_LOCK_ROOT": str(self.root / "legacy-lock"),
            "NS_GATES_LOCK_ROOT": str(self.root / "gates-lock"),
            "NS_GUI_LOCK_ROOT": str(self.root / "gui-lock"),
            "NS_BOOT_LOCK_POLL_S": "0.1",
        }
        self.env.pop("NS_BOOT_ADMITTED", None)

    def run_lease(self, *args: str, env_extra: dict[str, str] | None = None, timeout: int = 30):
        env = {**self.env, **(env_extra or {})}
        return subprocess.run(
            [str(TOOL), *args],
            env=env,
            text=True,
            capture_output=True,
            timeout=timeout,
        )

    def test_shared_and_exclusive_boot_classes(self):
        r = self.run_lease("shared", "--purpose", "shared-smoke", "--", "echo", "hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "hi")

        r2 = self.run_lease("exclusive", "--purpose", "ex-smoke", "--", "echo", "ex")
        self.assertEqual(r2.returncode, 0, r2.stderr)
        self.assertEqual(r2.stdout.strip(), "ex")

    def test_gui_lock_is_independent_of_boot_pool_and_serializes_gui_runs(self):
        ready = self.root / "gui-ready"
        holder = subprocess.Popen(
            [
                str(TOOL),
                "gui",
                "--purpose",
                "tour-1",
                "--",
                sys.executable,
                "-c",
                "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(30)",
                str(ready),
            ],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            deadline = time.monotonic() + 15
            while not ready.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(ready.exists(), "gui holder did not start")

            # A second GUI holder must wait/refuse when wait=0.
            gui2 = self.run_lease("gui", "--wait", "0", "--refuse-rc", "75", "--", "true")
            self.assertEqual(gui2.returncode, 75, gui2.stderr)

            # A headless shared boot is NOT blocked by /tmp/ns-gui-lock!
            boot = self.run_lease("shared", "--wait", "0", "--purpose", "headless", "--", "echo", "free")
            self.assertEqual(boot.returncode, 0, boot.stderr)
            self.assertEqual(boot.stdout.strip(), "free")
        finally:
            holder.kill()
            holder.wait(timeout=30)

    def test_status_prints_all_three_pools(self):
        r = self.run_lease("status")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("boot pool", r.stdout)
        self.assertIn("gate lock", r.stdout)
        self.assertIn("gui focus lock", r.stdout)

    def test_retired_gate_hold_subcommand_is_rejected(self):
        r = self.run_lease("gate-hold")
        self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
