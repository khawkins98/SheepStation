"""Lifecycle tests use only synthetic files, never a guest or user library."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import connection as c
import workspace


class Connection(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.kit = Path(tmp.name).resolve()
        self.state = self.kit / "state"
        self.root = self.state / ".uc-packages"
        self.state.mkdir(mode=0o700)
        self.root.mkdir(mode=0o700)
        self.disk = self.root / "workspace.dsk"
        self.disk.write_bytes(b"documents")
        self.disk.chmod(0o600)
        (self.kit / "system").write_bytes(b"original!")
        for file in (
            "boot/vmlinuz-virt",
            "boot/initramfs-virt",
            "live",
            "site",
            "pins",
            "trials/pins",
            "state/.uc-packages/active.json",
        ):
            path = self.kit / file
            path.parent.mkdir(exist_ok=True)
            path.touch()
        config = {k: str(self.kit / k) for k in ("boot", "live", "system", "site")}
        (self.kit / "kit.json").write_text(json.dumps(dict(config, sha256="b" * 64)))
        start = patch.object(c, "submit")
        self.submit = start.start()
        self.addCleanup(start.stop)

    def act(self, action="status"):
        return c.manage(self.kit, action)

    def test_status_imports_only_setup_tools(self):
        # Other tests import the launchers. Use a fresh -I interpreter as
        # Settings does, so a warm module cache cannot mask a dependency.
        parent = self.kit / "installer"
        parent.mkdir(mode=0o700)
        (parent / "install.sha256").write_text("a" * 64)
        # A regular package later on sys.path wins over a namespace
        # directory, even when the checkout is searched first.
        shadow = parent / "mousepad"
        shadow.mkdir()
        (shadow / "__init__.py").touch()
        check = """
