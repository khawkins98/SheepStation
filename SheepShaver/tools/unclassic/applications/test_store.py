"""Classic package selection must not alter host approval or grant new slots."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from store import Selection


class StoreTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.approved = {"firefox": "1-r0", "galculator": "2-r0"}
        self.active = self.root / "active.json"
        self.active.write_bytes(b"untouched")

    def selection(self):
        return Selection(self.root, self.approved, "a" * 64)

    def test_persistence(self):
        for command, slots in zip([b"0", b"1", b"2", b"3"], ["T", "WT", "CT", "WCT"]):
            s = self.selection()
            before = s.current
            self.assertEqual(s.request(command), before + command)
            self.assertEqual(s.request(b"?"), before + command)
            self.assertEqual(self.selection().slots, slots)
            self.assertEqual(self.active.read_bytes(), b"untouched")
            self.assertEqual(Selection(self.root, self.approved, "b" * 64).slots, "WCT")

    def test_reject(self):
        s = self.selection()
        for bad in [b"", b"4", b"00", b"1\n", b"apk", b"\x00"]:
            with self.assertRaises(ValueError):
                s.request(bad)
        self.assertFalse(s.path.exists())
        with self.assertRaises(ValueError):
            Selection(self.root, {"firefox": "1-r0"}, "a" * 64)
        with self.assertRaises(ValueError):
            Selection(self.root, self.approved, "../bad")
        s.path.write_bytes(b"x")
        with self.assertRaises(ValueError):
            self.selection()

    def test_bounded_changes_and_failure(self):
        s = self.selection()
        with patch("catalog._replace", side_effect=OSError):
            with self.assertRaises(OSError):
                s.request(b"1")
        self.assertEqual(s.request(b"?"), b"33")
        s.changes = 64
        self.assertEqual(s.request(b"3"), b"33")
        with self.assertRaises(ValueError):
            s.request(b"0")
