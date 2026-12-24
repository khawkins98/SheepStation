#!/usr/bin/env python3
"""Concurrency contracts for ss-slot-boot.sh slot ownership."""

import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
REAPER = TOOLS / "core/ss-reap.sh"


class SlotLockingCase(unittest.TestCase):
    def test_old_lease_cannot_steal_new_claim_before_owner_publication(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            slot0 = root / "slot0"
            slot0.mkdir(parents=True)
            # Released leases are intentionally retained as provenance. This is
            # the exact stale record that used to let a contender remove a new
            # wrapper's lock before that wrapper replaced the lease.
            (slot0 / "lease").write_text(
                "wrapper_pid=99999999\nemu_pid=99999998\nlabel=old\n",
                encoding="utf-8",
            )
            emulator = Path(tmp) / "fake-emulator"
            emulator.write_text(
                "#!/bin/bash\necho 'PowerPC CPU emulator by slot-lock-test'\n",
                encoding="utf-8",
            )
            emulator.chmod(0o755)
            env = {
                **os.environ,
                "NS_SLOTS_ROOT": str(root), "NS_HOST_EXCLUSIVE_ROOT": str(root) + "-hostx",
                "NS_SLOT_TEST_CLAIM_DELAY": "2",
            }
            first = subprocess.Popen(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                 "--binary", str(emulator)],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
            )
            try:
                deadline = time.monotonic() + 5
                while not (slot0 / "lock").is_dir() and time.monotonic() < deadline:
                    time.sleep(0.01)
                self.assertTrue((slot0 / "lock").is_dir(), "first wrapper never claimed slot0")
                self.assertFalse(
                    (slot0 / "lock" / "wrapper_pid").exists(),
                    "test did not exercise the pre-publication window",
                )

                second = subprocess.run(
                    [str(SLOT_BOOT), "--timeout", "0", "--binary", str(emulator)],
                    text=True, capture_output=True, env={**env, "NS_SLOT_TEST_CLAIM_DELAY": ""},
                    check=True, timeout=120,
                )
                summary = second.stdout.strip().splitlines()[-1]
                self.assertIn("SLOT=1", summary)

                stdout, stderr = first.communicate(timeout=10)
                self.assertEqual(first.returncode, 0, stderr)
                self.assertIn("SLOT=0", stdout.strip().splitlines()[-1])
            finally:
                if first.poll() is None:
                    first.terminate()
                    first.wait(timeout=5)

    def test_reaper_ignores_old_lease_when_current_lock_owner_is_live(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            slot0 = root / "slot0"
            lock = slot0 / "lock"
            lock.mkdir(parents=True)
            (lock / "wrapper_pid").write_text(f"{os.getpid()}\n", encoding="utf-8")
            (slot0 / "lease").write_text(
                "wrapper_pid=99999999\nemu_pid=99999998\nlabel=old\nstart=1\n",
                encoding="utf-8",
            )
            result = subprocess.run(
                [str(REAPER)], text=True, capture_output=True,
                env={**os.environ, "NS_SLOTS_ROOT": str(root), "NS_HOST_EXCLUSIVE_ROOT": str(root) + "-hostx"}, check=True, timeout=120,
            )
            self.assertIn(f"lock owner {os.getpid()} live; leaving alone", result.stdout)
            self.assertTrue(lock.is_dir())


if __name__ == "__main__":
    unittest.main()
