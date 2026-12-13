import socket
import tempfile
import threading
import unittest
from pathlib import Path

import console
from tracking import MenuClock
from icons.terminal import shortcut
from icons.test_icons import template, read_resources
import hashlib


class ConsoleTest(unittest.TestCase):
    def test_isolated_icon(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            src = root / "base"
            data = template(b"UcSh")
            src.write_bytes(data)
            with self.assertRaises(ValueError):
                shortcut(root, src, "a" * 64)
            result = shortcut(root, src, hashlib.sha256(data).hexdigest()).read_bytes()
            self.assertEqual(result[69:73], b"UcSh")
            self.assertIn((b"ICN#", 128), read_resources(result))
            self.assertEqual(result[128:256], data[128:256])

    def test_reserved_markers(self):
        with socket.socket() as dummy:
            with self.assertRaises(ValueError):
                console.forward(dummy, b"abc\x80", MenuClock())

    def test_session(self):
        with tempfile.TemporaryDirectory() as folder:
            path = str(Path(folder) / "T")
            listener = socket.socket(socket.AF_UNIX)
            listener.bind(path)
            listener.listen(1)
            port, guest = socket.socketpair()
            stop = threading.Event()
            menu = MenuClock()
            thread = threading.Thread(
                target=console.relay, args=(listener, port, stop, menu)
            )
            thread.start()
            self.addCleanup(thread.join, 3)
            self.addCleanup(stop.set)
            with guest, socket.socket(socket.AF_UNIX) as mac:
                guest.settimeout(2)
                mac.settimeout(2)
                mac.connect(path)
                self.assertEqual(guest.recv(3, socket.MSG_WAITALL), b"GO\n")
                mac.sendall(b"\xfeA\xff")
                self.assertEqual(guest.recv(2, socket.MSG_WAITALL), b"\x01A")
                guest.sendall(b"\x03a")
                self.assertEqual(mac.recv(1), b"a")
                guest.sendall(b"bc\x02xy\x00")
                self.assertEqual(mac.recv(4, socket.MSG_WAITALL), b"bcxy")
                self.assertEqual(mac.recv(1), b"")
                self.assertEqual(guest.recv(1), b"\x00")
                thread.join(2)
                self.assertFalse(thread.is_alive())
                self.assertFalse(menu.until)

    def test_explicit_shell_media(self):
        import shared
        import tarfile
        from types import SimpleNamespace
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "build").mkdir()
            (root / "helper").write_bytes(b"helper")
            (root / "terminal").write_bytes(b"pty")
            (root / "build/Terminal.bin").write_bytes(template(b"UcSh"))
            pins = {
                n: shared.digest(root / n)
                for n in ("helper", "terminal", "build/Terminal.bin")
            }
            media = [root / "helper", pins["helper"]]
            args = SimpleNamespace(build=root, repo=media, site=media)
            with (
                patch.object(shared, "build_pins", return_value=pins),
                patch.object(shared, "shortcuts", side_effect=lambda *a: []) as apps,
            ):
                for profile in ["WC", "WCT", "CT", "WT"]:
                    work = root / profile
                    work.mkdir()
                    result = shared.prepare(args, None, work, profile)
                    self.assertEqual(len(result), int("T" in profile))
                    self.assertEqual(apps.call_args.args[3], profile.removesuffix("T"))
                    with tarfile.open(work / "assets/helper.tar") as tar:
                        self.assertEqual("terminal" in tar.getnames(), "T" in profile)
                        self.assertNotIn("notes", tar.getnames())
                        self.assertEqual(
                            tar.extractfile("profile").read(), profile.encode()
                        )
                (root / "terminal").write_bytes(b"changed")
                for profile in ("WCT", "WCNT", "T", ""):
                    with self.assertRaises(ValueError):
                        shared.prepare(args, None, root, profile)
