import socket
import tempfile
import threading
import unittest

import volumes


class Relay(unittest.TestCase):
    def exercise(self, attach):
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
                    if attach:
                        mac.connect(path)
                        mac.sendall(b"+")
                        self.assertEqual(linux.recv(1), b"+")
                        for tx, rx in [(linux, mac), (mac, linux)]:
                            data = bytes(range(256)) * 75
                            tx.sendall(data)
                            self.assertEqual(
                                rx.recv(len(data), socket.MSG_WAITALL), data
                            )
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
        self.exercise(True)

    def test_cancel_before_share(self):
        self.exercise(False)
