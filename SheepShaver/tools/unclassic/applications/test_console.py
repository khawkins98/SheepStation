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
            (root / "uc-mux").write_bytes(b"uc-mux")
            (root / "terminal").write_bytes(b"pty")
            (root / "build/Terminal.bin").write_bytes(template(b"UcSh"))
            (root / "build/UnclassicApp.bin").write_bytes(template(b"UcAp"))
            pins = {
                n: shared.digest(root / n)
                for n in ("uc-mux", "terminal", "build/Terminal.bin", "build/UnclassicApp.bin")
            }
            from test_store import _wayvnc_repo_bytes

            repo_tar = root / "repo.tar"
            repo_tar.write_bytes(_wayvnc_repo_bytes())
            repo_media = [repo_tar, shared.digest(repo_tar)]
            site_media = [root / "uc-mux", pins["uc-mux"]]
            args = SimpleNamespace(build=root, repo=repo_media, site=site_media)
            with (
                patch.object(shared, "build_pins", return_value=pins),
                patch("documents.mux_shortcuts_with_images", side_effect=lambda *a, **kw: ([], [])) as apps,
            ):
                for profile in ["WC", "WCT", "CT", "WT"]:
                    work = root / profile
                    work.mkdir()
                    result = shared.prepare(args, None, work, profile)
                    self.assertEqual(len(result), int("T" in profile))
                    expected_ids = tuple(
                        x for c, x in (("W", "firefox"), ("C", "galculator")) if c in profile
                    )
                    self.assertEqual(apps.call_args.args[4], expected_ids)
                    with tarfile.open(work / "assets/helper.tar") as tar:
                        self.assertEqual("terminal" in tar.getnames(), "T" in profile)
                        self.assertNotIn("notes", tar.getnames())
                        self.assertEqual(
                            tar.extractfile("profile").read(),
                            ("MUX" + ("T" if "T" in profile else "")).encode(),
                        )
                (root / "terminal").write_bytes(b"changed")
                for profile in ("WCT", "WCNT", "T", ""):
                    with self.assertRaises(ValueError):
                        shared.prepare(args, None, root, profile)


class ManagedConsoleTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir="/tmp")
        self.addCleanup(tmp.cleanup)
        self.path = str(Path(tmp.name) / "U")
        listener = socket.socket(socket.AF_UNIX)
        listener.bind(self.path)
        listener.listen(1)
        port, self.guest = socket.socketpair()
        self.guest.settimeout(2)
        self.addCleanup(self.guest.close)
        self.stop = threading.Event()
        self.menu = MenuClock()
        self.thread = threading.Thread(
            target=console.managed, args=(listener, port, self.stop, self.menu)
        )
        self.thread.start()
        self.addCleanup(self.thread.join, 3)
        self.addCleanup(self.stop.set)

    def connect(self):
        mac = socket.socket(socket.AF_UNIX)
        self.addCleanup(mac.close)
        mac.settimeout(2)
        mac.connect(self.path)
        return mac

    def expect(self, data):
        self.assertEqual(self.guest.recv(len(data), socket.MSG_WAITALL), data)

    def quiet(self):
        import select

        self.assertFalse(select.select([self.guest], [], [], 0.05)[0])

    def retired(self):
        self.thread.join(2)
        self.assertFalse(self.thread.is_alive())
        self.assertEqual(self.guest.recv(1), b"")

    def test_partial_output_then_reopen(self):
        first = self.connect()
        self.expect(b"GO 1\n")
        first.sendall(b"\xfeA")
        self.expect(b"\x01A")
        self.guest.sendall(b"\x08a")
        self.assertEqual(first.recv(1), b"a")
        first.sendall(console.DETACH)
        first.close()
        self.expect(b"\0")
        second = self.connect()
        # A fake marker inside the remaining seven output bytes cannot
        # authorize a new GO. The real END can itself be fragmented.
        self.guest.sendall(b"\0END 1\n\0EN")
        self.quiet()
        self.guest.sendall(b"D 1\n")
        self.expect(b"GO 2\n")
        self.assertFalse(self.menu.until)
        self.guest.sendall(b"\x01B")
        self.assertEqual(second.recv(1), b"B")
        second.sendall(console.DETACH)
        self.expect(b"\0")
        self.guest.sendall(b"\0END 2\n")

    def test_exit_requires_later_quit(self):
        first = self.connect()
        self.expect(b"GO 1\n")
        self.guest.sendall(b"\x01a\0")
        self.assertEqual(first.recv(1), b"a")
        self.assertEqual(first.recv(1), b"")
        self.expect(b"\0")
        self.guest.sendall(b"END 1\n")
        second = self.connect()
        self.quiet()
        first.sendall(b"ignored" + console.DETACH)
        self.expect(b"GO 2\n")
        second.sendall(console.DETACH)
        self.expect(b"\0")
        self.guest.sendall(b"\0END 2\n")

    def test_missing_detach_retires(self):
        mac = self.connect()
        self.expect(b"GO 1\n")
        mac.close()
        self.expect(b"\0")
        self.retired()

    def test_wrong_generation_retires(self):
        mac = self.connect()
        self.expect(b"GO 1\n")
        mac.sendall(console.DETACH)
        self.expect(b"\0")
        self.guest.sendall(b"\0END 2\n")
        self.retired()

    def test_trailing_output_retires(self):
        mac = self.connect()
        self.expect(b"GO 1\n")
        mac.sendall(console.DETACH)
        self.expect(b"\0")
        self.guest.sendall(b"\0END 1\nextra")
        self.retired()
