#!/usr/bin/env python3
"""#2642 stale-profile guard: ss-slot-boot.sh refuses a 9.2.1 recipe on 9.2.2 media.

Asset-free (runs in `make test-tools-ci`). Two layers:

  * MediaReleaseHelper -- ss-media-release.py's classification with rom_media mocked:
    a v02.28 ROM file or a v02.28 System Folder ROM is 9.2.2; anything else, including
    an unreadable input, prints nothing (the guard fails open by design).
  * WrapperGuard -- the real ss-slot-boot.sh, end to end in --dry-run. No Apple bytes
    exist here, so the tools tree is copied and its assets.toml re-registers
    `rom-newworld-922` as a scratch ROM; the copied helper then identifies that scratch
    file exactly as it would the real v02.28 ROM. Only the identity table differs.
"""
from __future__ import annotations

import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location("ss_media_release", TOOLS / "diagnostics/ss-media-release.py")
media_release = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(media_release)


def run_helper(*argv: str) -> str:
    out = io.StringIO()
    with redirect_stdout(out):
        rc = media_release.main(list(argv))
    assert rc == 0
    return out.getvalue()


class MediaReleaseHelper(unittest.TestCase):
    def test_v0228_rom_file_is_922(self):
        with mock.patch.object(media_release.rom_media, "identify_file",
                               return_value=(b"", {"family": "v02.28", "asset": "rom-newworld-922",
                                                   "md5": "x"})):
            self.assertIn("922\trom\t/r.rom\t", run_helper("--rom", "/r.rom"))

    def test_v0227_rom_file_is_not(self):
        with mock.patch.object(media_release.rom_media, "identify_file",
                               return_value=(b"", {"family": "v02.27", "asset": "rom-newworld"})):
            self.assertEqual(run_helper("--rom", "/r.rom"), "")

    def test_disk_with_v0228_system_folder_rom_is_922(self):
        with mock.patch.object(media_release.rom_media, "identify",
                               return_value=(b"", {"family": "v02.28", "asset": "rom-newworld-922",
                                                   "catalog_path": "System Folder:Mac OS ROM"})):
            self.assertIn("922\tmedia\t/d.dsk\tsystem-folder-rom", run_helper("--media", "/d.dsk"))

    def test_unreadable_media_fails_open(self):
        with mock.patch.object(media_release.rom_media, "identify",
                               side_effect=media_release.rom_media.RomMediaError("no blessed folder")):
            self.assertEqual(run_helper("--media", "/d.dsk"), "")

    def test_missing_files_fail_open(self):
        self.assertEqual(run_helper("--rom", "/nonexistent.rom", "--media", "/nonexistent.dsk"), "")


class WrapperGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="i2642-"))
        tools = cls.tmp / "SheepShaver" / "tools"
        shutil.copytree(TOOLS, tools, ignore=shutil.ignore_patterns("__pycache__", "testdata"))
        cls.slot_boot = tools / "core/ss-slot-boot.sh"
        # Scratch bytes standing in for the v02.28 ROM; registered under its asset name.
        cls.rom922 = cls.tmp / "scratch-v0228.rom"
        cls.rom922.write_bytes(b"NS-2642-scratch-rom" * 64)
        data = cls.rom922.read_bytes()
        manifest = tools / "assets.toml"
        text = manifest.read_text()
        head, sep, tail = text.partition("[assets.rom-newworld-922]")
        body, nxt, rest = tail.partition("\n[")
        body = re.sub(r"(?m)^size = .*$", f"size = {len(data)}", body)
        body = re.sub(r"(?m)^md5 = .*$", f'md5 = "{hashlib.md5(data).hexdigest()}"', body)
        manifest.write_text(head + sep + body + nxt + rest)
        cls.other_rom = cls.tmp / "other.rom"
        cls.other_rom.write_bytes(b"not-a-registered-rom" * 64)
        cls.disk = cls.tmp / "disk.dsk"
        cls.disk.write_bytes(b"\0" * 4096)
        cls.stub = cls.tmp / "stub-emulator"
        cls.stub.write_text("#!/bin/sh\nexit 0\n")
        cls.stub.chmod(0o755)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def prefs(self, rom: Path) -> Path:
        path = Path(tempfile.mkstemp(suffix=".prefs", dir=self.tmp)[1])
        path.write_text(f"rom {rom}\nmachine newworld\nnogui true\n")
        return path

    def boot(self, profile: str, rom: Path, *extra: str, env: dict | None = None):
        rundir = Path(tempfile.mkdtemp(dir=self.tmp))
        proc = subprocess.run(
            [str(self.slot_boot), f"--dry-run={rundir}", "--binary", str(self.stub),
             "--profile", profile, "--prefs", str(self.prefs(rom)),
             "--env", f"NS_M18_ATA_IMAGE={self.disk}", *extra],
            capture_output=True, text=True,
            env={**os.environ, "NS_SLOTS_ROOT": str(self.tmp / "slots"),
                 "NS_HOST_EXCLUSIVE_ROOT": str(self.tmp / "hostx"),
                 "NS_ALLOW_STALE_PROFILE": "0", **(env or {})}, timeout=120)
        return proc, rundir

    def assert_refused(self, proc, rundir):
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("(#2642)", proc.stderr)
        self.assertIn("sheep boot --system", proc.stderr)
        self.assertIn(str(self.rom922), proc.stderr)
        self.assertFalse((rundir / "launch").exists(), "a refusal must leave no launch record")

    def test_stale_profile_on_922_media_is_refused(self):
        self.assert_refused(*self.boot("heavy-ata-aim-addbus", self.rom922))

    def test_children_declaring_921_are_refused_too(self):
        self.assert_refused(*self.boot("heavy-finder", self.rom922))

    def test_a_cli_expect_does_not_move_the_trigger(self):
        # The copied rigs pass --expect '[SYSV] osVersion=0x0922'; the profile still is 9.2.1.
        self.assert_refused(*self.boot("heavy-ata-aim-addbus", self.rom922,
                                       "--expect", "[SYSV] osVersion=0x0922"))

    def test_escape_hatch_allows_deliberate_research(self):
        proc, rundir = self.boot("heavy-ata-aim-addbus", self.rom922,
                                 env={"NS_ALLOW_STALE_PROFILE": "1"})
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue((rundir / "launch").exists())

    def test_stale_profile_on_other_media_is_untouched(self):
        proc, _ = self.boot("heavy-ata-aim-addbus", self.other_rom)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_profile_declaring_922_is_untouched(self):
        # newworld-audio inherits heavy-ata-aim-addbus but declares a 9.2.2 System.
        proc, _ = self.boot("newworld-audio", self.rom922)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_installer_profile_is_untouched(self):
        proc, _ = self.boot("newworld-native-atapi-922-v0228", self.rom922)
        self.assertEqual(proc.returncode, 0, proc.stderr)


if __name__ == "__main__":
    unittest.main()
