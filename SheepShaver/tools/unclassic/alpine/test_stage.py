"""Offline checks for the host boundary. No boot or network required."""
import gzip
from pathlib import Path
import tempfile
from types import SimpleNamespace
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

    def test_wayland_profiles(self):
        for browser, app, other in ((False, "galculator", "firefox"),
                                    (True, "firefox", "galculator")):
            resolve, install, verify = stage.commands(browser)
            self.assertEqual(resolve.replace(" --simulate", ""), install)
            self.assertIn("apk --no-network", install)
            self.assertIn(f"sway grim wtype wlrctl {app} font-dejavu xkeyboard-config", install)
            self.assertTrue(verify.startswith(install + " && apk verify "))
            self.assertIn(app, verify.partition("which ")[2].split())
            self.assertNotIn(other, verify)

    def test_companion_profiles(self):
        resolve, install, verify = stage.commands(False, applications=True)
        self.assertEqual(resolve.replace(" --simulate", ""), install)
        for pkg in ("sway", "wayvnc", "neatvnc", "aml", "firefox", "galculator", "dbus"):
            self.assertIn(pkg, install)
        self.assertIn("wayvnc --version", verify)
        with self.assertRaises(ValueError):
            stage.commands(True, applications=True)

        resolve_mp, install_mp, verify_mp = stage.commands(False, mousepad=True)
        self.assertEqual(resolve_mp.replace(" --simulate", ""), install_mp)
        self.assertIn("wlrctl mousepad font-dejavu", install_mp)
        self.assertIn("grim mousepad jq", verify_mp)
        with self.assertRaises(ValueError):
            stage.commands(True, mousepad=True)

    def test_fixed_trials(self):
        for name, (packages, path) in stage.TRIALS.items():
            resolve, install, verify = stage.commands(False, trial=name)
            self.assertEqual(resolve.replace(" --simulate", ""), install)
            self.assertTrue(install.endswith(" " + packages))
            self.assertIn("apk verify", verify)
            self.assertTrue(verify.endswith("test -x " + path))
            with self.assertRaises(ValueError):
                stage.commands(True, trial=name)
        with self.assertRaises(ValueError):
            stage.commands(False, trial="gnome-2048 --help")

    def test_wayvnc_profile_and_versions(self):
        resolve, install, verify = stage.commands(False, wayvnc=True)
        self.assertEqual(resolve.replace(" --simulate", ""), install)
        for pkg in ("sway", "wayvnc", "neatvnc", "aml", "firefox", "geany", "dbus"):
            self.assertIn(pkg, install)
        self.assertIn("apk verify", verify)
        self.assertIn("wayvnc --version", verify)
        with self.assertRaises(ValueError):
            stage.commands(True, wayvnc=True)

        resolve_sub, install_sub, verify_sub = stage.commands(
            False, wayvnc=True, wayvnc_apps=("ristretto", "galculator")
        )
        self.assertIn("tumbler", install_sub)
        self.assertIn("test -x /usr/bin/ristretto", verify_sub)
        self.assertIn("test -x /usr/bin/galculator", verify_sub)
        with self.assertRaises(ValueError):
            stage.commands(False, wayvnc=True, wayvnc_apps=("unknown-app",))

        path = self.root / stage.INDEXES[1]
        for wayvnc_ver, neatvnc_ver, ok in (
            (b"0.10.2-r0", b"1.0.4-r0", True),
            (b"0.9.0-r0", b"0.9.1-r0", True),
            (b"0.8.0-r0", b"1.0.4-r0", False),
            (b"0.10.2-r0", b"0.8.0-r0", False),
        ):
            data = (
                f"\nP:wayvnc\nV:{wayvnc_ver.decode()}\nA:aarch64\nS:100\n"
                f"\nP:neatvnc\nV:{neatvnc_ver.decode()}\nA:aarch64\nS:100\n"
                f"\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:100\n"
            ).encode()
            path.write_bytes(gzip.compress(data))
            reply = (
                b"(1/3) Installing wayvnc (" + wayvnc_ver + b")\n"
                b"(2/3) Installing neatvnc (" + neatvnc_ver + b")\n"
                b"(3/3) Installing aml (1.0.0-r0)\n"
            )
            if ok:
                plan = stage.select_packages(self.root, reply, wayvnc=True)
                self.assertEqual(len(plan), 3)
            else:
                with self.assertRaises(ValueError):
                    stage.select_packages(self.root, reply, wayvnc=True)

    def test_writer_limit_is_separate(self):
        path = self.root / stage.INDEXES[0]
        path.write_bytes(gzip.compress(
            b"\nP:app\nV:1-r1\nA:aarch64\nS:160000000\n"
            b"\nP:bin\nV:1-r1\nA:aarch64\nS:160000000\n"))
        reply = b"(1/2) Installing app (1-r1)\n(2/2) Installing bin (1-r1)\n"
        with self.assertRaises(ValueError):
            stage.select_packages(self.root, reply)
        self.assertEqual(len(stage.select_packages(self.root, reply, writer=True)), 2)
        path.write_bytes(gzip.compress(gzip.decompress(path.read_bytes()).replace(
            b"160000000", b"250000000")))
        with self.assertRaises(ValueError):
            stage.select_packages(self.root, reply, writer=True)

    def test_browser_memory_is_opt_in(self):
        for browser, memory in ((False, "2048M"), (True, "4096M")):
            args = SimpleNamespace(boot=None, live=None, browser=browser, applications=False)
            with patch.object(stage.run, "linux_args", return_value=["-m", "512M"]), \
                    patch.object(stage.sp, "Popen", side_effect=OSError) as launch:
                with self.assertRaises(OSError):
                    stage.session(args, self.root / stage.INDEXES[0], "", stage.run.Cancellation())
            cmd = launch.call_args.args[0]
            self.assertEqual(cmd[cmd.index("-m") + 1], memory)
            self.assertIn("readonly=on", cmd[cmd.index("-drive") + 1])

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
