"""Tests for ns-boot-lock.sh (thin wrapper over ns_flock.py, #39)."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TOOLS = Path(__file__).resolve().parents[1]
TOOL = TOOLS / "core/ns-boot-lock.sh"


class BootLockWrapperTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.flock_root = self.root / "boot-flock"
        self.legacy_root = self.root / "legacy-lock"
        self.env = {
            **os.environ,
            "NS_BOOT_FLOCK_ROOT": str(self.flock_root),
            "NS_BOOT_LOCK_ROOT": str(self.legacy_root),
            "NS_BOOT_LOCK_POLL_S": "0.1",
        }
        self.env.pop("NS_BOOT_ADMITTED", None)
        self.env.pop("NS_BOOT_SHARED_MAX", None)

    def run_tool(self, *args: str, env_extra: dict[str, str] | None = None, timeout: int = 30):
        env = {**self.env, **(env_extra or {})}
        return subprocess.run(
            [str(TOOL), *args],
            env=env,
            text=True,
            capture_output=True,
            timeout=timeout,
        )

    def test_shared_default_cap_is_six(self):
        r = self.run_tool("shared", "--purpose", "cap-check", "--", "true")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("of 6 acquired", r.stderr)

    def test_exclusive_blocks_shared_and_sets_admitted_env(self):
        ready = self.root / "ready"
        holder = subprocess.Popen(
            [
                str(TOOL),
                "exclusive",
                "--purpose",
                "ex-hold",
                "--",
                sys.executable,
                "-c",
                "import os, pathlib, sys, time; "
                "pathlib.Path(sys.argv[1]).write_text(os.environ.get('NS_BOOT_ADMITTED', '')); "
                "time.sleep(30)",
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
            self.assertEqual(ready.read_text(), "exclusive")

            blocked = self.run_tool("shared", "--wait", "0", "--refuse-rc", "75", "--", "true")
            self.assertEqual(blocked.returncode, 75, blocked.stderr)
        finally:
            holder.kill()
            holder.wait(timeout=30)

    def test_nested_shared_passes_through_under_ns_boot_admitted(self):
        r = self.run_tool(
            "shared",
            "--wait",
            "0",
            "--",
            "true",
            env_extra={"NS_BOOT_ADMITTED": "shared"},
        )
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_status_reports_free_and_busy(self):
        free = self.run_tool("status")
        self.assertEqual(free.returncode, 0, free.stderr)
        self.assertIn("IDLE", free.stdout)

        ready = self.root / "stat-ready"
        holder = subprocess.Popen(
            [
                str(TOOL),
                "shared",
                "--purpose",
                "status-check",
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
            busy = self.run_tool("status")
            self.assertEqual(busy.returncode, 0, busy.stderr)
            self.assertIn("SHARED (shared cap 6)", busy.stdout)
            self.assertIn("purpose=status-check", busy.stdout)
        finally:
            holder.kill()
            holder.wait(timeout=30)

    def test_legacy_boot_lock_is_respected_read_only(self):
        self.legacy_root.mkdir()
        foreign = subprocess.Popen(["sleep", "30"])
        try:
            (self.legacy_root / "owner").write_text(
                f"pid={foreign.pid}\nmode=exclusive\npurpose=pre-pr\n"
            )
            blocked = self.run_tool("shared", "--wait", "0", "--refuse-rc", "75", "--", "true")
            self.assertEqual(blocked.returncode, 75, blocked.stderr)
            self.assertTrue((self.legacy_root / "owner").exists())
        finally:
            foreign.kill()
            foreign.wait(timeout=30)

    def test_slots_helper_validates_private_root_and_refuses_symlink(self):
        target = self.root / "private-slots"
        ok = self.run_tool("__slots", str(target))
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertTrue(target.is_dir())

        link = self.root / "sym-slots"
        link.symlink_to(target)
        bad = self.run_tool("__slots", str(link))
        self.assertNotEqual(bad.returncode, 0)


if __name__ == "__main__":
    unittest.main()
