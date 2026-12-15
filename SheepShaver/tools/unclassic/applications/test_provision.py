"""Synthetic, offline provisioning. No sample or developer media required."""

import gzip
import hashlib
import io
import json
import subprocess
import sys
import tarfile
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import companion
import connection
import packages
import prepare_kit
import provision as p
import trials
import workspace


def pin(data):
    return hashlib.sha256(data).hexdigest()


def valid_wayvnc_base_tar(*, include_wayvnc=True):
    stream = io.BytesIO()
    main_idx = gzip.compress(b"\nP:sway\nV:1.10-r0\nA:aarch64\nS:4\n")
    comm_pkgs = (
        "\nP:wayvnc\nV:0.10.2-r0\nA:aarch64\nS:3\n"
        "\nP:neatvnc\nV:1.0.4-r0\nA:aarch64\nS:3\n"
        "\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:3\n"
        if include_wayvnc
        else "\nP:grim\nV:1.4.1-r0\nA:aarch64\nS:4\n"
    )
    comm_idx = gzip.compress(comm_pkgs.encode())
    members = [
        ("main/aarch64/APKINDEX.tar.gz", main_idx),
        ("community/aarch64/APKINDEX.tar.gz", comm_idx),
        ("main/aarch64/sway-1.10-r0.apk", b"sway"),
    ]
    if include_wayvnc:
        members += [
            ("community/aarch64/wayvnc-0.10.2-r0.apk", b"wvn"),
            ("community/aarch64/neatvnc-1.0.4-r0.apk", b"nvn"),
            ("community/aarch64/aml-1.0.0-r0.apk", b"aml"),
        ]
    else:
        members += [("community/aarch64/grim-1.4.1-r0.apk", b"grim")]
    with tarfile.open(fileobj=stream, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for arcname, payload in members:
            info = tarfile.TarInfo(arcname)
            info.size = len(payload)
            tar.addfile(info, io.BytesIO(payload))
    return stream.getvalue()


@unittest.skipUnless(sys.platform == "darwin", "requires APFS clonefile")
class Provision(unittest.TestCase):
    def setUp(self):
        tree = tempfile.TemporaryDirectory()
        self.addCleanup(tree.cleanup)
        self.base = Path(tree.name).resolve()
        self.kit = self.base / "original kit"
        self.bundle = self.base / "bundle"
        self.fresh = self.base / "new kit"
        self.state = self.kit / "state"
        self.root = self.state / ".uc-packages"
        for folder in (self.kit, self.state, self.root):
            folder.mkdir(mode=0o700)

        for prefix, files in p.BUILDS.items():
            pins = []
            for name in (*files, "unused"):
                path = self.kit / prefix / name
                path.parent.mkdir(exist_ok=True)
                path.write_bytes(name.encode())
                pins.append(f"{pin(name.encode())}  {name}\n")
            (self.kit / prefix / "pins").write_text("".join(pins))

        self.system = self.base / "pristine"
        self.system.write_bytes(b"fresh Mac")
        (self.root / "workspace.dsk").write_bytes(b"documents")
        (self.root / "workspace.dsk").chmod(0o600)
        (self.base / "boot").mkdir()
        for name in (*p.ALPINE, "site.tar"):
            (self.base / name).write_bytes(name.encode())
        fake = patch.dict(p.ALPINE, {name: pin(name.encode()) for name in p.ALPINE})
        fake.start()
        self.addCleanup(fake.stop)
        self.config = dict(
            boot=str(self.base / "boot"),
            live=str(self.base / "live.iso"),
            system=str(self.system),
            site=str(self.base / "site.tar"),
            sha256=pin(b"site.tar"),
        )
        (self.kit / "kit.json").write_text(json.dumps(self.config))
        base_blob = valid_wayvnc_base_tar(include_wayvnc=True)
        self.digest = pin(base_blob)
        (self.root / (self.digest + ".tar")).write_bytes(base_blob)
        packages.publish(
            self.root, {"galculator": "2-r1", "firefox": "1-r2"}, self.digest
        )
        for name in p.MANIFEST:
            self.approve(name)
        for name in (
            "next-" + self.digest,
            "layer",
            "center-" + self.digest,
            "other.tar",
        ):
            (self.root / name).write_bytes(b"private")
        for name in ("log", "sheepstation.connection", "launch.pending"):
            (self.kit / name).write_bytes(b"private")

    def approve(self, name):
        key = pin(name.encode())
        (self.root / f"approved-{name}-{self.digest}").write_text(key)
        archive = self.root / f"trial-{name}-{key}.tar"
        archive.write_bytes(name.encode())
        return archive

    def fake_gui(self):
        gui = self.base / "developer's GUI"
        gui.write_text(
            f"#!/bin/sh\n# NS_UNCLASSIC_KIT {Path(connection.__file__).resolve()}\n/usr/bin/env\n"
        )
        gui.chmod(0o755)
        (self.base / "cargo-link").hardlink_to(gui)
        engine = self.base / "Mac's $(false)"
        engine.write_text("test")
        engine.chmod(0o700)
        fake = patch.object(prepare_kit, "ENGINE", engine)
        fake.start()
        self.addCleanup(fake.stop)
        return gui

    def test_prepare_launcher(self):
        gui = self.fake_gui()
        dest = self.base / "developer's kit"
        source = self.kit / "kit.json"
        original = source.read_bytes()
        launcher = prepare_kit.prepare(self.kit, dest, gui, pin(b"fresh Mac"))
        self.assertEqual(source.read_bytes(), original)
        self.assertTrue(connection.manage(dest, "status")["ready"])
        self.assertFalse((dest / "Workspace").exists())
        self.assertEqual(gui.stat().st_mode & 0o777, 0o755)
        gui.write_text("standard rebuild")
        result = subprocess.run(
            [launcher],
            env={"NS_HOST_WAIT": "bad", "HOME": "/wrong", "NS_SLOT_BINARY": "/wrong"},
            text=True,
            capture_output=True,
            check=True,
            timeout=5,
        )
        env = dict(
            row.split("=", 1) for row in result.stdout.splitlines() if "=" in row
        )
        self.assertNotIn("NS_HOST_WAIT", env)
        self.assertEqual(env["NS_SLOT_BINARY"], str(prepare_kit.ENGINE))
        self.assertEqual(env["NS_SHEEP_CLI"], str(prepare_kit.SHEEP))
        new_mac = dest / "New Mac.command"
        self.assertEqual(new_mac.stat().st_mode & 0o777, 0o700)
        self.assertTrue(new_mac.read_text().rstrip().endswith("./SheepStation --new-mac"))
        self.assertNotIn("--new-mac", launcher.read_text())
        self.assertEqual(env["NS_UNCLASSIC_KIT"], str(dest))
        self.assertEqual(env["HOME"], str(dest / "gui-home"))
        self.assertEqual(env["CFFIXED_USER_HOME"], env["HOME"])
        self.assertEqual(env["NS_SHEEPSSL_DIR"], str(dest / "gui-home/sheepssl"))
        with self.assertRaises(FileExistsError):
            prepare_kit.prepare(self.kit, dest, gui, pin(b"fresh Mac"))

    def test_prepare_without_source_registration(self):
        gui = self.fake_gui()
        record = self.kit / "kit.json"
        record.unlink()
        site = self.kit / "site.tar"
        site.write_bytes(b"site")
        site_pin = self.kit / "site.pin"
        site_pin.write_text(f"{pin(b'site')}  {site}\n")
        media = dict(
            boot=self.base / "boot", live=self.base / "live.iso", system=self.system
        )
        prepare_kit.prepare(self.kit, self.fresh, gui, pin(b"fresh Mac"), **media)
        self.assertFalse(record.exists())
        self.assertTrue(connection.manage(self.fresh, "status")["ready"])
        site_pin.write_text(site_pin.read_text() * 2)
        with self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.bundle, gui, pin(b"fresh Mac"), **media)
        self.assertFalse(self.bundle.exists())

    def test_prepare_refuses_partial_or_unsafe_destination(self):
        gui = self.fake_gui()
        with self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.state / "output", gui, pin(b"fresh Mac"))
        self.assertFalse((self.state / "output").exists())
        with self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.bundle, gui, pin(b"wrong"))
        self.assertFalse((self.bundle / "UnClassic Settings.command").exists())
        with self.assertRaises(FileExistsError):
            prepare_kit.prepare(self.kit, self.bundle, gui, pin(b"fresh Mac"))
        with workspace.directory(self.kit), self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.fresh, gui, pin(b"fresh Mac"))
        self.assertFalse((self.fresh / "install.sha256").exists())

    def test_prepare_cli_requires_one_media_source(self):
        command = [
            sys.executable,
            "-I",
            prepare_kit.__file__,
            "--source",
            self.kit,
            "--destination",
            self.fresh,
            "--gui",
            self.fake_gui(),
            "--system-sha256",
            pin(b"fresh Mac"),
        ]
        for flags in ([], ["--live", "live.iso"], ["--use-kit-json", "--boot", "boot"]):
            with self.subTest(flags=flags):
                result = subprocess.run(
                    command + flags, capture_output=True, text=True, timeout=5
                )
                self.assertEqual(result.returncode, 2)
                self.assertIn("choose --use-kit-json", result.stderr)
                self.assertFalse(self.fresh.exists())

    def test_prepare_requires_development_gui_from_this_checkout(self):
        gui = self.fake_gui()
        controller = Path(connection.__file__).resolve()
        for destination, markers in (
            (self.fresh, str(controller)),
            (self.bundle, f"NS_UNCLASSIC_KIT {self.base}/other/connection.py"),
        ):
            with self.subTest(markers=markers):
                gui.write_text(markers)
                with self.assertRaisesRegex(ValueError, "unclassic-dev"):
                    prepare_kit.prepare(self.kit, destination, gui, pin(b"fresh Mac"))
                self.assertEqual(
                    (destination / "SheepStation").stat().st_mode & 0o777, 0o600
                )
                self.assertFalse((destination / "UnClassic Settings.command").exists())
                self.assertFalse((destination / "Media").exists())

    def test_prepare_requires_executable_gui(self):
        gui = self.fake_gui()
        gui.chmod(0o600)
        with self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.fresh, gui, pin(b"fresh Mac"))
        self.assertFalse((self.fresh / "SheepStation").exists())

    def test_prepare_link_exception_only_for_gui(self):
        gui = self.fake_gui()
        self.assertEqual(gui.stat().st_nlink, 2)
        helper = self.kit / "uc-mux"
        helper.chmod(0o700)
        (self.base / "helper-link").hardlink_to(helper)
        with self.assertRaises(ValueError):
            prepare_kit.prepare(self.kit, self.fresh, gui, pin(b"fresh Mac"))
        self.assertEqual((self.fresh / "SheepStation").stat().st_nlink, 1)
        self.assertFalse((self.fresh / "install.sha256").exists())

    def test_prepare_preserves_gui_metadata_boundary(self):
        gui = self.fake_gui()
        subprocess.run(
            ["/usr/bin/xattr", "-w", "org.example.private", "synthetic", gui],
            check=True,
            timeout=5,
        )
        with self.assertRaisesRegex(ValueError, "metadata"):
            prepare_kit.prepare(self.kit, self.fresh, gui, pin(b"fresh Mac"))
        self.assertFalse((self.fresh / "SheepStation").exists())

    def test_roundtrip(self):
        self.approve("bash")
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertTrue(p.probe(self.bundle, digest))
        manifest = self.bundle / "manifest.json"
        self.assertEqual(pin(manifest.read_bytes()), digest)
        self.assertEqual(
            set(json.loads(manifest.read_bytes())["files"]), set(p.LIMITS) | {p.BASH}
        )
        self.assertEqual(p.install(self.bundle, self.fresh, digest), self.fresh)
        root = self.fresh / "state/.uc-packages"
        _, args = workspace.prepared(self.fresh, self.fresh / "state")
        self.assertIn("--documents", args)
        self.assertEqual(
            connection.manage(self.fresh, "status")["connection"], "absent"
        )
        self.assertNotIn(str(self.kit), (self.fresh / "kit.json").read_text())
        self.assertEqual(packages.current(root), packages.current(self.root))
        for name in (*p.MANIFEST, "bash"):
            self.assertEqual(
                trials.approval(root, self.digest, name)[1], pin(name.encode())
            )
        for tree in (self.bundle, self.fresh):
            for file in tree.rglob("*"):
                self.assertFalse(file.stat().st_mode & 0o077)
                if file.is_file():
                    self.assertNotIn(
                        file.read_bytes(), (b"documents", b"private", b"unused")
                    )
        self.assertFalse((self.bundle / "workspace.dsk").exists())
        disk = root / "workspace.dsk"
        self.assertEqual(disk.read_bytes(), b"fresh Mac")
        disk.write_bytes(b"my edits!")
        self.assertEqual(self.system.read_bytes(), b"fresh Mac")
        self.assertEqual((self.fresh / "system.dsk").read_bytes(), b"fresh Mac")
        with self.assertRaises(FileExistsError):
            p.install(self.bundle, self.fresh, digest)
        self.assertEqual(disk.read_bytes(), b"my edits!")
        self.assertEqual((self.root / "workspace.dsk").read_bytes(), b"documents")

    def test_untrusted_system_never_cloned(self):
        self.system.write_bytes(b"other Mac")
        with patch.object(p, "_clone") as clone, self.assertRaises(ValueError):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        clone.assert_not_called()
        self.assertFalse(self.bundle.exists())

    def test_system_rechecked_after_preflight(self):
        original = p._clone

        def changed(path, target, size):
            if path == self.system:
                path.write_bytes(b"other Mac")
            return original(path, target, size)

        with patch.object(p, "_clone", changed), self.assertRaises(ValueError):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertFalse((self.bundle / "manifest.json").exists())

    def test_metadata_rejected_in_both_directions(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))

        def mark(file, name):
            subprocess.run(
                ["/usr/bin/xattr", "-w", name, "synthetic", file], check=True, timeout=5
            )

        mark(self.system, "com.apple.ResourceFork")
        with self.assertRaisesRegex(ValueError, "metadata"):
            p.export(self.kit, self.base / "second", pin(b"fresh Mac"))
        mark(self.bundle / "uc-mux", "org.example.private")
        with self.assertRaisesRegex(ValueError, "metadata"):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse(self.fresh.exists())

    def test_bundle_nested_symlink(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        folder = self.bundle / "packages"
        folder.rename(self.base / "elsewhere")
        folder.symlink_to(self.base / "elsewhere")
        with self.assertRaises(ValueError):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse(self.fresh.exists())

    def test_candidate_rejected_before_publication(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))

        def reject(kit, state, *, raw):
            self.assertTrue(json.loads(raw)["documents"])
            self.assertFalse((kit / "kit.json").exists())
            raise ValueError("candidate rejected")

        with (
            patch.object(workspace, "prepared", reject),
            self.assertRaisesRegex(ValueError, "candidate rejected"),
        ):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse((self.fresh / "kit.json").exists())

    def test_settings_install_and_reconnect(self):
        parent = self.base / "installer"
        parent.mkdir(mode=0o700)
        digest = p.export(self.kit, parent / "Media", pin(b"fresh Mac"))
        (parent / "install.sha256").write_text(digest + "\n")
        target = parent / "Workspace"
        status = connection.manage(parent, "status")
        self.assertTrue(status["ready"])
        self.assertNotIn("featured", status)
        self.assertFalse(target.exists())
        self.assertEqual(connection.manage(parent, "setup")["connection"], "enabled")
        disk = target / "state/.uc-packages/workspace.dsk"
        disk.write_bytes(b"edited!!!")
        self.assertEqual(connection.manage(parent, "uninstall")["connection"], "absent")
        self.assertEqual(connection.manage(parent, "setup")["connection"], "enabled")
        self.assertEqual(disk.read_bytes(), b"edited!!!")

    def test_no_bash(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        p.install(self.bundle, self.fresh, digest)
        self.assertIsNone(
            trials.approval(self.fresh / "state/.uc-packages", self.digest, "bash")
        )

    def test_refuse_locks_and_stale_workspace(self):
        for folder in (self.kit, self.state, self.root):
            with workspace.directory(folder), self.assertRaises(ValueError):
                p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        (self.root / "workspace.in-use").touch()
        with self.assertRaises(ValueError):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertFalse(self.bundle.exists())

    def test_never_export_working_disk(self):
        config = dict(self.config, system=str(self.root / "workspace.dsk"))
        (self.kit / "kit.json").write_text(json.dumps(config))
        with self.assertRaises(ValueError):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertFalse(self.bundle.exists())

    def test_refuse_symlinks_and_insecure_parents(self):
        alias = self.base / "alias"
        alias.symlink_to(self.kit)
        with self.assertRaises(ValueError):
            p.export(alias, self.bundle, pin(b"fresh Mac"))
        public = self.base / "public"
        public.mkdir()
        public.chmod(0o755)
        with self.assertRaises(ValueError):
            p.export(self.kit, public / "bundle", pin(b"fresh Mac"))
        self.assertFalse((public / "bundle").exists())
        folder = self.kit / "build"
        folder.rename(self.base / "elsewhere")
        folder.symlink_to(self.base / "elsewhere")
        with self.assertRaises(ValueError):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertFalse((self.bundle / "manifest.json").exists())

    def test_approval_and_build_pins(self):
        for i, file in enumerate(
            (
                self.kit / "uc-mux",
                self.approve("bash"),
                self.base / "live.iso",
                self.base / "site.tar",
                self.root / (self.digest + ".tar"),
            )
        ):
            destination = self.base / str(i)
            original = file.read_bytes()
            file.write_bytes(b"other")
            with self.assertRaises(ValueError):
                p.export(self.kit, destination, pin(b"fresh Mac"))
            self.assertFalse((destination / "manifest.json").exists())
            file.write_bytes(original)

    def test_manifest_closed_schema(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        with self.assertRaises(ValueError):
            p.install(self.bundle, self.fresh, "0" * 64)
        self.assertTrue(p.probe(self.bundle, digest))
        manifest = self.bundle / "manifest.json"
        original = json.loads(manifest.read_bytes())
        files = original["files"]
        for data in (
            dict(original, version=True),
            dict(original, version=2),
            dict(original, extra=0),
            dict(original, files={**files, "../escape": files["uc-mux"]}),
            dict(original, files=dict(files, **{"uc-mux": dict(files["uc-mux"], extra=True)})),
            dict(original, files={k: v for k, v in files.items() if k != "volume"}),
        ):
            raw = p._json(data)
            manifest.write_bytes(raw)
            with self.assertRaises(ValueError):
                p.install(self.bundle, self.fresh, pin(raw))
        self.assertFalse(self.fresh.exists())

    def test_probe_is_only_a_presence_check(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        target = self.bundle / "uc-mux"
        target.write_bytes(b"forged")
        self.assertTrue(p.probe(self.bundle, digest))
        with self.assertRaises(ValueError):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse(self.fresh.exists())
        target.write_bytes(b"uc-mux")
        self.assertEqual(p.install(self.bundle, self.fresh, digest), self.fresh)
        target.unlink()
        target.symlink_to(self.kit / "uc-mux")
        with self.assertRaises(ValueError):
            p.probe(self.bundle, digest)

    def test_private_clone_still_checked_after_input_preflight(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        clone = p._clone

        def changed(path, target, size):
            if path == self.bundle / "uc-mux":
                path.write_bytes(b"forged")
            return clone(path, target, size)

        with patch.object(p, "_clone", changed), self.assertRaises(ValueError):
            p.install(self.bundle, self.fresh, digest)
        self.assertTrue(self.fresh.is_dir())
        self.assertFalse((self.fresh / "kit.json").exists())

    def test_legacy_helper_kit_rejected_with_upgrade_message(self):
        p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        manifest = self.bundle / "manifest.json"
        data = json.loads(manifest.read_bytes())
        files = data["files"]
        (self.bundle / "helper").write_bytes(b"legacy")
        files["helper"] = dict(size=6, sha256=pin(b"legacy"))
        raw = p._json(data)
        manifest.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, "legacy UnClassic helper kit is retired"):
            p.probe(self.bundle, pin(raw))
        (self.bundle / "helper").unlink()
        target = self.install_workspace()
        (target / "pins").write_text(f"{pin(b'legacy')}  helper\n")
        with self.assertRaisesRegex(ValueError, "legacy UnClassic helper kit is retired"):
            p.check_installed(target)

    def test_rejects_grim_only_legacy_base_tar_on_export_probe_and_install(self):
        grim_blob = valid_wayvnc_base_tar(include_wayvnc=False)
        grim_digest = pin(grim_blob)
        grim_path = self.root / f"{grim_digest}.tar"
        grim_path.write_bytes(grim_blob)
        old_digest = self.digest
        old_path = self.root / f"{old_digest}.tar"
        old_path.unlink()
        for name in p.MANIFEST:
            old_ptr = self.root / f"approved-{name}-{old_digest}"
            (self.root / f"approved-{name}-{grim_digest}").write_text(old_ptr.read_text())
            old_ptr.unlink()
        packages.publish(self.root, {"galculator": "2-r1", "firefox": "1-r2"}, grim_digest)
        with self.assertRaisesRegex(ValueError, "wayvnc >= 0.9"):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertFalse(self.bundle.exists())

        # Restore wayvnc base to create valid bundle, then tamper bundle base.tar with grim-only tar.
        packages.publish(self.root, {"galculator": "2-r1", "firefox": "1-r2"}, old_digest)
        old_path.write_bytes(valid_wayvnc_base_tar(include_wayvnc=True))
        for name in p.MANIFEST:
            old_ptr = self.root / f"approved-{name}-{grim_digest}"
            (self.root / f"approved-{name}-{old_digest}").write_text(old_ptr.read_text())
        p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        manifest = self.bundle / "manifest.json"
        data = json.loads(manifest.read_bytes())
        data["files"]["packages/base.tar"] = dict(size=len(grim_blob), sha256=grim_digest)
        (self.bundle / "packages/base.tar").write_bytes(grim_blob)
        raw = p._json(data)
        manifest.write_bytes(raw)
        tampered_pin = pin(raw)
        with self.assertRaisesRegex(ValueError, "wayvnc >= 0.9"):
            p.probe(self.bundle, tampered_pin)
        with self.assertRaisesRegex(ValueError, "wayvnc >= 0.9"):
            p.install(self.bundle, self.fresh, tampered_pin)
        self.assertFalse(self.fresh.exists())

    def install_workspace(self):
        parent = self.base / "installer"
        parent.mkdir(mode=0o700)
        digest = p.export(self.kit, parent / "Media", pin(b"fresh Mac"))
        (parent / "install.sha256").write_text(digest + "\n")
        self.assertEqual(connection.manage(parent, "setup")["connection"], "enabled")
        return parent / "Workspace"

    def test_companion_keeps_per_mac_choices_without_workspace_disks(self):
        target = self.install_workspace()
        parent = target.parent
        registration = (target / "sheepstation.connection").read_bytes()
        with patch.object(workspace, "system_copy", side_effect=AssertionError):
            first = companion.install(parent)
            second = companion.install(parent)
        self.assertRegex(first, r"^[0-9a-f]{32}$")
        self.assertNotEqual(first, second)
        self.assertEqual(
            (target / "sheepstation.connection").read_bytes(), registration
        )
        self.assertFalse(any((parent / "Macs").rglob("*.dsk")))

        def args(token):
            build = parent / "Macs" / token
            return companion.runtime(parent, build, build / "state/.uc-packages")

        first_args = args(first)
        self.assertFalse(hasattr(first_args, "system"))
        self.assertEqual(first_args.center.slots, "WCT")
        first_args.center.path.write_bytes(b"0")
        self.assertEqual(args(first).center.slots, "T")
        self.assertEqual(args(second).center.slots, "WCT")
        # A local pins file must never authorize its own modified uc-mux.
        build = first_args.build
        pins = build / "pins"
        (build / "uc-mux").write_bytes(b"damage")
        pins.write_text(pins.read_text().replace(pin(b"uc-mux"), pin(b"damage")))
        with self.assertRaises(ValueError):
            args(first)

    def test_companion_refuses_alias_and_corrupt_media(self):
        parent = self.install_workspace().parent
        alias = parent / "Macs"
        alias.symlink_to(self.kit)
        with self.assertRaises(ValueError):
            companion.install(parent)
        alias.unlink()
        (parent / "Media/uc-mux").write_bytes(b"damage")
        with self.assertRaises(ValueError):
            companion.install(parent)
        self.assertFalse(list(alias.iterdir()))

    def test_unidentified_installation_cannot_claim_idle_or_detach(self):
        target = self.install_workspace()
        record = target / "sheepstation.connection"
        original = record.read_bytes()
        receipt = target.parent / "installed"
        prefix = workspace.receipt_prefix(target)
        stale = prefix + b"0" * 64
        self.assertNotEqual(receipt.read_bytes(), stale)
        receipt.unlink()
        (target.parent / "install.sha256").unlink()
        with workspace.directory(target / "state"):
            for data in (None, b"damaged", stale):
                if data:
                    receipt.write_bytes(data)
                for action in ("status", "setup", "open", "disable", "uninstall"):
                    status = connection.manage(target.parent, action)
                    self.assertFalse(status["ready"])
                    self.assertEqual(status["path"], str(target / "state"))
                    self.assertIsNone(status["busy"])
                    self.assertEqual(status["connection"], "unknown")
                    self.assertIn("Shut Down", status["problem"])
                    self.assertNotIn("featured", status)
                    self.assertEqual(record.read_bytes(), original)

    def test_featured_next_launch_snapshot(self):
        target = self.install_workspace()
        root = target / "state/.uc-packages"
        path = root / f"center-{self.digest}"
        self.assertNotIn("featured", connection.manage(target, "status"))
        self.assertEqual(connection.manage(target.parent, "status")["featured"], 3)
        self.assertFalse(path.exists())
        pending = root / f"next-{self.digest}"
        pending.write_bytes(b"A")
        with workspace.directory(target / "state"), workspace.directory(root):
            for mask in range(4):
                path.write_bytes(str(mask).encode())
                status = connection.manage(target.parent, "status")
                self.assertTrue(status["busy"])
                self.assertIs(type(status["featured"]), int)
                self.assertEqual(status["featured"], mask)
                self.assertEqual(pending.read_bytes(), b"A")
                self.assertEqual(path.read_bytes(), str(mask).encode())

    def test_bad_featured_selection_blocks_launch(self):
        target = self.install_workspace()
        path = target / "state/.uc-packages" / f"center-{self.digest}"
        with patch.object(connection, "submit") as submit:
            for data in (b"", b"4", b"private"):
                path.write_bytes(data)
                status = connection.manage(target.parent, "open")
                self.assertFalse(status["ready"])
                self.assertNotIn("featured", status)
                self.assertIn("Software Center selection", status["problem"])
                self.assertNotIn("private", status["problem"])
                self.assertEqual(path.read_bytes(), data)
            submit.assert_not_called()

    def test_linked_selection_cannot_block_disconnect_during_session(self):
        target = self.install_workspace()
        record = target / "state/.uc-packages" / f"center-{self.digest}"
        other = self.base / "other"
        other.write_bytes(b"2")
        record.symlink_to(other)
        with workspace.directory(target / "state"):
            for action, expected in (("disable", "disabled"), ("uninstall", "absent")):
                status = connection.manage(target.parent, action)
                self.assertEqual(status["connection"], expected)
                self.assertTrue(status["busy"])
                self.assertFalse(status["ready"])
                self.assertNotIn("featured", status)
                self.assertIn("Software Center selection", status["problem"])
        self.assertTrue(record.is_symlink())
        self.assertEqual(other.read_bytes(), b"2")
        self.assertFalse((target / "sheepstation.connection").exists())

    def test_featured_catalogue_replaced_during_read(self):
        import store

        target = self.install_workspace()
        original = store.Selection

        def change(root, apps, digest):
            selection = original(root, apps, digest)
            packages.publish(root, apps, pin(b"replacement"))
            return selection

        with patch.object(store, "Selection", change):
            status = connection.manage(target.parent, "status")
        self.assertFalse(status["ready"])
        self.assertNotIn("featured", status)
        self.assertIn("catalogue changed", status["problem"])

    def test_installed_status_dependencies(self):
        target = self.install_workspace()
        check = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import connection
assert connection.manage(Path(sys.argv[2]), "status")["featured"] == 3
forbidden = {"packages", "shared", "run", "trials", "alpine.stage", "wayland_bridge", "numpy"}
assert not forbidden & sys.modules.keys()
"""
        subprocess.run(
            [sys.executable, "-I", "-c", check, connection.HERE, target.parent],
            check=True,
            timeout=10,
        )

    def test_missing_launcher_preserves_busy_and_recovery_warning(self):
        target = self.install_workspace()
        state = target / "state"
        (target / "uc-mux").unlink()
        with workspace.directory(state):
            status = connection.manage(target.parent, "status")
            self.assertTrue(status["busy"])
            self.assertFalse(status["ready"])
            self.assertIn("Shut down", status["problem"])
            self.assertIn("workspace.dsk", status["problem"])
        root = state / ".uc-packages"
        (root / "workspace.in-use").touch()
        with workspace.directory(root):
            self.assertTrue(connection.manage(target.parent, "status")["busy"])
        status = connection.manage(target.parent, "status")
        self.assertFalse(status["ready"])
        self.assertIn("running Mac", status["problem"])
        self.assertNotIn("backup", status["problem"])

    def test_installed_symlink_and_optional_bash(self):
        self.approve("bash")
        target = self.install_workspace()
        root = target / "state/.uc-packages"
        archive = root / f"trial-bash-{pin(b'bash')}.tar"
        saved = archive.rename(self.base / "saved")
        self.assertFalse(connection.manage(target.parent, "status")["ready"])
        archive.symlink_to(saved)
        self.assertFalse(connection.manage(target.parent, "status")["ready"])
        archive.unlink()
        (root / f"approved-bash-{self.digest}").unlink()
        self.assertTrue(connection.manage(target.parent, "status")["ready"])
        helper = target / "uc-mux"
        helper.unlink()
        helper.symlink_to(self.kit / "uc-mux")
        self.assertFalse(connection.manage(target.parent, "status")["ready"])

    def test_settings_checks_installed_files_before_submission_and_admission(self):
        target = self.install_workspace()
        parent = target.parent
        root = target / "state/.uc-packages"
        record = target / "sheepstation.connection"
        generation = record.read_text().split()[-1]
        self.assertTrue(connection.admitted(target, generation))
        disk = root / "workspace.dsk"
        disk.write_bytes(b"edited!!!")
        with patch.object(connection, "submit") as submit:
            for path in (
                target / "uc-mux",
                target / "build/SoftwareCenter.bin",
                target / "build/UnclassicApp.bin",
                root / f"{self.digest}.tar",
                root / f"approved-mousepad-{self.digest}",
                root / f"trial-mousepad-{pin(b'mousepad')}.tar",
            ):
                with self.subTest(path=path):
                    saved = path.rename(self.base / "saved")
                    self.assertFalse(connection.manage(parent, "status")["ready"])
                    self.assertIn(
                        "launchers", connection.manage(parent, "open")["problem"]
                    )
                    self.assertFalse(connection.admitted(target, generation))
                    saved.rename(path)
                    self.assertTrue(connection.manage(parent, "status")["ready"])
            submit.assert_not_called()
            self.assertTrue(connection.admitted(target, generation))
            self.assertEqual(disk.read_bytes(), b"edited!!!")

    def test_missing_disk_blocks_publication(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        with (
            patch.object(p.workspace, "system_copy"),
            self.assertRaises(FileNotFoundError),
        ):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse((self.fresh / "kit.json").exists())

    def test_destination_must_be_separate(self):
        with self.assertRaises(ValueError):
            p.export(self.kit, self.state / "output", pin(b"fresh Mac"))
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        with self.assertRaises(ValueError):
            p.install(self.bundle, self.bundle / "new", digest)
        self.assertTrue(p.probe(self.bundle, digest))

    def test_refuse_extra_files_and_interrupted_install(self):
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        extra = self.bundle / "workspace.dsk"
        extra.touch()
        with self.assertRaises(ValueError):
            p.install(self.bundle, self.fresh, digest)
        extra.unlink()
        with (
            patch.object(p.workspace, "system_copy", side_effect=OSError),
            self.assertRaises(OSError),
        ):
            p.install(self.bundle, self.fresh, digest)
        self.assertFalse((self.fresh / "kit.json").exists())
        with self.assertRaises(FileExistsError):
            p.install(self.bundle, self.fresh, digest)

    def test_expanded_roundtrip_and_partial_refusal(self):
        self.approve("libreoffice-writer")
        with self.assertRaisesRegex(ValueError, "incomplete expanded"):
            p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.approve("gnome-2048")
        digest = p.export(self.kit, self.bundle, pin(b"fresh Mac"))
        self.assertEqual(
            set(json.loads((self.bundle / "manifest.json").read_bytes())["files"]),
            set(p.LIMITS) | set(p.EXPANDED_PACKAGES),
        )
        self.assertEqual(p.install(self.bundle, self.fresh, digest), self.fresh)
        _, args = workspace.prepared(self.fresh, self.fresh / "state")
        self.assertIn("--documents", args)
        self.assertIn("--expanded", args)
        status = connection.manage(self.fresh, "status")
        self.assertTrue(status["expanded"])

        # Partial expanded bundle must be rejected before installation.
        (self.bundle / "packages/gnome-2048.tar").unlink()
        manifest = self.bundle / "manifest.json"
        data = json.loads(manifest.read_bytes())
        del data["files"]["packages/gnome-2048.tar"]
        raw = p._json(data)
        manifest.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, "incomplete expanded"):
            p.install(self.bundle, self.base / "partial", pin(raw))

        # Removing both expanded approval pointers on an expanded kit must fail check_installed.
        for pointer in (self.fresh / "state/.uc-packages").glob("approved-libreoffice-writer-*"):
            pointer.unlink()
        for pointer in (self.fresh / "state/.uc-packages").glob("approved-gnome-2048-*"):
            pointer.unlink()
        with self.assertRaisesRegex(ValueError, "incomplete expanded"):
            p.check_installed(self.fresh)


if __name__ == "__main__":
    unittest.main()
