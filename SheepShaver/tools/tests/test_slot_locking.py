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


    # --- stale-lock reclaim must not remove a lock that changed hands -------------

    def _stale_slot0(self, tmp):
        root = Path(tmp) / "slots"
        slot0 = root / "slot0"
        lock = slot0 / "lock"
        lock.mkdir(parents=True)
        (lock / "wrapper_pid").write_text("99999999\n", encoding="utf-8")
        (slot0 / "lease").write_text(
            "wrapper_pid=99999999\nemu_pid=99999998\nlabel=old\nstart=1\n",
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
            "NS_SLOT_TEST_CLAIM_DELAY": "", "NS_SLOT_TEST_RECLAIM_DELAY": "",
            "NS_REAP_TEST_RELEASE_DELAY": "",
        }
        return root, slot0, lock, emulator, env

    def _boot_until_reclaim_window(self, emulator, env):
        """Start a wrapper held inside its reclaim window; return (proc, stderr so far)."""
        proc = subprocess.Popen(
            [str(SLOT_BOOT), "--timeout", "0", "--binary", str(emulator)],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env={**env, "NS_SLOT_TEST_RECLAIM_DELAY": "3"},
        )
        seen = []
        while True:
            line = proc.stderr.readline()
            if not line:
                break
            seen.append(line)
            if "slot0 lock is stale" in line:
                return proc, "".join(seen)
        proc.wait(timeout=10)
        self.fail("wrapper never reached the stale-reclaim window:\n" + "".join(seen))

    def test_reclaim_without_contention_still_takes_the_stale_slot(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, slot0, lock, emulator, env = self._stale_slot0(tmp)
            result = subprocess.run(
                [str(SLOT_BOOT), "--timeout", "0", "--binary", str(emulator)],
                text=True, capture_output=True, env=env, check=True, timeout=120,
            )
            self.assertIn("SLOT=0", result.stdout.strip().splitlines()[-1])
            self.assertEqual(list(slot0.glob("lock-reclaim.*")), [])
            self.assertFalse(lock.exists(), "wrapper did not release its reclaimed lock")

    def test_reclaim_spares_a_lock_another_wrapper_reclaimed_first(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, slot0, lock, emulator, env = self._stale_slot0(tmp)
            proc, seen = self._boot_until_reclaim_window(emulator, env)
            try:
                # A successor reclaimed the slot while this wrapper still holds the
                # dead owner it read earlier: a new lock generation, live owner.
                (lock / "wrapper_pid").unlink()
                lock.rmdir()
                lock.mkdir()
                (lock / "wrapper_pid").write_text(f"{os.getpid()}\n", encoding="utf-8")
                stdout, stderr = proc.communicate(timeout=120)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)
            self.assertEqual(proc.returncode, 0, seen + stderr)
            self.assertIn("SLOT=1", stdout.strip().splitlines()[-1])
            self.assertIn(f"lock owner changed from 99999999 to {os.getpid()}", stderr)
            self.assertEqual(
                (lock / "wrapper_pid").read_text(encoding="utf-8").strip(),
                str(os.getpid()), "the successor's owner record was not left in place")
            self.assertEqual(list(slot0.glob("lock-reclaim.*")), [])

    def _reclaim_with_restore_race(self, tmp, interfere):
        """Hold a wrapper between taking a successor's record and restoring it."""
        _root, slot0, lock, emulator, env = self._stale_slot0(tmp)
        proc, seen = self._boot_until_reclaim_window(
            emulator, {**env, "NS_SLOT_TEST_RESTORE_DELAY": "3"})
        try:
            (lock / "wrapper_pid").write_text(f"{os.getpid()}\n", encoding="utf-8")
            deadline = time.monotonic() + 60
            while not list(slot0.glob("lock-reclaim.*")) and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(list(slot0.glob("lock-reclaim.*")), "wrapper never took the record")
            interfere(lock)
            stdout, stderr = proc.communicate(timeout=120)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)
        self.assertEqual(proc.returncode, 0, seen + stderr)
        self.assertIn("SLOT=1", stdout.strip().splitlines()[-1])
        self.assertIn("moved on again", stderr)
        self.assertEqual(list(slot0.glob("lock-reclaim.*")), [])
        return lock

    def test_restore_never_overwrites_a_third_wrappers_record(self):
        # The successor released and a third wrapper published while this wrapper held
        # the successor's record: a replacing rename would plant a dead pid over it.
        third = f"{os.getppid()}\n"
        with tempfile.TemporaryDirectory() as tmp:
            lock = self._reclaim_with_restore_race(
                tmp, lambda lock: (lock / "wrapper_pid").write_text(third, encoding="utf-8"))
            self.assertEqual((lock / "wrapper_pid").read_text(encoding="utf-8"), third)

    def test_restore_into_a_vanished_lock_is_not_fatal(self):
        with tempfile.TemporaryDirectory() as tmp:
            lock = self._reclaim_with_restore_race(tmp, lambda lock: lock.rmdir())
            self.assertFalse(lock.exists())

    def test_reclaim_backs_off_when_the_stale_owner_record_is_already_taken(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, _slot0, lock, emulator, env = self._stale_slot0(tmp)
            proc, seen = self._boot_until_reclaim_window(emulator, env)
            try:
                # Another contender won the rename and is between taking the record
                # and re-creating the lock.
                (lock / "wrapper_pid").unlink()
                stdout, stderr = proc.communicate(timeout=120)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)
            self.assertEqual(proc.returncode, 0, seen + stderr)
            self.assertIn("SLOT=1", stdout.strip().splitlines()[-1])
            self.assertIn("stale owner record already taken", stderr)
            self.assertTrue(lock.is_dir(), "a loser removed the lock it did not own")

    # --- reaper: re-verify the lock before releasing and deleting -----------------

    def _reap(self, env, *args, delay=""):
        return subprocess.Popen(
            [str(REAPER), *args], text=True, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, env={**env, "NS_REAP_TEST_RELEASE_DELAY": delay},
        )

    def test_reaper_releases_an_unchanged_stale_lock_and_drops_disk_copies(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, slot0, lock, _emulator, env = self._stale_slot0(tmp)
            disk = slot0 / "runs" / "r1" / "boot.dsk"
            disk.parent.mkdir(parents=True)
            disk.write_bytes(b"x")
            proc = self._reap(env)
            stdout, stderr = proc.communicate(timeout=120)
            self.assertEqual(proc.returncode, 0, stderr)
            self.assertIn("slot0:   released", stdout)
            self.assertFalse(lock.exists())
            self.assertFalse(disk.exists())

    def test_reaper_spares_a_lock_and_disks_that_changed_hands_before_release(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, slot0, lock, _emulator, env = self._stale_slot0(tmp)
            old_disk = slot0 / "runs" / "r1" / "boot.dsk"
            old_disk.parent.mkdir(parents=True)
            old_disk.write_bytes(b"x")
            proc = self._reap(env, delay="3")
            try:
                deadline = time.monotonic() + 30
                line = ""
                while "STALE" not in line and time.monotonic() < deadline:
                    line = proc.stdout.readline()
                    if not line:
                        break
                self.assertIn("slot0: STALE", line)
                # A new wrapper reclaims the slot and starts a run while the reaper
                # is still between its ownership check and its release.
                (lock / "wrapper_pid").unlink()
                lock.rmdir()
                lock.mkdir()
                (lock / "wrapper_pid").write_text(f"{os.getpid()}\n", encoding="utf-8")
                new_disk = slot0 / "runs" / "r2" / "ata-clone-boot"
                new_disk.parent.mkdir(parents=True)
                new_disk.write_bytes(b"y")
                stdout, stderr = proc.communicate(timeout=120)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)
            self.assertEqual(proc.returncode, 0, stderr)
            self.assertIn("lock changed hands since it was read (owner was 99999999)", stdout)
            self.assertNotIn("slot0:   released", stdout)
            self.assertEqual(
                (lock / "wrapper_pid").read_text(encoding="utf-8").strip(), str(os.getpid()))
            self.assertTrue(new_disk.exists(), "the new run's disk copy was deleted")
            self.assertTrue(old_disk.exists())
            self.assertNotIn("reaped_by", (slot0 / "lease").read_text(encoding="utf-8"))

    def test_reaper_rejects_a_non_numeric_max_age(self):
        with tempfile.TemporaryDirectory() as tmp:
            _root, _slot0, lock, _emulator, env = self._stale_slot0(tmp)
            for bad in ("abc", "-1", "1.5", ""):
                result = subprocess.run(
                    [str(REAPER), "--max-age", bad], text=True, capture_output=True,
                    env=env, timeout=120,
                )
                self.assertEqual(result.returncode, 2, bad)
                self.assertIn("--max-age needs a whole number of seconds", result.stderr)
            self.assertTrue(lock.is_dir(), "a refused invocation must not reap")
            result = subprocess.run(
                [str(REAPER), "--max-age", "60", "--dry-run"], text=True,
                capture_output=True, env=env, timeout=120,
            )
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_reaper_help_says_max_age_is_dead_for_current_locks(self):
        result = subprocess.run(
            [str(REAPER), "--help"], text=True, capture_output=True, check=True, timeout=120,
        )
        self.assertIn("EFFECTIVELY DEAD for locks the current ss-slot-boot.sh writes",
                      result.stdout)


if __name__ == "__main__":
    unittest.main()
