"""Offline coverage for the ATI asset recovery/readiness contract (#990)."""

import hashlib
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import rage128ps_assets as assets
from sheeplib import readiness


class Rage128PsAssetCase(unittest.TestCase):
    PAYLOAD = b"exact-test-ndrv"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.disk = self.root / "games disk.dsk"
        self.target = self.root / "permanent assets" / "driver.pef"
        self.constants = (
            mock.patch.object(assets, "NDRV_OFFSET", 37),
            mock.patch.object(assets, "NDRV_SIZE", len(self.PAYLOAD)),
            mock.patch.object(
                assets, "NDRV_SHA256", hashlib.sha256(self.PAYLOAD).hexdigest()),
        )
        for patcher in self.constants:
            patcher.start()
            self.addCleanup(patcher.stop)
        self.addCleanup(self.tmp.cleanup)

    def write_disk(self, payload=None):
        with self.disk.open("wb") as stream:
            stream.seek(assets.NDRV_OFFSET)
            stream.write(self.PAYLOAD if payload is None else payload)

    def test_missing_ndrv_is_atomically_recovered_and_verified(self):
        self.write_disk()
        result = assets.ensure_ndrv(self.target, self.disk)
        self.assertEqual(result, self.target.resolve())
        self.assertEqual(self.target.read_bytes(), self.PAYLOAD)
        self.assertEqual(self.target.stat().st_mode & 0o777, 0o644)
        self.assertFalse(list(self.target.parent.glob("*.tmp")))

    def test_valid_existing_ndrv_does_not_need_the_source_disk(self):
        self.target.parent.mkdir(parents=True)
        self.target.write_bytes(self.PAYLOAD)
        self.assertEqual(assets.ensure_ndrv(self.target, self.disk), self.target.resolve())

    def test_wrong_existing_file_is_never_overwritten(self):
        self.write_disk()
        self.target.parent.mkdir(parents=True)
        self.target.write_bytes(b"do-not-destroy")
        with self.assertRaisesRegex(assets.NdrvRecoveryError, "refusing to overwrite"):
            assets.ensure_ndrv(self.target, self.disk)
        self.assertEqual(self.target.read_bytes(), b"do-not-destroy")

    def test_file_racing_atomic_publish_is_never_overwritten(self):
        self.write_disk()

        def race(_source, destination):
            Path(destination).write_bytes(b"racing-user-file")
            raise FileExistsError(destination)

        with mock.patch.object(assets.os, "link", side_effect=race):
            with self.assertRaisesRegex(assets.NdrvRecoveryError, "appeared during recovery"):
                assets.ensure_ndrv(self.target, self.disk)
        self.assertEqual(self.target.read_bytes(), b"racing-user-file")

    def test_failed_carve_names_every_recovery_fact(self):
        self.write_disk(b"wrong-test-bytes")
        with self.assertRaises(assets.NdrvRecoveryError) as caught:
            assets.ensure_ndrv(self.target, self.disk)
        message = str(caught.exception)
        self.assertIn(str(self.target.resolve()), message)
        self.assertIn(assets.NDRV_SHA256, message)
        self.assertIn(str(assets.DEFAULT_NDRV), message)
        self.assertIn("dd if=", message)
        self.assertIn(f"skip={assets.NDRV_OFFSET}", message)
        self.assertIn(f"count={assets.NDRV_SIZE}", message)

    def test_recovery_command_quotes_paths_with_spaces(self):
        command = assets.recovery_command(self.disk, self.target)
        self.assertIn("'" + str(self.disk) + "'", command)
        self.assertIn("'" + str(self.target) + "'", command)

    def test_doctor_reports_recoverable_without_writing(self):
        self.write_disk()
        with (mock.patch.object(assets, "resolved_games_disk", return_value=self.disk),
              mock.patch.object(assets, "resolved_ndrv", return_value=self.target),
              mock.patch.object(assets, "resolved_optical",
                                side_effect=lambda game: self.root / f"{game}.iso")):
            checks = readiness.check_rage128ps_assets()
        ndrv = next(check for check in checks if check.name == "ati-rage128ps-ndrv")
        self.assertEqual(ndrv.status, "warn")
        self.assertIn("RECOVERABLE", ndrv.detail)
        self.assertFalse(self.target.exists(), "doctor is a read-only report")


if __name__ == "__main__":
    unittest.main()
