"""CLI coverage for donor-free boot-disk crafting (#365)."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import apm
import ata_driver
from test_apm_tool import build_bare_hfs


SCRIPT = Path(__file__).resolve().parents[1] / "core" / "craft-bootable-ata-disk.py"


class SyntheticCraftCliCase(unittest.TestCase):
    def test_bare_hfs_needs_no_driver_donor(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            hfs = tmp / "boot.dsk"
            out = tmp / "wrapped.dsk"
            payload = build_bare_hfs("Synthetic", 24)
            hfs.write_bytes(payload)
            result = subprocess.run(
                [sys.executable, SCRIPT, "--hfs", hfs, "--out", out],
                text=True, capture_output=True, timeout=120
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(ata_driver.DRIVER_SHA256, result.stdout)
            disk = out.read_bytes()
            drivers = apm.parse_drivers(disk)
            self.assertEqual(len(drivers), 1)
            self.assertEqual(drivers[0].dtype, 0x0701)
            _, parts = apm.parse(disk)
            hfs_part = next(p for p in parts if p.type == "Apple_HFS")
            self.assertEqual(hfs_part.idx, 6)
            self.assertEqual(
                disk[hfs_part.start * apm.BS:hfs_part.start * apm.BS + len(payload)],
                payload,
            )

    def test_rejects_nonbootable_bare_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            hfs = tmp / "not-bootable.dsk"
            out = tmp / "wrapped.dsk"
            hfs.write_bytes(b"\0" * (8 * apm.BS))
            result = subprocess.run(
                [sys.executable, SCRIPT, "--hfs", hfs, "--out", out],
                text=True, capture_output=True, timeout=120
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("'LK' boot blocks missing", result.stderr)
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
