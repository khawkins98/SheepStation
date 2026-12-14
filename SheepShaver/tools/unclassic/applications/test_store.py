"""Classic package selection must not alter host approval or grant new slots."""

import tarfile
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import shared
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

    def test_only_the_documents_workspace_requests_a_finder_window(self):
        args = SimpleNamespace(action="workspace", system="seed", workspace_disk="disk")
        with patch.object(shared.run, "media") as media:
            shared.session_media(self.root, [], args, folder=True)
            self.assertFalse(media.call_args.kwargs["show_apps"])
            args.editors = {"mousepad": "fixture"}
            shared.session_media(self.root, [], args, folder=True)
            self.assertTrue(media.call_args.kwargs["show_apps"])
            args.workspace_disk = None
            shared.session_media(self.root, [], args, folder=True)
            self.assertNotIn("show_apps", media.call_args.kwargs)

    def test_workspace_shell_and_desktop_are_independent(self):
        (self.root / "build").mkdir()
        pins = {}
        for name in (
            "helper",
            "volume",
            "terminal",
            "build/Terminal.bin",
            "build/VolumeShare.bin",
            "build/UnclassicApp.bin",
            "build/SoftwareCenter.bin",
        ):
            path = self.root / name
            path.write_bytes(b"fixture")
            pins[name] = shared.digest(path)
        media = [self.root / "helper", pins["helper"]]
        args = SimpleNamespace(
            build=self.root,
            repo=media,
            site=media,
            volumes=True,
            action="workspace",
            workspace_disk=self.root / "disk",
        )
        with (
            patch.object(shared, "build_pins", return_value=pins),
            patch.object(shared, "shortcuts", return_value=[]),
            patch("icons.native.shortcut"),
            patch("icons.terminal.shortcut"),
            patch("icons.terminal.volume_shortcut"),
            patch("documents.media", return_value=(media[0], [])),
            patch("documents.shortcuts", return_value=([], [])),
        ):
            for mask, apps in ((b"3", "WC"), (b"0", "")):
                self.selection().request(mask)
                args.center = self.selection()
                args.center.library = object()
                for desktop in (False, True):
                    args.editors = (
                        dict.fromkeys(shared.documents.EDITORS.values())
                        if desktop
                        else None
                    )
                    for bash in (False, True):
                        args.shell_archive = media if bash else None
                        work = self.root / f"{apps}-{desktop}-{bash}"
                        work.mkdir()
                        shared.prepare(args, None, work, args.center.slots)
                        channels = apps + ("MAGR" if desktop else "") + "TD"
                        self.assertEqual((work / "profile").read_text(), channels)
                        with tarfile.open(work / "assets/helper.tar") as tar:
                            self.assertEqual("shell.tar" in tar.getnames(), bash)
                            self.assertEqual(
                                "platinum.css" in tar.getnames(), desktop or bool(apps)
                            )
            args.action = "volumes"
            args.editors = None
            bad = self.root / "stale"
            bad.mkdir()
            with self.assertRaisesRegex(ValueError, "library terminal"):
                shared.prepare(args, None, bad, args.center.slots)

    def test_library_assets_are_local_to_the_profile(self):
        (self.root / "build").mkdir()
        pins = {}
        for name in (
            "helper",
            "terminal",
            "build/Terminal.bin",
            "build/SoftwareCenter.bin",
        ):
            path = self.root / name
            path.write_bytes(b"fixture")
            pins[name] = shared.digest(path)
        media = [self.root / "helper", pins["helper"]]
        args = SimpleNamespace(build=self.root, repo=media, site=media)
        with (
            patch.object(shared, "build_pins", return_value=pins),
            patch.object(shared, "shortcuts", side_effect=lambda *a: []),
            patch("icons.native.shortcut"),
            patch("icons.terminal.shortcut"),
        ):
            for mode, mask in (("center", b"3"), ("library", b"3"), ("library", b"1")):
                self.selection().request(mask)
                args.center = self.selection()
                if mode == "library":
                    args.center.library = object()
                work = self.root / (mode + args.center.slots)
                work.mkdir()
                shared.prepare(args, None, work, args.center.slots)
                with tarfile.open(work / "assets/helper.tar") as tar:
                    self.assertNotIn("shell.tar", tar.getnames())
                    self.assertNotIn("inputrc", tar.getnames())
                    if mode == "library" and "C" in args.center.slots:
                        self.assertEqual(
                            tar.extractfile("platinum.css").read(),
                            (shared.HERE / "platinum.css").read_bytes(),
                        )
                    else:
                        self.assertNotIn("platinum.css", tar.getnames())

            args.shell_archive = media
            work = self.root / "bash"
            work.mkdir()
            shared.prepare(args, None, work, args.center.slots)
            with tarfile.open(work / "assets/helper.tar") as tar:
                self.assertEqual(tar.extractfile("shell.tar").read(), b"fixture")
                self.assertEqual(
                    tar.extractfile("inputrc").read(),
                    (shared.HERE / "terminal/inputrc").read_bytes(),
                )
            args.shell_archive = (media[0], "a" * 64)
            for mode in ("bad-pin", "legacy", "standalone"):
                work = self.root / mode
                work.mkdir()
                if mode == "legacy":
                    args.shell_archive = media
                    args.center.library = None
                if mode == "standalone":
                    args.center = None
                with self.assertRaisesRegex(
                    ValueError, "shell archive|library terminal"
                ):
                    shared.prepare(args, None, work, "WT")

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
