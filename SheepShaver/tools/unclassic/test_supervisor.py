"""Host-only framing and cancellation checks. No guest media required."""
import contextlib
from pathlib import Path
import socket
import tempfile
import threading
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

import wayland_bridge
import run


class GalleryTest(unittest.TestCase):
    def test_only_the_two_window_words_change(self):
        image = bytearray(4096)
        for b in (1024, 3072):
            image[b:b + 2] = b"BD"
        raw = bytes(image)
        apps = run.hfs.FolderRec(2, "Linux Applications", 513)
        with patch.object(run.hfs, "HfsVolume") as reader:
            volume = reader.return_value
            volume.volname, volume.next_cnid = "Gallery", 514
            volume.catalog_records.return_value = ([], [apps])
            expected = image.copy()
            for b in (1024, 3072):
                expected[b + 100:b + 104] = bytes([0, 0, 2, 1])
            self.assertEqual(run.gallery_window(raw), expected)
            for offset in (1024, 1024 + 92, 3072 + 100, 3072):
                altered = image.copy()
                altered[offset] = 1
                self.assertEqual(run.gallery_window(bytes(altered)), altered)
            volume.volname = "Other"
            self.assertEqual(run.gallery_window(raw), raw)
            volume.volname = "Gallery"
            for folders in ([], [apps, apps], [run.hfs.FolderRec(3, apps.name, 513)],
                            [run.hfs.FolderRec(2, apps.name, 15)],
                            [run.hfs.FolderRec(2, apps.name, volume.next_cnid)]):
                volume.catalog_records.return_value = ([], folders)
                self.assertEqual(run.gallery_window(raw), raw)
            volume.catalog_records.side_effect = run.hfs.HfsError("bad tree")
            self.assertEqual(run.gallery_window(raw), raw)


class SupervisorTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.work = Path(stack.enter_context(tempfile.TemporaryDirectory(dir="/tmp")))
        self.cancel = run.Cancellation()
        self.mac = SimpleNamespace(poll=lambda: None)
        self.linux = SimpleNamespace(poll=lambda: None)
        self.input, self.linux.stdin = socket.socketpair()
        self.output, self.linux.stdout = socket.socketpair()
        self.client = socket.socket(socket.AF_UNIX)
        self.listener = socket.socket(socket.AF_UNIX)
        for endpoint in (self.input, self.output, self.linux.stdin, self.linux.stdout,
                         self.client, self.listener):
            stack.enter_context(endpoint)
        for endpoint in (self.input, self.output, self.client):
            endpoint.settimeout(3)
        path = str(self.work / "bridge")
        self.listener.bind(path)
        self.listener.listen(1)
        self.client.connect(path)

    def test_drain_outlives_closed_stderr(self):
        mac = Mock(pid=123)
        mac.poll.return_value = 0
        with patch.object(run.os, "killpg", side_effect=[None, ProcessLookupError]) as probe, \
                patch.object(run.time, "monotonic", side_effect=[0, 11]), \
                patch.object(run.time, "sleep"), \
                patch.object(run.sys, "stderr") as err:
            err.write.side_effect = BrokenPipeError()
            run.drain_mac(mac)
            err.write.assert_called()
            self.assertEqual(probe.call_count, 2)

    def test_wayland_identity(self):
        for browser in (True, False):
            for web_helper in (True, False):
                linux = Mock()
                marker = b"\nUW READY WEB\n" if web_helper else b"\nUW READY\n"
                prompts = [b"localhost login: ", b"localhost:~# ", marker[:-2], marker[-2:]]
                with self.subTest(browser=browser, web_helper=web_helper), \
                        patch("wayland_bridge.select.select", return_value=([1], [], [])), \
                        patch("wayland_bridge.os.read", side_effect=prompts):
                    if browser == web_helper:
                        wayland_bridge.bootstrap(linux, self.cancel, browser)
                    else:
                        with self.assertRaisesRegex(RuntimeError, "does not match"):
                            wayland_bridge.bootstrap(linux, self.cancel, browser)

    @contextlib.contextmanager
    def relay(self, **kw):
        errors = []

        def start():
            try:
                run.relay(self.mac, self.linux, self.listener, cancel=self.cancel, **kw)
            except Exception as error:
                errors.append(error)

        worker = threading.Thread(target=start, daemon=True)
        worker.start()
        try:
            yield
        finally:
            self.cancel.request(15, None)
            worker.join(timeout=3)
            self.assertFalse(worker.is_alive())
            if errors:
                raise errors[0]

    def read_exact(self, endpoint, size):
        received = bytearray()
        while len(received) < size:
            part = endpoint.recv(size - len(received))
            self.assertTrue(part)
            received.extend(part)
        return received

    def test_terminal_binary_and_burst(self):
        with self.relay(terminal=True):
            burst = bytes(range(256)) * 49
            self.output.sendall(burst)
            self.assertEqual(self.read_exact(self.client, len(burst)), burst)
            self.client.sendall(b"\x00\x1b[A")
            self.assertEqual(self.input.recv(10), b"\x00\x1b[A")

    def test_graphics_filter(self):
        with self.relay(terminal=False):
            header = b"UC 2 17 1 0 STEP:Advance Orbit "
            frame = header + b"a" * 8192 + b"\n"
            self.output.sendall(b"boot\r\nUW READY\n" + header + b"1234\n" + frame[:40])
            self.output.sendall(frame[40:])
            self.assertEqual(self.read_exact(self.client, len(frame)), frame)

    def test_calculator(self):
        with self.relay(terminal=False, wayland=self.work):
            self.client.sendall(b"UW CLI")
            self.client.sendall(b"CK 511 383\n")
            self.assertEqual(self.read_exact(self.input, 17), b"UW CLICK 511 383\n")
            frame = b"UW 7 " + b"0f" * 24576 + b"\n"
            self.output.sendall(b"extra startup noise\n" + frame)
            self.assertEqual(self.read_exact(self.client, len(frame)), frame)

    def test_bad_reply_disconnects(self):
        with self.relay(terminal=False, wayland=self.work):
            self.output.sendall(b"UW 0 abc\n")
            self.assertEqual(self.client.recv(1), b"")

    def test_malformed_disconnect_only(self):
        # Raising out of relay would take the supervisor down with the Mac.
        with self.relay(terminal=False, wayland=self.work):
            self.client.sendall(b"UW KEY esc 0\n")
            self.assertEqual(self.client.recv(1), b"")
            self.assertIsNone(self.mac.poll())

    def test_oversized_disconnect_only(self):
        with self.relay(terminal=False, wayland=self.work):
            self.client.sendall(b"a" * 41)
            self.assertEqual(self.client.recv(1), b"")
            self.assertIsNone(self.mac.poll())

    def test_delta(self):
        frames = wayland_bridge.FrameStream()
        self.assertIsNone(frames.apply(b"UD 1 -"))
        full = b"UW 1 " + b"00" * 24576
        frames.apply(full)
        top = b"000" + b"ff" * 64
        bottom = b"17f" + b"08" * 64
        for bad in (b"UD 3 -", b"UD 2 180" + top[3:], b"UD 2 " + top + top,
                    b"UD 2 " + bottom + top, b"UD 2 " + top + b"a"):
            self.assertIsNone(frames.apply(bad))
            self.assertEqual(frames.pixels, bytes(24576))
        expected = b"\xff"*64 + bytes(382*64) + b"\x08"*64
        self.assertEqual(frames.apply(b"UD 2 " + top + bottom), expected)
        self.assertEqual(frames.apply(b"UD 3 -"), expected)
        self.assertIsNone(frames.apply(full))

    def test_key_boundary(self):
        for bad in (b"UW KEY esc 0", b"UW CLICK 512 0", b"UW CLICK 0 384",
                    b"UW GET 0 0\r", b"UW KEY 11 0", b"UW KEY enter 0\n"):
            self.assertFalse(wayland_bridge.allowed(bad))
        for key in (*wayland_bridge.KEYS, b"0", b"9"):
            self.assertTrue(wayland_bridge.allowed(b"UW KEY " + key + b" 0"))

    def test_bootstrap(self):
        # A progress bar may contain '# ' before login. It must not be enough.
        self.linux.stdin = Mock()
        self.output.sendall(b"## # localhost login: ")
        replies = [b"localhost:~# ", b"\nUW READY\n"]
        self.linux.stdin.write.side_effect = lambda _: self.output.sendall(replies.pop(0))
        wayland_bridge.bootstrap(self.linux, self.cancel)
        self.assertEqual(len(replies), 0)
        self.assertEqual(self.linux.stdin.write.call_args_list[0].args, (b"root\r",))

    def test_disjoint_input(self):
        for key in (b"forward", b"a", b"pagedown", b"tab"):
            msg = b"UW KEY " + key + b" 0"
            self.assertTrue(wayland_bridge.allowed(msg, True))
            self.assertFalse(wayland_bridge.allowed(msg))
        for key in (b"multiply", b"ctrl", b"A", b"ab", b"q\n"):
            self.assertFalse(wayland_bridge.allowed(b"UW KEY " + key + b" 0", True))

    def test_missing_media(self):
        with self.assertRaises(FileNotFoundError):
            wayland_bridge.disks(self.work / "missing", self.work)


if __name__ == "__main__":
    unittest.main()
