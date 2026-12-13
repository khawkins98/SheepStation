"""Lifecycle tests use only synthetic files, never a guest or user library."""

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import connection as c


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
        with c.directory(self.state):
            self.assertTrue(self.act("open")["busy"])
            self.assertTrue(self.act("disable")["busy"])
        self.act("enable")
        marker = self.root / "workspace.in-use"
        marker.touch()
        with c.directory(self.root):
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
