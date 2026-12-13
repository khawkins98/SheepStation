import socket
import tempfile
import threading
import unittest

import volumes


class Relay(unittest.TestCase):
    def exercise(self, partial):
        stop = threading.Event()
        with (
            tempfile.TemporaryDirectory() as root,
            socket.socket(socket.AF_UNIX) as listener,
        ):
            path = root + "/D"
            listener.bind(path)
            listener.listen(1)
            port, linux = socket.socketpair()
            with port, linux, socket.socket(socket.AF_UNIX) as mac:
                linux.settimeout(3)
                mac.settimeout(3)
                team = threading.Thread(
                    target=volumes.relay, args=(listener, port, stop)
                )
                team.start()
                try:
                    if partial is not None:
                        mac.connect(path)
                        mac.sendall(b"+")
                        self.assertEqual(linux.recv(1), b"+")
                        data = bytes(range(256)) * 16
                        linux.sendall(data)
                        self.assertEqual(mac.recv(len(data), socket.MSG_WAITALL), data)
                        full = b"\x00\x01\x10\x00\x00\x00\x10\x00" + data
                        for i in range(0, len(full), 31):
                            mac.sendall(full[i : i + 31])
                        self.assertEqual(
                            linux.recv(len(full), socket.MSG_WAITALL), full
                        )
                        mac.sendall(partial)
                        mac.close()
                    else:
                        stop.set()
                    self.assertEqual(linux.recv(1), b"-")
                    self.assertEqual(linux.recv(1), b"")
                finally:
                    stop.set()
                    team.join(3)
                    self.assertFalse(team.is_alive())

    def test_disconnect(self):
        self.exercise(b"")

    def test_stop_with_incomplete_header(self):
        self.exercise(bytes(7))

    def test_stop_with_one_byte_missing(self):
        self.exercise(b"\x00\x01\x0f\xf5\x00\x00\x0f\xf5" + bytes(4084))

    def test_cancel_before_share(self):
        self.exercise(None)
