"""Offline checks for the host boundary. No boot or network required."""
import gzip
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import stage


class StageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for repo, name in zip(stage.INDEXES, ("app", "lib")):
            path = self.root / repo
            path.parent.mkdir(parents=True)
            data = f"\nP:{name}\nV:1-r1\nA:aarch64\nS:48\n"
            path.write_bytes(gzip.compress(data.encode()))

    def test_signed_name_selection(self):
        transaction = b"( 1/2) Installing app (1-r1)\n( 2/2) Installing lib (1-r1)\n"
        self.assertEqual(stage.select_packages(self.root, transaction),
                         {"main/aarch64/app-1-r1.apk": 48, "community/aarch64/lib-1-r1.apk": 48})
        for bad in (b"", transaction.splitlines()[0], transaction * 2,
                    transaction.replace(b"lib", b"../app"),
                    transaction.replace(b"lib", b"app"),
                    transaction.replace(b"1-r1", b"2-r1")):
            with self.assertRaises(ValueError):
                stage.select_packages(self.root, bad)

    def test_rejects_non_repo_urls_before_request(self):
        with patch.object(stage.sp, "run") as request:
            for name in ("https://example.test/other.apk", "main/aarch64/../other.apk",
                         "main/aarch64/a,b.apk", "main/x86/foo.apk", "main/aarch64/a.apk?b.apk",
                         "community/aarch64/%2e%2e.apk"):
                with self.assertRaises(ValueError):
                    stage.fetch(self.root, name, 1024)
            request.assert_not_called()

    def test_normalizes_tar_order_and_never_clobbers(self):
        first, second = self.root / "one.tar", self.root / "two.tar"
        stage.archive(self.root, stage.INDEXES, first)
        stage.archive(self.root, reversed(stage.INDEXES), second)
        with self.assertRaises(FileExistsError):
            stage.archive(self.root, [], second)
        self.assertEqual(first.read_bytes(), second.read_bytes())


if __name__ == "__main__":
    unittest.main()
