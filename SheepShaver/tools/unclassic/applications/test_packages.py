"""Private library transactions, without booting guests or downloading packages."""

import base64
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import packages as p

PLAN = ["community/aarch64/firefox-161.0-r0.apk"]
ENTRY = b"""[Desktop Entry]
Name=Firefox
Type=Application
Exec=/usr/lib/firefox/firefox %u
Icon=firefox
Terminal=false
"""
OWNER = b"/usr/share/applications/firefox.desktop is owned by firefox-161.0-r0"


def reply(data=ENTRY):
    return OWNER + b"\nUC-BEGIN-firefox\n" + base64.encodebytes(data) + b"UC-DONE\n"


class Packages(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / "pins").write_text("")
        self.args = SimpleNamespace(names=["firefox"], build=self.root)

    def test_identity(self):
        data = ENTRY + b"[Desktop Action new-window]\nExec=ignored\n"
        self.assertEqual(p.receipt("firefox", PLAN, reply(data)), "161.0-r0")
        for bad in (
            reply() * 2,
            reply().replace(OWNER, b""),
            reply().replace(b"161", b"160"),
            reply(ENTRY.replace(b"%u", b"%u --execute")),
            reply(ENTRY + b"NoDisplay=true\n"),
            reply(ENTRY + b"TryExec=other\n"),
            reply(ENTRY.replace(b"false", b"true")),
        ):
            with self.assertRaises(ValueError):
                p.receipt("firefox", PLAN, bad)
        with self.assertRaises(ValueError):
            p.receipt("firefox", PLAN * 2, reply())

    def test_old_build(self):
        with self.assertRaisesRegex(SystemExit, "applications/build.sh"):
            p.shared.shortcuts(self.root, self.root, [], "W", {})

    def test_select(self):
        self.assertEqual(list(p.selected({"galculator", "firefox"})), ["W", "C"])
        self.assertEqual(list(p.selected({"galculator"})), ["C"])
        self.assertTrue(p.shared.same_boot([(1, 2, "id")], 1))
        self.assertFalse(p.shared.same_boot([(1, 2, "id"), (1, 3, "id")], 2))

    def test_busy_library(self):
        with p.catalog._locked(self.root, packages=True):
            with (
                self.assertRaises(SystemExit),
                p.catalog._locked(self.root, write=True, packages=True),
            ):
                self.fail("writer admitted during use")

    def stage(self, args, work, cancel, *, desktop_receipt):
        from test_store import _wayvnc_repo_bytes

        self.assertTrue(desktop_receipt and args.browser and not args.applications)
        blob = _wayvnc_repo_bytes()
        args.out.write_bytes(blob)
        return p.shared.digest(args.out), PLAN, reply()

    def test_transaction(self):
        from test_store import _wayvnc_repo_bytes

        blob = _wayvnc_repo_bytes()
        cancel = SimpleNamespace(signum=0)
        with (
            patch.object(p.stage, "stage", self.stage),
            patch.object(p.shared, "shortcuts") as icons,
        ):
            old = {"firefox": "150-r0"}
            p.publish(self.root, old, "b" * 64)
            with self.assertRaises(SystemExit):
                p.install(self.args, self.root, old, cancel)
            icons.side_effect = ValueError
            with self.assertRaises(ValueError):
                p.install(self.args, self.root, {}, cancel)
            self.assertEqual(p.current(self.root), (old, "b" * 64))
            icons.side_effect = None
            apps = p.install(self.args, self.root, {}, cancel)
            digest = p.shared.digest(self.root / (p.current(self.root)[1] + ".tar"))
            self.assertEqual(p.current(self.root), (apps, digest))
            self.assertEqual((self.root / (digest + ".tar")).read_bytes(), blob)

    def test_untrusted_catalogue(self):
        for apps, digest in (
            ({"extra": "1-r1"}, "a" * 64),
            ({"firefox": "1-r1"}, "../other"),
        ):
            p.publish(self.root, apps, digest)
            with self.assertRaises(ValueError):
                p.current(self.root)

    def test_remove_preserves_other_slot(self):
        from test_store import _wayvnc_repo_bytes

        blob = _wayvnc_repo_bytes()
        apps = {"firefox": "161.0-r0", "galculator": "2.1.4-r5"}
        with p.catalog._locked(self.root, packages=True, write=True) as root:
            repo = root / "tmp.tar"
            repo.write_bytes(blob)
            digest = p.shared.digest(repo)
            repo.rename(root / f"{digest}.tar")
            p.publish(root, apps, digest)
        cmd = ["packages.py", "--state", str(self.root)]
        with patch("sys.argv", cmd + ["remove", "firefox"]):
            p.main()
        with (
            patch(
                "sys.argv",
                cmd
                + [
                    "--build",
                    "build",
                    "--live",
                    "live",
                    "--boot",
                    "boot",
                    "--site",
                    "site",
                    "pin",
                    "--system",
                    "system",
                    "open",
                ],
            ),
            patch.object(p.run, "admission"),
            patch.object(p.shared, "launch") as launch,
        ):
            p.main()
            self.assertEqual(launch.call_args.args[2], "C")

    def test_repair(self):
        with p.catalog._locked(self.root, packages=True, write=True) as root:
            p.publish(root, {"firefox": "161.0-r0"}, "a" * 64)
        cmd = [
            "packages.py",
            "--state",
            str(self.root),
            "--boot",
            "boot",
            "--live",
            "live",
            "--build",
            "build",
            "install",
            "firefox",
        ]
        with (
            patch("sys.argv", cmd),
            patch.object(p.run, "admission"),
            patch.object(p, "install", return_value={}) as repair,
        ):
            p.main()
            repair.assert_called_once()
            repair.reset_mock()
            archive = root / ("a" * 64 + ".tar")
            archive.write_bytes(b"fixture")
            p.main()
            repair.assert_called_once()
            repair.reset_mock()
            digest = p.shared.digest(archive)
            renamed = root / (digest + ".tar")
            archive.rename(renamed)
            p.publish(root, {"firefox": "161.0-r0"}, digest)
            # Legacy non-wayvnc archive matching hash must still trigger restaging/repair.
            p.main()
            repair.assert_called_once()
            repair.reset_mock()
            renamed.unlink()
            from test_store import _wayvnc_repo_bytes
            good = root / "good.tar"
            good.write_bytes(_wayvnc_repo_bytes())
            good_digest = p.shared.digest(good)
            good.rename(root / (good_digest + ".tar"))
            p.publish(root, {"firefox": "161.0-r0"}, good_digest)
            p.main()
            repair.assert_not_called()

    def test_prefs_cli(self):
        import app_prefs

        cmd = ["packages.py", "--state", str(self.root), "prefs"]
        with patch("sys.argv", cmd + ["set", "galculator", "show_menu_bar", "true"]):
            p.main()
        self.assertTrue(app_prefs.load(self.root / ".uc-packages")["galculator"]["show_menu_bar"])
        with patch("sys.argv", cmd + ["reset", "--app", "galculator"]):
            p.main()
        self.assertFalse(app_prefs.load(self.root / ".uc-packages")["galculator"]["show_menu_bar"])
