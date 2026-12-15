import gzip
import io
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import combined

INDEXES = [
    ("main/aarch64/APKINDEX.tar.gz", gzip.compress(b"\nP:sway\nV:1-r0\nA:aarch64\nS:6\n")),
    (
        "community/aarch64/APKINDEX.tar.gz",
        gzip.compress(
            b"\nP:wayvnc\nV:0.10.2-r0\nA:aarch64\nS:3\n"
            b"\nP:neatvnc\nV:1.0.4-r0\nA:aarch64\nS:3\n"
            b"\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:3\n"
        ),
    ),
]
SHARED = ("main/aarch64/sway-1-r0.apk", b"shared")
WAYVNC = [
    ("community/aarch64/wayvnc-0.10.2-r0.apk", b"wvn"),
    ("community/aarch64/neatvnc-1.0.4-r0.apk", b"nvn"),
    ("community/aarch64/aml-1.0.0-r0.apk", b"aml"),
]
BASE_MEMBERS = [*INDEXES, SHARED, *WAYVNC]
EDITOR = ("community/aarch64/mousepad-1-r0.apk", b"editor")


class Combined(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.base = self.archive(None, BASE_MEMBERS)
        self.target = self.root / "combined.tar"

    def archive(self, name, members):
        path = self.root / "building.tar"
        with tarfile.open(path, "x") as tar:
            for member, data in members:
                info = tarfile.TarInfo(member)
                if data is None:
                    info.type = tarfile.SYMTYPE
                    info.linkname = "/tmp"
                    tar.addfile(info)
                else:
                    info.size = len(data)
                    tar.addfile(info, io.BytesIO(data))
        pin = combined.digest(path)
        if name is None:
            return path.rename(self.root / f"{pin}.tar"), pin
        (self.root / f"approved-{name}-{self.base[1]}").write_text(pin)
        return path.rename(self.root / f"trial-{name}-{pin}.tar"), pin

    def prepare(self, *names):
        return combined.prepare(self.root, self.base, names)

    def test_all_profiles_reproducible_originals_intact(self):
        names = tuple(combined.MANIFEST)
        expected = dict(BASE_MEMBERS)
        originals = [self.base]
        for name in names:
            apk = (f"community/aarch64/{name}-1-r0.apk", name.encode())
            expected.update([apk])
            originals.append(self.archive(name, [*INDEXES, SHARED, apk]))
        path, pin = self.prepare(*names)
        self.assertEqual(pin, combined.digest(path))
        self.assertEqual(path.stat().st_mode & 0o777, 0o400)
        with tarfile.open(path) as tar:
            self.assertEqual(len(tar.getmembers()), len(expected))
            for member in tar:
                self.assertEqual(tar.extractfile(member).read(), expected[member.name])
        path.unlink()
        self.assertEqual(self.prepare(*reversed(names)), (path, pin))
        for source, original in originals:
            self.assertEqual(combined.digest(source), original)

    def test_reject_unapproved_and_changed_sources(self):
        for names in [(), ("mousepad",), ("bash",), ("mousepad", "mousepad")]:
            with self.assertRaises(ValueError):
                self.prepare(*names)
        path, _ = self.archive("mousepad", [*INDEXES, EDITOR])
        path.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "trial archive"):
            self.prepare("mousepad")
        self.base[0].write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "base archive"):
            self.prepare("mousepad")
        self.assertFalse(self.target.exists())

    def test_no_overwrite(self):
        self.archive("mousepad", [*INDEXES, EDITOR])
        self.target.write_bytes(b"existing")
        with self.assertRaises(FileExistsError):
            self.prepare("mousepad")
        self.assertEqual(self.target.read_bytes(), b"existing")

    def test_reject_collision_traversal_and_missing_index(self):
        for members in [
            [*INDEXES, (SHARED[0], b"forged")],
            [(INDEXES[0][0], b"changed"), INDEXES[1], EDITOR],
            [*INDEXES, EDITOR, EDITOR],
            [*INDEXES, ("main/aarch64/../../file.apk", b"bad")],
            [*INDEXES, (EDITOR[0], None)],
            [INDEXES[1], EDITOR],
        ]:
            with self.subTest(members=members):
                self.archive("mousepad", members)
                with self.assertRaises(ValueError):
                    self.prepare("mousepad")
                self.assertFalse(self.target.exists())

    def test_bounds_apply_to_union(self):
        self.archive("mousepad", [*INDEXES, SHARED, EDITOR])
        base_size = sum(len(b) for _, b in BASE_MEMBERS)
        for setting in (
            {"MAX_APKS": len(WAYVNC) + 1},
            {"MAX_BYTES": base_size},
        ):
            with (
                patch.multiple(combined, **setting),
                self.assertRaisesRegex(ValueError, "limit"),
            ):
                self.prepare("mousepad")
            self.assertFalse(self.target.exists())
        with patch.object(combined, "MAX_APKS", len(WAYVNC) + 2):
            self.prepare("mousepad")

    def test_expanded_set_uses_expanded_bounds_without_widening_core(self):
        names = tuple(combined.ALL_MANAGED)
        expected = dict(BASE_MEMBERS)
        for name in names:
            apk = (f"community/aarch64/{name}-1-r0.apk", name.encode())
            expected.update([apk])
            self.archive(name, [*INDEXES, SHARED, apk])
        with patch.object(combined, "MAX_APKS", len(WAYVNC) + 2):
            with self.assertRaisesRegex(ValueError, "limit"):
                self.prepare(*combined.MANIFEST)
            path, _ = self.prepare(*names)
            with tarfile.open(path) as tar:
                self.assertEqual(len(tar.getmembers()), len(expected))

    def test_reject_grim_only_base_archive(self):
        grim_base = self.archive(None, [*INDEXES, SHARED])
        self.archive("mousepad", [*INDEXES, EDITOR])
        with self.assertRaisesRegex(ValueError, "wayvnc >= 0.9"):
            combined.prepare(self.root, grim_base, ("mousepad",))
