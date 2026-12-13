import json
import tempfile
import unittest
from unittest.mock import Mock, patch

from notebook import Path, Session, commit, load


class Durability(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.p = Path(tmp.name) / "archive"
        self.s = object.__new__(Session)
        self.s.path = self.p
        self.s.rev = 0
        self.s.write = Mock()
        self.payload = json.dumps(
            dict(Rev=1, Docs=[dict(Name="", Text="", Dirty=False)] * 2, Saved={}),
            separators=(",", ":"),
        ).encode()
        self.s.read = Mock(
            side_effect=[
                b"COMMIT " + self.payload.hex().encode(),
                b"VIEW 1|WriteFailed|0|0||0|",
            ]
        )

    def test_rename_error(self):
        with patch("notebook.os.replace", side_effect=OSError):
            self.s.request(b"K061")
        self.s.write.assert_called_with(b"NO")
        self.assertEqual(list(self.p.parent.iterdir()), [])

    def test_sync_after_rename(self):
        with (
            patch("notebook.os.fsync", side_effect=[None, OSError]),
            self.assertRaises(RuntimeError),
        ):
            self.s.request(b"K061")
        self.assertEqual(self.s.write.call_count, 1)
        self.assertEqual(load(self.p), b"LOAD " + self.payload.hex().encode())

    def test_bad_revision(self):
        self.s.rev = 1
        with self.assertRaises(ValueError):
            self.s.request(b"K061")
        self.assertFalse(self.p.exists())

    def test_view_commit(self):
        with self.assertRaises(ValueError):
            self.s.request(b"VIEW")
        self.assertFalse(self.p.exists())

    def test_checksum(self):
        commit(self.p, self.payload)
        self.p.write_bytes(self.p.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            load(self.p)

    def test_relay(self):
        import socket
        import threading

        self.s.menu = Mock()
        self.s.token = b"00001234ABCD1234"
        self.s.request = Mock(return_value=b"live")
        stop = threading.Event()
        with (
            socket.socket(socket.AF_UNIX) as listener,
            socket.socket(socket.AF_UNIX) as peer,
        ):
            listener.bind(str(self.p))
            listener.listen()
            peer.connect(str(self.p))
            peer.settimeout(2)
            t = threading.Thread(target=self.s.relay, args=(listener, stop))
            t.start()
            with peer.makefile("rb") as r:
                peer.sendall(b"12345678:H00001234ABCD1234\n")
                self.assertEqual(r.readline(), b"12345678:live\n")
                peer.sendall(b"12345678:S0partial!\n23456789:HFFFFFFFFFFFFFFFF\n")
                self.assertEqual(r.readline(), b"23456789:STALE\n")
                peer.sendall(b"12345678:K061\n34567890:H00001234ABCD1234\n")
                self.assertEqual(r.readline(), b"34567890:live\n")
                self.assertEqual(
                    [x.args[0] for x in self.s.request.call_args_list],
                    [b"VIEW", b"VIEW"],
                )
                self.s.menu.reset_mock()
                peer.sendall(b"34567890:M1\n45678901:H00001234ABCD1234\n45678901:M1\n")
                for tag in [b"34567890", b"45678901", b"45678901"]:
                    self.assertEqual(r.readline(), tag + b":live\n")
                self.assertEqual(
                    [x[0] for x in self.s.menu.mock_calls], ["begin", "finish", "begin"]
                )
                self.s.request.side_effect = BrokenPipeError
                with patch("builtins.print") as report:
                    peer.sendall(b"45678901:K061\n")
                    self.assertEqual(r.readline(), b"")
                    t.join(2)
                    self.assertFalse(t.is_alive())
                    self.assertEqual(self.s.menu.finish.call_count, 2)
                    report.assert_called_once_with(
                        "Notes disconnected. Restart to recover.",
                        "BrokenPipeError",
                        flush=True,
                    )


if __name__ == "__main__":
    unittest.main()
