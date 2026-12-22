#!/usr/bin/env python3
"""#2293: ss-slot-boot --retain-to / SS_RUN_RETAIN_DIR copies the finished run dir.

No-guest: a fake emulator prints the CPU banner and exits, so the wrapper runs its
whole lifecycle (launch, verdict, slot release) in a hermetic slots root.
"""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SOURCE_TOOLS = Path(__file__).parents[1]


def hermetic_env(root, **extra):
    # Same isolation as test_chrp_transition_preexec: never queue behind a real
    # host-exclusive boot (#1675).
    env = {**os.environ,
           "NS_HOST_EXCLUSIVE_ROOT": str(Path(root) / "host-exclusive"),
           "NS_HOST_EXCLUSIVE_TOKEN": ""}
    env.pop("SS_RUN_RETAIN_DIR", None)
    env.update(extra)
    return env


class RetainRunDirTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.tools = self.source / "SheepShaver" / "tools"
        (self.tools / "core").mkdir(parents=True)
        for name in ("ss-slot-boot.sh", "ns-boot-lock.sh", "ns_flock.py"):
            shutil.copy2(SOURCE_TOOLS / "core" / name, self.tools / "core" / name)
        rom = self.root / "Mac OS ROM"
        disk = self.root / "disk"
        rom.write_bytes(b"rom\n")
        disk.write_bytes(b"disk\n")
        self.prefs = self.root / "prefs.template"
        self.prefs.write_text(f"rom {rom}\ndisk {disk}\nramsize 268435456\nmachine newworld\n",
                              encoding="utf-8")
        self.slots = self.root / "slots"
        for command in (("git", "init", "-q"),
                        ("git", "config", "user.email", "fixture@example.invalid"),
                        ("git", "config", "user.name", "fixture"),
                        ("git", "add", "."), ("git", "commit", "-qm", "fixture")):
            subprocess.run(command, cwd=self.source, check=True, timeout=120)
        self.fake = self.root / "fake"
        # The fake also drops a disk-image-shaped file in the run dir to prove images are
        # not retained. The wrapper sets HOME to the run dir; the emulator's cwd is NOT the
        # run dir (an earlier version wrote into cwd and made the exclusion check vacuous).
        self.fake.write_text("#!/bin/sh\n: > \"$HOME/retained-probe.dsk\"\n"
                             "echo 'PowerPC CPU emulator by fixture'\n", encoding="utf-8")
        self.fake.chmod(0o755)

    def run_wrapper(self, *extra_args, **env):
        args = [str(self.tools / "core/ss-slot-boot.sh"), "--prefs", str(self.prefs),
                "--binary", str(self.fake), "--timeout", "5", "--slot", "0",
                "--label", "retain", *extra_args]
        return subprocess.run(args, text=True, capture_output=True, timeout=30,
                              env=hermetic_env(self.root, NS_SLOTS_ROOT=str(self.slots), **env))

    def rundir(self, process):
        line = next(l for l in process.stdout.splitlines() if l.startswith("SLOT="))
        return Path(next(t for t in line.split() if t.startswith("RUNDIR=")).split("=", 1)[1])

    def assert_retained(self, process, keep):
        self.assertEqual(process.returncode, 0, process.stderr)
        run = self.rundir(process)
        copy = keep / run.name
        # Positive control: the probe really is in the run dir, so its absence below
        # in the copy is the exclusion rule, not a missing input.
        self.assertTrue((run / "retained-probe.dsk").is_file(), "probe not in run dir")
        self.assertTrue((copy / "boot.log").is_file(), process.stderr)
        self.assertTrue((copy / "launch").is_file())
        self.assertTrue((copy / "verdict").is_file(), "verdict must be retained (EXIT trap)")
        self.assertFalse((copy / "retained-probe.dsk").exists(), "disk images are not retained")
        self.assertIn("retained", process.stderr)

    def test_flag_retains_run_dir(self):
        keep = self.root / "keep-flag"
        self.assert_retained(self.run_wrapper("--retain-to", str(keep)), keep)

    def test_env_retains_run_dir(self):
        keep = self.root / "keep-env"
        self.assert_retained(self.run_wrapper(SS_RUN_RETAIN_DIR=str(keep)), keep)

    def test_default_retains_nothing(self):
        process = self.run_wrapper()
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertNotIn("retained", process.stderr)

    def test_unwritable_destination_is_soft(self):
        blocker = self.root / "blocker"
        blocker.write_text("not a directory\n", encoding="utf-8")
        process = self.run_wrapper("--retain-to", str(blocker / "sub"))
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertIn("not retained", process.stderr)


if __name__ == "__main__":
    unittest.main()
