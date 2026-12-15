"""Offline checks for the Mousepad desktop discovery and MUX manifest profiles."""

from pathlib import Path
import sys
import tempfile
import unittest

if __package__:
    from . import profiles
else:  # check.sh also runs this suite from the worker directory.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import profiles


class Mousepad(unittest.TestCase):
    def test_mux_manifest_validation_and_staging_helpers(self):
        pkgs, exes = profiles.mux_stage_packages(("firefox", "geany", "ristretto"))
        self.assertEqual(pkgs, ("firefox", "geany", "ristretto", "tumbler"))
        self.assertEqual(
            exes,
            ("/usr/lib/firefox/firefox", "/usr/bin/geany", "/usr/bin/ristretto"),
        )
        for bad in ((), ("unknown-app",), ("firefox", "BadApp")):
            with self.assertRaises(ValueError):
                profiles.mux_stage_packages(bad)
        self.assertEqual(profiles.WAYVNC_DEFAULT_APPS, ("firefox", "geany"))
        self.assertEqual(profiles.MUX_MANIFEST["libreoffice-writer"].dependencies, ("libreoffice-gtk",))
        for app_id, spec in profiles.MUX_MANIFEST.items():
            self.assertRegex(app_id, r"^[a-z0-9][a-z0-9._-]{0,63}$")
            self.assertTrue(spec.executable.startswith("/usr/"))

    def test_desktop_discovery(self):
        from icons.test_icons import png, repo
        from mousepad.desktop import artwork

        name = "usr/share/applications/one.desktop"
        other = "usr/share/applications/two.desktop"
        good = (
            b"[Desktop Entry]\nType=Application\nName=Ristretto Image Viewer\n"
            b"Name[fr]=Visionneuse\nExec=ristretto %U\nIcon=org.sample.App\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "repo"
            images = {n: png(n) for n in (16, 32)}
            members = [
                (f"usr/share/icons/hicolor/{n}x{n}/apps/org.sample.App.png", data)
                for n, data in images.items()
            ]

            def read(entries, icons=members):
                digest = repo(archive, "ristretto", icons + entries)
                return artwork(archive, digest, "ristretto")

            # The first entry is for settings. Its Exec token also matches,
            # but visibility and the primary section determine the icon.
            hidden = (
                good.replace(b"Name=Ristretto Image Viewer", b"Name=Settings")
                + b"NoDisplay=true\n"
            )
            action = b"[Desktop Action Custom]\nExec=other\nIcon=bad\n"
            self.assertEqual(read([(other, hidden), (name, good + action)]), images)
            with self.assertRaises(ValueError):
                artwork(archive, "0" * 64, "ristretto")
            with self.assertRaises(ValueError):
                artwork(archive, profiles.hashlib.sha256(archive.read_bytes()).hexdigest(), "unknown")
            for bad in [
                hidden,
                good + b"Hidden=true\n",
                good + b"OnlyShowIn=Xfce;\n",
                good + b"NotShowIn=GNOME;\n",
                good + b"Terminal=true\n",
                good.replace(b"Application", b"Link"),
                good.replace(b"ristretto %U", b"ristretto-extra"),
                good.replace(b"ristretto %U", b"env ristretto"),
                good.replace(b"ristretto %U", b"ristretto --preferences"),
                good.replace(b"ristretto %U", b"ristretto %U ; other"),
                good + b"TryExec=other\n",
                good + b"DBusActivatable=true\n",
                good + b"Path=/tmp\n",
                good.replace(b"Ristretto Image Viewer", b"Ristretto Settings"),
                good.replace(b"org.sample.App", b"../../bad"),
                good.replace(b"org.sample.App", b"/tmp/icon"),
                good + b"Icon=duplicate\n",
                good + bytes(65536),
                None,
            ]:
                with (
                    self.subTest(entry=bad[:120] if bad else None),
                    self.assertRaises(ValueError),
                ):
                    read([(name, bad)])
            for second in (name, other):
                with self.assertRaises(ValueError):
                    read([(name, good), (second, good)])
            with self.assertRaises(ValueError):
                read([(name, good)], [(members[0][0], None), members[1]])

    def test_discover_combined_closure(self):
        import gzip
        from icons.test_icons import archive, png
        from mousepad.desktop import discover_all

        def apk(name, label, ident, size=32):
            desktop = f"[Desktop Entry]\nType=Application\nName={label}\nExec={name} %U\nIcon=sample\n"
            files = [
                ("usr/share/icons/hicolor/16x16/apps/sample.png", png(16)),
                ("usr/share/icons/hicolor/32x32/apps/sample.png", png(size)),
                (f"usr/share/applications/{ident}.desktop", desktop.encode()),
            ]
            return f"community/aarch64/{name}-1.0-r0.apk", gzip.compress(archive(files))

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"

            def scan(*entries):
                repo.write_bytes(archive(entries))
                return discover_all(repo, profiles.hashlib.sha256(repo.read_bytes()).hexdigest())

            mouse = apk("mousepad", "Mousepad", "org.xfce.mousepad")
            abi = apk("abiword", "AbiWord", "abiword")
            # An unrelated package cannot acquire an identity by bundling
            # the same desktop entry and icon as a reviewed program.
            other = ("community/aarch64/not-approved-1.0-r0.apk", mouse[1])
            self.assertEqual(scan(other), {})
            items = scan(abi, other, mouse)
            self.assertEqual(set(items), {"abiword", "mousepad"})
            self.assertEqual(items["mousepad"].desktop_id, "org.xfce.mousepad.desktop")
            self.assertEqual(items["abiword"].label, "AbiWord")
            self.assertEqual(items["abiword"].icon, "sample")
            self.assertEqual(set(items["abiword"].images), {16, 32})
            with self.assertRaises(ValueError):
                discover_all(repo, "0" * 64)
            for bad in (
                mouse,
                apk("abiword", "AbiWord", "org.xfce.mousepad"),
                apk("abiword", "AbiWord", "invalid id"),
                apk("abiword", "AbiWord", "abiword", 16),
                apk("abiword", "Mousepad", "abiword"),
                apk("gnumeric", "Gnumeric", "gnumeric"),
            ):
                with self.assertRaises(ValueError):
                    scan(mouse, bad)


if __name__ == "__main__":
    unittest.main()
