"""Classic package selection must not alter host approval or grant new slots."""

import gzip
import io
import tarfile
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import shared
from store import Selection


def _wayvnc_repo_bytes() -> bytes:
    stream = io.BytesIO()
    main_idx = gzip.compress(b"\nP:sway\nV:1.10-r0\nA:aarch64\nS:4\n")
    comm_idx = gzip.compress(
        b"\nP:wayvnc\nV:0.10.2-r0\nA:aarch64\nS:3\n"
        b"\nP:neatvnc\nV:1.0.4-r0\nA:aarch64\nS:3\n"
        b"\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:3\n"
    )
    members = [
        ("main/aarch64/APKINDEX.tar.gz", main_idx),
        ("community/aarch64/APKINDEX.tar.gz", comm_idx),
        ("main/aarch64/sway-1.10-r0.apk", b"sway"),
        ("community/aarch64/wayvnc-0.10.2-r0.apk", b"wvn"),
        ("community/aarch64/neatvnc-1.0.4-r0.apk", b"nvn"),
        ("community/aarch64/aml-1.0.0-r0.apk", b"aml"),
    ]
    with tarfile.open(fileobj=stream, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for arcname, payload in members:
            info = tarfile.TarInfo(arcname)
            info.size = len(payload)
            tar.addfile(info, io.BytesIO(payload))
    return stream.getvalue()


class StoreTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.approved = {"firefox": "1-r0", "galculator": "2-r0"}
        self.active = self.root / "active.json"
        self.active.write_bytes(b"untouched")
        self.repo_tar = self.root / "repo-wayvnc.tar"
        self.repo_tar.write_bytes(_wayvnc_repo_bytes())
        self.repo_media = [self.repo_tar, shared.digest(self.repo_tar)]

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

    def test_expanded_workspace_and_app_prefs_staging(self):
        import app_prefs

        (self.root / "build").mkdir()
        (self.root / "state/.uc-packages").mkdir(parents=True)
        app_prefs.update(self.root / "state/.uc-packages", "desktop", "ui_scale", "large")
        app_prefs.update(self.root / "state/.uc-packages", "galculator", "show_menu_bar", True)
        app_prefs.update(self.root / "state/.uc-packages", "firefox", "text_scale", "large")
        pins = {}
        for name in (
            "uc-mux",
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
        media = [self.root / "uc-mux", pins["uc-mux"]]
        args = SimpleNamespace(
            build=self.root,
            state=self.root / "state",
            repo=self.repo_media,
            site=media,
            volumes=True,
            action="workspace",
            workspace_disk=self.root / "disk",
            editors=dict.fromkeys(shared.documents.ALL_EDITORS.values()),
        )
        with (
            patch.object(shared, "build_pins", return_value=pins),
            patch("icons.native.shortcut") as native_sc,
            patch("icons.terminal.shortcut"),
            patch("icons.terminal.volume_shortcut"),
            patch("documents.media", return_value=(media[0], [])),
            patch(
                "documents.mux_shortcuts_with_images",
                side_effect=lambda *a, **kw: ([], [{} for _ in range(8)]),
            ),
        ):
            self.selection().request(b"3")
            args.center = self.selection()
            args.center.library = object()
            work = self.root / "expanded"
            work.mkdir()
            shared.prepare(args, None, work, args.center.slots)
            self.assertEqual((work / "profile").read_text(), "MUXTD")
            self.assertEqual(len(native_sc.call_args.args[6]), 6)
            with tarfile.open(work / "assets/helper.tar") as tar:
                self.assertIn("uc-mux", tar.getnames())
                self.assertIn("manifest", tar.getnames())
                self.assertIn("manifest-packages", tar.getnames())
                self.assertIn(b"14px", tar.extractfile("platinum.css").read())
                self.assertEqual(
                    tar.extractfile("galculator.conf").read(),
                    b"[general]\nshow_menu_bar=TRUE\n",
                )
                self.assertIn(
                    b"font.minimum-size.x-western",
                    tar.extractfile("firefox-prefs.js").read(),
                )

    def test_workspace_shell_and_desktop_are_independent(self):
        (self.root / "build").mkdir()
        pins = {}
        for name in (
            "uc-mux",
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
        media = [self.root / "uc-mux", pins["uc-mux"]]
        args = SimpleNamespace(
            build=self.root,
            repo=self.repo_media,
            site=media,
            volumes=True,
            action="workspace",
            workspace_disk=self.root / "disk",
        )
        with (
            patch.object(shared, "build_pins", return_value=pins),
            patch("icons.native.shortcut"),
            patch("icons.terminal.shortcut"),
            patch("icons.terminal.volume_shortcut"),
            patch("documents.media", return_value=(media[0], [])),
            patch("documents.mux_shortcuts_with_images", side_effect=lambda *a, **kw: ([], [{} for _ in range(4)])),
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
                        has_mux = desktop or bool(apps)
                        expected_profile = ("MUX" if has_mux else "") + "TD"
                        self.assertEqual((work / "profile").read_text(), expected_profile)
                        with tarfile.open(work / "assets/helper.tar") as tar:
                            self.assertEqual("uc-mux" in tar.getnames(), has_mux)
                            self.assertEqual("shell.tar" in tar.getnames(), bash)
                            self.assertEqual(
                                "platinum.css" in tar.getnames(), has_mux
                            )
                            self.assertEqual(
                                "managed-terminal" in tar.getnames(), desktop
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
            "uc-mux",
            "terminal",
            "build/UnclassicApp.bin",
            "build/Terminal.bin",
            "build/SoftwareCenter.bin",
        ):
            path = self.root / name
            path.write_bytes(b"fixture")
            pins[name] = shared.digest(path)
        media = [self.root / "uc-mux", pins["uc-mux"]]
        args = SimpleNamespace(build=self.root, repo=self.repo_media, site=media)
        with (
            patch.object(shared, "build_pins", return_value=pins),
            patch("documents.mux_shortcuts_with_images", side_effect=lambda *a, **kw: ([], [])),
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

    def test_documents_shortcuts_expanded_and_verify(self):
        import documents
        import icons

        work = self.root / "shortcuts"
        (work / "build").mkdir(parents=True)
        tmpl = work / "build/UnclassicApp.bin"
        tmpl.write_bytes(b"template-bytes")
        pin = shared.digest(tmpl)
        archives = {}
        for name in documents.ALL_EDITORS.values():
            p = work / f"{name}.tar"
            p.write_bytes(name.encode())
            archives[name] = (p, shared.digest(p))

        # Direct _verify_expanded_archive checks digest, missing, symlink, and bound.
        documents._verify_expanded_archive("libreoffice-writer", archives["libreoffice-writer"])
        with self.assertRaisesRegex(ValueError, "unapproved expanded"):
            documents._verify_expanded_archive(
                "libreoffice-writer", (archives["libreoffice-writer"][0], "0" * 64)
            )
        link = work / "link.tar"
        link.symlink_to(archives["gnome-2048"][0])
        with self.assertRaisesRegex(ValueError, "unapproved expanded"):
            documents._verify_expanded_archive("gnome-2048", (link, archives["gnome-2048"][1]))
        with patch.object(documents, "MIB", 1), self.assertRaisesRegex(ValueError, "unapproved expanded"):
            p2 = work / "big.tar"
            p2.write_bytes(b"x" * 500)
            documents._verify_expanded_archive("libreoffice-writer", (p2, shared.digest(p2)))

        fake_png = {16: b"16", 32: b"32"}
        with (
            patch("mousepad.desktop.artwork", return_value=fake_png) as core_art,
            patch.object(
                icons,
                "decorate_v2",
                side_effect=lambda work, tmpl, rp, rd, *, app_id, title, package, icon_paths, caps=0, creator=None, app_digest=None, pngs=None: work
                / f"{app_id}.bin",
            ) as dec,
        ):
            apps, images = documents.mux_shortcuts_with_images(
                work,
                work,
                self.repo_media,
                pin,
                tuple(documents.ALL_EDITORS.values()),
                editor_archives=archives,
                volume_share=True,
            )
            self.assertEqual(core_art.call_count, 4)
            self.assertEqual(len(apps), 6)
            self.assertEqual(len(images), 6)
            self.assertEqual(
                [c.kwargs["caps"] for c in dec.call_args_list],
                [0x06, 0x06, 0x06, 0x16, 0x06, 0x22],
            )
            for pngs in images[4:]:
                self.assertIn(16, pngs)
                self.assertIn(32, pngs)
