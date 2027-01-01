#!/usr/bin/env python3
"""tools/virtual-mac/throwaway-mac.sh against a stand-in `lume`: no virtual Mac is started.

Covers what the script decides itself: exit codes, order of results, what it may delete and
that two starts cannot overlap. It does not show that a real virtual Mac works.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPTS = Path(__file__).resolve().parent / "virtual-mac"

# Logs every call; `FAIL` names one operation that fails, GUEST_RC is the guest command's result.
LUME = """#!/bin/bash
echo "$*" >> "$STUB/calls"
op=$1; shift
[[ " $FAIL " == *" $op "* ]] && exit 1
case $op in
  ls) if [[ -n $RUNNING ]]; then echo '[{"name":"other","status":"running"}]'; else echo '[]'; fi;;
  get) echo '[{"machineIdentifier":"ID"}]';;
  cp) [[ "$1" != *:* || " $FAIL " != *" fetch "* ]];;
  ssh) case "$*" in
      *GUEST*) [[ -n $TIMES_OUT ]] && { echo 'Error: SSH operation timed out' >&2; exit 1; }; exit "${GUEST_RC:-0}";;
      *stat*) echo lume;;
    esac;;
esac
"""


@unittest.skipUnless(sys.platform == "darwin", "the script needs macOS")
class ThrowawayMac(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="throwaway-mac-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        shutil.copy2(SCRIPTS / "throwaway-mac.sh", self.root)
        (self.root / "lume").write_text(LUME)
        (self.root / "lume").chmod(0o755)
        self.screen(0)

    def screen(self, status):
        (self.root / "guest_screen.py").write_text(f"raise SystemExit({status})\n")

    def run_script(self, *args, **env):
        return subprocess.run(
            ["/bin/bash", str(self.root / "throwaway-mac.sh"), *args], text=True, capture_output=True, timeout=60,
            env={**os.environ, "LUME": str(self.root / "lume"), "STUB": str(self.root), "MIN_FREE_GB": "0",
                 "LOG_DIR": str(self.root / "logs"), "LOCK": str(self.root / "lock"), "FAIL": "", "RUNNING": "", "TIMES_OUT": "", **env})

    def calls(self):
        log = self.root / "calls"
        return log.read_text().splitlines() if log.exists() else []

    def assert_deleted(self):
        self.assertTrue(any(c.startswith("delete throwaway-") for c in self.calls()), self.calls())

    def test_the_exit_code_is_the_guest_commands(self):
        for status in (0, 1, 7):
            with self.subTest(status=status):
                self.assertEqual(self.run_script("--", "GUEST", GUEST_RC=str(status)).returncode, status)
                self.assert_deleted()

    def test_a_failed_picture_loses_neither_the_files_nor_the_exit_code(self):
        self.screen(1)
        for status, expected in ((7, 7), (0, 91)):
            with self.subTest(status=status):
                result = self.run_script("--shot", "s.png", "--fetch", "/tmp/r:.", "--", "GUEST", GUEST_RC=str(status))
                self.assertEqual(result.returncode, expected, result.stderr)
                self.assertIn("no picture", result.stderr)
                self.assertTrue(any(c.startswith("cp throwaway-") for c in self.calls()), self.calls())
                self.assert_deleted()

    def test_a_failed_fetch_or_delete_is_not_success(self):
        fetch = self.run_script("--fetch", "/tmp/r:.", "--", "GUEST", FAIL="fetch")
        self.assertEqual((fetch.returncode, "fetch failed" in fetch.stderr), (91, True), fetch.stderr)
        delete = self.run_script("--", "GUEST", FAIL="delete")
        self.assertEqual((delete.returncode, "could not delete" in delete.stderr), (91, True), delete.stderr)

    def test_an_expired_time_limit_has_its_own_code(self):
        result = self.run_script("--timeout", "5", "--", "GUEST", TIMES_OUT="1")
        self.assertEqual((result.returncode, "did not finish in 5 s" in result.stderr), (124, True), result.stderr)
        self.assert_deleted()

    def test_it_refuses_a_second_mac_and_a_start_in_progress(self):
        self.assertEqual(self.run_script("--", "GUEST", RUNNING="1").returncode, 90)
        # Another script between its check and its start holds this lock.
        holder = subprocess.Popen(
            [sys.executable, "-c", "import fcntl, sys\nf = open(sys.argv[1], 'w')\nfcntl.flock(f, fcntl.LOCK_EX)\n"
             "print('held', flush=True)\nsys.stdin.read()", str(self.root / "lock")],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            self.assertEqual(holder.stdout.readline(), "held\n")
            result = self.run_script("--", "GUEST")
            self.assertEqual((result.returncode, "is starting a virtual Mac" in result.stderr), (90, True), result.stderr)
        finally:
            holder.communicate("", timeout=30)
        self.assertFalse(any(c.startswith("clone") for c in self.calls()), self.calls())

    def test_it_deletes_only_throwaway_copies(self):
        result = self.run_script("--delete", "sheep-clean-macos26")
        self.assertEqual((result.returncode, self.calls()), (90, []), result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
