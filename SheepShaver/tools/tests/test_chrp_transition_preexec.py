#!/usr/bin/env python3
"""No-guest lifecycle tests for ss-slot-boot's CHRP pre-exec identity seam.

The temporary source contains the wrapper, its admission helper and the collector. It
exercises ordering and slot ownership but does not claim an integrated boot-signature receipt.
"""

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SOURCE_TOOLS = Path(__file__).parents[1]
# These are hang guards, not launch-latency assertions. The wrapper starts its
# watchdog after forking, so even a no-work child can lose a 2s deadline when
# descheduled (#2346). Keep an independent outer bound for a stuck wrapper.
FAKE_BOOT_TIMEOUT = 30
WRAPPER_TIMEOUT = 60


def hermetic_env(root, **extra):
    """Environment that cannot contend with a real boot on this host (#1675).

    ss-slot-boot.sh waits on TWO shared resources, and isolating only one is the
    defect. NS_SLOTS_ROOT moves the per-slot lock into the fixture, but the
    machine-wide lease root (NS_HOST_EXCLUSIVE_ROOT, default /tmp/ss-host-exclusive)
    was left pointing at the real host, so every wrapper started here queued behind
    another agent's `--exclusive` boot for up to NS_HOST_EXCLUSIVE_WAIT_SECONDS
    (1800s). Under the gate that surfaced as five timeouts scored as a code
    regression. These cases launch a fake emulator, so they arbitrate nothing on
    the real machine and must never join that queue. Point the lease root at a
    path nothing creates: wait_for_host_exclusive returns immediately when the
    lock directory does not exist.
    """
    env = {**os.environ,
           "NS_HOST_EXCLUSIVE_ROOT": str(Path(root) / "host-exclusive"),
           "NS_HOST_EXCLUSIVE_TOKEN": ""}
    env.update(extra)
    return env


class ChrpTransitionPreexecTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.tools = self.source / "SheepShaver" / "tools"
        (self.tools / "core").mkdir(parents=True)
        (self.tools / "diagnostics").mkdir(parents=True)
        for name in ("ss-slot-boot.sh", "ns-boot-lock.sh", "ns_flock.py"):
            shutil.copy2(SOURCE_TOOLS / "core" / name, self.tools / "core" / name)
        shutil.copy2(SOURCE_TOOLS / "diagnostics" / "chrp-transition-custody.py",
                     self.tools / "diagnostics" / "chrp-transition-custody.py")

        self.rom = self.root / "Mac OS ROM"
        self.elf = self.root / "MacOS.elf"
        self.disk = self.root / "disk"
        for path, body in ((self.rom, b"rom\n"), (self.elf, b"elf\n"),
                           (self.disk, b"disk\n")):
            path.write_bytes(body)
        self.prefs = self.root / "prefs.template"
        self.write_prefs()
        self.slots = self.root / "slots"

        for command in (("git", "init", "-q"),
                        ("git", "config", "user.email", "fixture@example.invalid"),
                        ("git", "config", "user.name", "fixture"),
                        ("git", "add", "."),
                        ("git", "commit", "-qm", "fixture")):
            subprocess.run(command, cwd=self.source, check=True, timeout=120)

    def write_prefs(self, duplicate_rom=False):
        rom_lines = f"  rom\t{self.rom}\n"
        if duplicate_rom:
            rom_lines += f"rom {self.rom}\n"
        self.prefs.write_text(
            rom_lines + f"disk {self.disk}\nramsize 268435456\nmachine newworld\n",
            encoding="utf-8",
        )

    def make_fake(self, name, pre_identity, startup_delay=0):
        launched = self.root / f"{name}.launched"
        saw_identity = self.root / f"{name}.saw-identity"
        fake = self.root / f"{name}.fake"
        fake.write_text(
            f"#!{sys.executable}\n"
            "from pathlib import Path\n"
            "import time\n"
            f"Path({str(self.root / f'{name}.delay-started')!r}).touch()\n"
            f"pre = Path({str(pre_identity)!r})\n"
            f"if pre.is_file() and pre.stat().st_size:\n"
            f"    Path({str(saw_identity)!r}).touch()\n"
            f"time.sleep({startup_delay!r})\n"
            f"Path({str(launched)!r}).touch()\n"
            "print('PowerPC CPU emulator by fixture')\n",
            encoding="utf-8",
        )
        fake.chmod(0o755)
        return fake, launched, saw_identity

    def invoke(self, name, *, identity=True, duplicate_rom=False,
               existing_identity=False, missing_parent=False, dry_run=False,
               startup_delay=0, boot_timeout=FAKE_BOOT_TIMEOUT):
        self.write_prefs(duplicate_rom)
        pre = ((self.root / "missing") if missing_parent else self.root) / f"{name}.pre.json"
        if existing_identity:
            pre.write_text("preserved evidence\n", encoding="utf-8")
        fake, launched, saw_identity = self.make_fake(name, pre, startup_delay)
        args = [str(self.tools / "core/ss-slot-boot.sh"), "--prefs", str(self.prefs),
                "--binary", str(fake), "--timeout", str(boot_timeout),
                "--slot", "0", "--label", name]
        if identity:
            args += ["--chrp-transition-pre-identity", str(pre),
                     "--chrp-transition-elf", str(self.elf)]
        if dry_run:
            args.append("--dry-run=" + str(self.root / f"{name}.dry-run"))
        process = subprocess.run(
            args, text=True, capture_output=True,
            env=hermetic_env(self.root, NS_SLOTS_ROOT=str(self.slots)), timeout=WRAPPER_TIMEOUT,
        )
        return process, pre, launched, saw_identity

    def test_enabled_identity_precedes_child_and_uses_actual_generated_prefs(self):
        process, pre, launched, saw_identity = self.invoke("enabled")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertTrue(launched.is_file(), "fake emulator was not launched")
        self.assertTrue(saw_identity.is_file(), "identity was not present before child start")
        record = json.loads(pre.read_text(encoding="utf-8"))
        run_dir = Path(record["run_dir"])
        generated_prefs = run_dir / "prefs"
        self.assertEqual(Path(record["observations"]["prefs"]["path"]), generated_prefs)
        self.assertEqual(
            record["observations"]["prefs"]["sha256"],
            hashlib.sha256(generated_prefs.read_bytes()).hexdigest(),
        )
        self.assertEqual(Path(record["observations"]["source"]["path"]), self.source.resolve())
        self.assertEqual(Path(record["observations"]["rom"]["path"]), self.rom.resolve())

    def test_default_launches_child_without_identity(self):
        process, pre, launched, saw_identity = self.invoke("default", identity=False)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertTrue(launched.is_file(), "default wrapper path did not launch child")
        self.assertFalse(pre.exists())
        self.assertFalse(saw_identity.exists())

    def test_existing_identity_refuses_this_child_without_overwrite(self):
        process, pre, launched, saw_identity = self.invoke("existing", existing_identity=True)
        self.assertEqual(process.returncode, 2)
        self.assertEqual(pre.read_text(encoding="utf-8"), "preserved evidence\n")
        self.assertFalse(launched.exists())
        self.assertFalse(saw_identity.exists())

    def test_producer_failure_prevents_child_and_releases_slot(self):
        failed, _, failed_launched, _ = self.invoke("failed", missing_parent=True)
        self.assertEqual(failed.returncode, 2)
        self.assertFalse(failed_launched.exists())
        recovered, _, recovered_launched, _ = self.invoke("recovered", identity=False)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        self.assertTrue(recovered_launched.is_file(), "released slot was not reusable")

    def test_delayed_child_preserves_preexec_identity(self):
        # A controlled pause before the fake's launch witness models a child
        # descheduled after fork. This checks scheduling slack, not boot speed.
        delayed, pre, launched, saw_identity = self.invoke(
            "delayed", startup_delay=5)
        self.assertEqual(delayed.returncode, 0, delayed.stderr)
        self.assertTrue(launched.is_file())
        self.assertTrue(pre.is_file())
        self.assertTrue(saw_identity.is_file(), "identity must precede delayed child")

    def test_stalled_child_still_times_out_and_releases_slot(self):
        # Use a deliberately short watchdog only to test a real timeout. The
        # single Python process sleeps without leaving a shell's sleep orphan.
        stalled, _, launched, _ = self.invoke(
            "stalled", startup_delay=WRAPPER_TIMEOUT * 2, boot_timeout=1)
        self.assertEqual(stalled.returncode, 124, stalled.stderr)
        self.assertFalse(launched.exists())
        recovered, _, recovered_launched, _ = self.invoke("after-stall", identity=False)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        self.assertTrue(recovered_launched.is_file())

    def test_duplicate_rom_and_unpaired_option_refuse_before_child(self):
        duplicate, _, duplicate_launched, _ = self.invoke("duplicate", duplicate_rom=True)
        self.assertEqual(duplicate.returncode, 2)
        self.assertFalse(duplicate_launched.exists())
        fake, launched, _ = self.make_fake("unpaired", self.root / "unpaired.pre.json")
        unpaired = subprocess.run(
            [str(self.tools / "core/ss-slot-boot.sh"), "--binary", str(fake),
             "--slot", "0", "--chrp-transition-elf", str(self.elf),
             "--dry-run=" + str(self.root / "unpaired.dry-run")],
            text=True, capture_output=True,
            env=hermetic_env(self.root, NS_SLOTS_ROOT=str(self.slots)), timeout=WRAPPER_TIMEOUT,
        )
        self.assertEqual(unpaired.returncode, 2)
        self.assertFalse(launched.exists())

    def test_paired_dry_run_produces_neither_identity_nor_child(self):
        process, pre, launched, saw_identity = self.invoke("dry", dry_run=True)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertIn("DRY_RUN=1", process.stdout)
        self.assertFalse(pre.exists())
        self.assertFalse(launched.exists())
        self.assertFalse(saw_identity.exists())


if __name__ == "__main__":
    unittest.main()