import sys
from pathlib import Path
sys.path[:0] = [sys.argv[1], sys.argv[3]]
import provision
assert 'connection' not in sys.modules
import connection
from mousepad import profiles
assert Path(profiles.__file__).resolve() == connection.HERE / "mousepad/profiles.py"
assert connection.manage(Path(sys.argv[2]), 'status')['ready']
# Missing Media still exercises the setup probe.
assert not connection.manage(Path(sys.argv[3]), 'status')['ready']
forbidden = {'packages', 'shared', 'run', 'alpine.stage', 'wayland_bridge', 'numpy'}
unexpected = forbidden & sys.modules.keys()
assert not unexpected, unexpected
"""
        subprocess.run(
            [sys.executable, "-I", "-c", check, c.HERE, self.kit, parent],
            check=True,
            timeout=10,
        )

    def test_candidate_identity_matches_published_without_changing_files(self):
        config = self.kit / "kit.json"
        expected = workspace.prepared(self.kit, self.state)
        config.rename(self.kit / "candidate")
        self.assertEqual(
            workspace.prepared(
                self.kit, self.state, raw=(self.kit / "candidate").read_bytes()
            ),
            expected,
        )
        self.assertFalse(config.exists())
        with self.assertRaises(FileNotFoundError):
            workspace.prepared(self.kit, self.state)

    def test_kit_switch_requires_reconnect(self):
        config = self.kit / "kit.json"
        previous = json.loads(config.read_bytes())
        self.act("setup")
        config.write_text(json.dumps(dict(previous, documents=True)))
        self.assertFalse(self.act("open")["ready"])
        self.submit.assert_not_called()
        self.act("uninstall")
        self.act("setup")
        self.act("open")
        self.assertIn("--documents", self.submit.call_args.args[2])
        config.write_text(json.dumps(dict(previous, documents=1)))
        self.assertFalse(self.act()["ready"])

    def test_connection_lifetime(self):
        files = set(self.kit.rglob("*"))
        self.assertEqual(self.act()["connection"], "absent")
        self.assertEqual(files, set(self.kit.rglob("*")))
        with self.assertRaises(ValueError):
            self.act("open")
        self.assertEqual(self.act("setup")["connection"], "enabled")
        self.assertTrue(self.act("open")["busy"])
        args = self.submit.call_args.args[2]
        self.assertEqual(args[-1], "workspace")
        generation = args[-2]
        self.assertTrue(c.admitted(self.kit, generation))
        self.assertEqual(self.act("disable")["connection"], "disabled")
        self.assertFalse(c.admitted(self.kit, generation))
        with self.assertRaises(ValueError):
            self.act("open")
        self.assertEqual(self.act("enable")["connection"], "enabled")
        self.assertFalse(c.admitted(self.kit, generation))
        self.assertEqual(self.act("uninstall")["connection"], "absent")
        self.assertFalse(c.admitted(self.kit, generation))
        self.assertEqual(files, set(self.kit.rglob("*")))
        self.assertEqual(self.disk.read_bytes(), b"documents")
        self.submit.assert_called_once()

    def test_lease_wait_and_crash(self):
        self.act("setup")
        with workspace.directory(self.state):
            self.assertTrue(self.act("open")["busy"])
            self.assertTrue(self.act("disable")["busy"])
        self.act("enable")
        marker = self.root / "workspace.in-use"
        marker.touch()
        with workspace.directory(self.root):
            self.assertTrue(self.act()["busy"])
        self.assertFalse(self.act("open")["ready"])
        self.assertTrue(marker.exists())
        self.submit.assert_not_called()

    def test_replaced_disk(self):
        self.act("setup")
        self.disk.rename(self.root / "saved")
        self.assertFalse(self.act("open")["ready"])
        self.assertFalse(self.disk.exists())
        self.disk.write_bytes(b"different")
        self.disk.chmod(0o600)
        self.assertFalse(self.act("open")["ready"])
        self.submit.assert_not_called()
        self.assertEqual(self.act("uninstall")["connection"], "absent")
        self.assertTrue(self.act("setup")["ready"])

    def test_failed_attempt_can_retry(self):
        self.act("setup")
        record = (self.kit / "sheepstation.connection").read_bytes()
        (self.kit / "launch.pending").write_bytes(record.split()[-1])
        self.assertTrue(self.act()["problem"])
        self.assertIsNone(self.act("uninstall")["problem"])
        self.assertIsNone(self.act("setup")["problem"])
        self.assertIsNone(self.act()["problem"])
        self.assertTrue(self.act("open")["busy"])
        self.submit.assert_called_once()

    def test_unavailable_media(self):
        self.act("setup")
        (self.kit / "kit.json").unlink()
        self.assertFalse(self.act("disable")["ready"])
        self.assertEqual(self.act("uninstall")["connection"], "absent")
        self.assertFalse(self.act("setup")["ready"])
        self.assertEqual(self.act()["connection"], "absent")
        self.assertEqual(self.disk.read_bytes(), b"documents")

    def test_explicit_offline_install_does_not_replace_lost_state(self):
        import shutil
        from unittest.mock import Mock

        host = self.kit / "Installer"
        host.mkdir(mode=0o700)
        (host / "install.sha256").write_text("a" * 64)
        dest = host / "Workspace"

        def install(source, target, pin):
            self.assertEqual(source, host / "Media")
            self.assertEqual(pin, "a" * 64)
            self.assertEqual(target, dest)
            target.mkdir(mode=0o700)
            for name in ("kit.json", "pins", "trials", "state"):
                src = self.kit / name
                (shutil.copytree if src.is_dir() else shutil.copyfile)(
                    src, target / name
                )

        builder = Mock()
        builder.probe.return_value = True
        builder.install.side_effect = install
        with patch.dict("sys.modules", provision=builder):
            for action in ("status", "open", "enable", "uninstall"):
                self.assertTrue(c.manage(host, action)["install"])
                self.assertFalse(dest.exists())
            self.assertEqual(c.manage(host, "setup")["connection"], "enabled")
            generation = (dest / "sheepstation.connection").read_text().split()[-1]
            self.assertTrue(c.admitted(dest, generation))
            receipt = host / "installed"
            receipt.rename(host / "backup")
            self.assertFalse(c.admitted(dest, generation))
            (host / "backup").rename(receipt)
            (host / "install.sha256").unlink()
            self.assertEqual(c.manage(host, "uninstall")["connection"], "absent")
            self.assertEqual(c.manage(host, "setup")["connection"], "enabled")
            disk = dest / "state/.uc-packages/workspace.dsk"
            disk.rename(dest / "real")
            shutil.copyfile(dest / "real", disk)
            disk.chmod(0o600)
            self.assertEqual(c.manage(host, "disable")["connection"], "disabled")
            self.assertEqual(c.manage(host, "uninstall")["connection"], "absent")
            self.assertFalse(c.manage(host, "setup")["ready"])
            disk.unlink()
            (dest / "real").rename(disk)
            dest.rename(host / "Moved")
            self.assertFalse(c.manage(host, "setup")["ready"])
            self.assertFalse(dest.exists())
            self.assertEqual(
                (host / "Moved/state/.uc-packages/workspace.dsk").read_bytes(),
                b"documents",
            )
            builder.install.assert_called_once()
            self.submit.assert_not_called()
