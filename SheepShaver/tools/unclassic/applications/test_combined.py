import io
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import combined

INDEXES = [(name, name.encode()) for name in combined.INDEXES]
SHARED = ("main/aarch64/sway-1-r0.apk", b"shared")
EDITOR = ("community/aarch64/mousepad-1-r0.apk", b"editor")


class Combined(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.base = self.archive(None, [*INDEXES, SHARED])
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
        expected = dict([*INDEXES, SHARED])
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
        for setting in (
            {"MAX_APKS": 1},
            {"MAX_BYTES": sum(len(b) for _, b in [*INDEXES, SHARED])},
        ):
            with (
                patch.multiple(combined, **setting),
                self.assertRaisesRegex(ValueError, "limit"),
            ):
                self.prepare("mousepad")
            self.assertFalse(self.target.exists())
        with patch.object(combined, "MAX_APKS", 2):
            self.prepare("mousepad")

    def test_expanded_set_uses_expanded_bounds_without_widening_core(self):
        names = tuple(combined.ALL_MANAGED)
        expected = dict([*INDEXES, SHARED])
        for name in names:
            apk = (f"community/aarch64/{name}-1-r0.apk", name.encode())
            expected.update([apk])
            self.archive(name, [*INDEXES, SHARED, apk])
        with patch.object(combined, "MAX_APKS", 2):
            with self.assertRaisesRegex(ValueError, "limit"):
                self.prepare(*combined.MANIFEST)
            path, _ = self.prepare(*names)
            with tarfile.open(path) as tar:
                self.assertEqual(len(tar.getmembers()), len(expected))
