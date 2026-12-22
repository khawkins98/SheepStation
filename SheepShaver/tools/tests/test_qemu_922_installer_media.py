#!/usr/bin/env python3
"""Offline admission checks for the pinned 9.2.2 QEMU media path."""
import hashlib
import importlib.util
import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
SCRIPT = TOOLS / "qemu_oracle/qemu-922-installer-media.py"
SPEC = importlib.util.spec_from_file_location("qemu_922_installer_media", SCRIPT)
assert SPEC and SPEC.loader
MEDIA = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MEDIA)


class Qemu922MediaCase(unittest.TestCase):
    def fixtures(self, root: Path):
        iso = root / "source.iso"
        rom = root / "rom.bin"
        target = root / "target.dsk"
        iso.write_bytes(b"source HFS image fixture")
        rom.write_bytes(b"CHRP ROM fixture")
        target.write_bytes(b"target")
        pins = (mock.patch.object(MEDIA, "ISO_SHA256", hashlib.sha256(iso.read_bytes()).hexdigest()),
                mock.patch.object(MEDIA, "ROM_SHA256", hashlib.sha256(rom.read_bytes()).hexdigest()),
                mock.patch.object(MEDIA, "TARGET_BYTES", target.stat().st_size))
        return iso, rom, target, pins

    def test_plan_binds_both_media_and_target_without_writing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            iso, rom, target, pins = self.fixtures(root)
            with pins[0], pins[1], pins[2]:
                plan = MEDIA.prepare(iso, rom, target, root / "private.iso", build=False)
            self.assertEqual(plan["phase"], "plan")
            self.assertEqual(plan["rigInput"], "none")
            self.assertEqual(plan["sourceIso"]["path"], str(iso.resolve()))
            self.assertEqual(plan["sourceRom"]["path"], str(rom.resolve()))
            self.assertEqual(plan["targetSource"]["size"], target.stat().st_size)
            self.assertFalse((root / "private.iso").exists())

    def test_wrong_iso_or_rom_identity_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            iso, rom, target, pins = self.fixtures(root)
            with pins[0], pins[1], pins[2]:
                iso.write_bytes(b"different ISO")
                with self.assertRaisesRegex(ValueError, "media identity mismatch"):
                    MEDIA.prepare(iso, rom, target, root / "private.iso", build=False)
                iso.write_bytes(b"source HFS image fixture")
                rom.write_bytes(b"different ROM")
                with self.assertRaisesRegex(ValueError, "media identity mismatch"):
                    MEDIA.prepare(iso, rom, target, root / "private.iso", build=False)

    def test_wrong_target_size_or_existing_cd_refuses_before_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            iso, rom, target, pins = self.fixtures(root)
            with pins[0], pins[1], pins[2]:
                target.write_bytes(b"short")
                with self.assertRaisesRegex(ValueError, "target source must be"):
                    MEDIA.prepare(iso, rom, target, root / "private.iso", build=True)
                target.write_bytes(b"target")
                out = root / "private.iso"
                out.write_bytes(b"already here")
                with self.assertRaisesRegex(ValueError, "already exists"):
                    MEDIA.prepare(iso, rom, target, out, build=True)
                self.assertEqual(out.read_bytes(), b"already here")

    def test_macbinary_has_pinned_type_and_exact_data_fork(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rom = root / "rom.bin"
            out = root / "rom.macbin"
            data = bytes(range(255))
            rom.write_bytes(data)
            MEDIA.macbinary_rom(rom, out)
            wrapped = out.read_bytes()
            self.assertEqual(wrapped[65:73], b"tbxichrp")
            self.assertEqual(struct.unpack_from(">I", wrapped, 83)[0], len(data))
            self.assertEqual(wrapped[128:128 + len(data)], data)

    def test_rig_rejects_partial_922_selector_before_qemu(self):
        with tempfile.TemporaryDirectory() as tmp:
            env = {**os.environ, "QEMU_922_INSTALLER_ISO": str(Path(tmp) / "source.iso")}
            env.pop("QEMU_922_ROM", None)
            env.pop("QEMU_DISK_DERIVE", None)
            result = subprocess.run([str(TOOLS / "qemu_oracle/qemu-rig.sh"), "--rundir", str(Path(tmp) / "run")],
                                    env=env, capture_output=True, text=True, timeout=20)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("require each other and QEMU_DISK_DERIVE", result.stderr)
            self.assertFalse((Path(tmp) / "run" / "qemu.pid").exists())


if __name__ == "__main__":
    unittest.main()
