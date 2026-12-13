import base64
import os
import select
import socket
import unittest
import zlib
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing
from types import SimpleNamespace

import shared as duo


class Pair(unittest.TestCase):
    def test_application_diagnostics_are_vnc_only(self):
        for vnc in (False, True):
            args = SimpleNamespace(timeout=900 if vnc else 0, vnc=vnc)
            command = duo.run.application_command(args, "/private/app", "mac", "gallery")
            self.assertEqual("--gui" in command, not vnc)
            self.assertEqual("NS_UI_AUTH=1" in command, vnc)
            self.assertIn("NS_UNCLASSIC_PAIR=/private/app", command)
            self.assertIn("newworld-native-product-v0228", command)
            self.assertEqual(command[-2:], ["--", "--test-boot"])

    def test_firefox_actions(self):
        for name in b"location find next all undo".split():
            line = bytearray(b"UW KEY " + name + b" 0")
            self.assertTrue(duo.shared_allowed(line, True))
            self.assertFalse(duo.shared_allowed(line, False))
            self.assertFalse(duo.wayland_bridge.allowed(line, True))
        for name in b"save open window quit ctrl".split():
            self.assertFalse(duo.shared_allowed(b"UW KEY " + name + b" 0", True))
        self.assertFalse(duo.shared_allowed(b"UW KEY find 1", True))
        self.assertFalse(duo.shared_allowed(b"UW KEY next 0\n", True))

    def test_bad_compression(self):
        decoder = duo.Colour()
        with self.assertRaisesRegex(ValueError, "compression"):
            decoder.apply(b"UR 1 YmFk")
        self.assertEqual(decoder.revision, 0)
        self.assertIsNone(decoder.previous)

    def test_idle_slot_after_companion_loss(self):
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        live = SimpleNamespace(poll=lambda: None)
        gone = SimpleNamespace(poll=lambda: 1)
        duo.slot_worker("W", listener, live, self.cancel, gone, None)
        self.assertEqual(listener.fileno(), -1)

    def test_boot_identity(self):
        slots = [(1, 11, "boot"), (2, 12, "boot"), (3, 13, "boot")]
        self.assertTrue(duo.same_boot(slots))
        for bad in [(1, 13, "boot"), (3, 12, "boot"), (3, 13, "other")]:
            self.assertFalse(duo.same_boot(slots[:2] + [bad]))

    def setUp(self):
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.pool = self.stack.enter_context(ThreadPoolExecutor(max_workers=2))
        self.cancel = SimpleNamespace(signum=0)
        self.addCleanup(setattr, self.cancel, "signum", 1)

    def pair(self):
        a, b = socket.socketpair()
        for s in (a, b):
            s.settimeout(3)
            self.stack.enter_context(s)
        return a, b

    def launch(self, label, n, **options):
        peer, mac = self.pair()
        pipe, writer = self.pair()
        serial, guest = self.pair()
        alive = SimpleNamespace(poll=lambda: None, stdout=serial, stdin=serial)
        f = self.pool.submit(
            duo.relay,
            alive,
            alive,
            pipe,
            peer,
            self.cancel,
            label == "W",
            label,
            n,
            **options,
        )
        mac.sendall(b"UW PING 0\nUW GET 0 0\n")
        self.assertEqual(writer.recv(64), b"UW GET 0 0\n")
        return f, writer, mac, writer

    def test_managed_exit_requires_credited_frame_and_current_identity(self):
        for pid in (42, 43, None):
            opts = duo.documents.relay_options("M", b"LIBRARY 42 /usr/bin/mousepad")
            job, worker, mac, _ = self.launch("M", 1, **opts)
            if pid:
                worker.sendall(
                    b"UT 1 42 5 1 0\nUR 1 "
                    + base64.b64encode(zlib.compress(bytes(589824)))
                    + b"\n"
                )
                left = 8 + 772 * 8
                while left:
                    data = mac.recv(left)
                    self.assertTrue(data)
                    left -= len(data)
                mac.sendall(b"UW ACK 1 0\n")
                self.assertEqual(worker.recv(64), b"UW ACK 1 0\n")
            worker.sendall(f"UE CLOSED {pid or 42}\n".encode())
            if pid == 42:
                self.assertTrue(select.select([mac], [], [], 1)[0])
                mac.sendall(b"UW PING 0\n")
                with self.assertRaises(TimeoutError):
                    job.result(0.1)
                mac.sendall(b"UW KEY a 0\n")
                self.assertEqual(mac.recv(8), bytes(4) + b"DONE")
                mac.close()
                job.result(2)
            else:
                with self.assertRaisesRegex(ValueError, "unconfirmed"):
                    job.result(2)

    def test_orphan(self):
        clock = duo.MenuClock()
        self.assertTrue(clock.expired(1, 47))
        clock.begin(("W", 1), 10)
        clock.finish(("W", 2), 11)
        self.assertFalse(clock.expired(1, 59))
        clock.finish(("W", 1), 60)
        self.assertFalse(clock.expired(1, 62))
        self.assertTrue(clock.expired(1, 106))
        clock.begin(("C", 3), 110)
        self.assertTrue(clock.expired(110, 231))

    def test_silent_sibling(self):
        clock = duo.MenuClock()
        for t in range(10, 166, 30):
            clock.begin(("W", 1), t)
            clock.finish(("W", 1), t + 1)
        self.assertTrue(clock.expired(1, 167))
        clock.begin(("W", 1), 168)
        self.assertTrue(clock.expired(1, 169))
        clock.begin(("C", 2), 170)
        clock.finish(("W", 1), 171)
        self.assertFalse(clock.expired(170, 225))

    def test_relaunch(self):
        w, output, web, app = self.launch("W", 1)
        c, unused, calc, gal = self.launch("C", 1)
        calc.sendall(b"UW KEY ")
        calc.close()
        with self.assertRaisesRegex(ValueError, "partial"):
            c.result(2)
        fresh, writer, new, other = self.launch("C", 2)
        new.sendall(b"UW KEY 7 0\n")
        self.assertEqual(other.recv(64), b"UW KEY 7 0\n")
        writer.close()
        with self.assertRaisesRegex(ValueError, "frame stream"):
            fresh.result(2)
        web.sendall(b"UW KEY a 0\n")
        self.assertEqual(app.recv(64), b"UW KEY a 0\n")
        output.sendall(
            b"UR 1 " + base64.b64encode(zlib.compress(bytes(589824))) + b"\n"
        )
        self.assertEqual(web.recv(8), b"\0\0\0\1\0\0\3\4")
        left = 772 * 8
        while left:
            data = web.recv(left)
            self.assertTrue(data)
            left -= len(data)
        web.sendall(b"UW ACK 1 0\n")
        self.assertEqual(app.recv(64), b"UW ACK 1 0\n")
        web.close()
        w.result(2)

    def test_bootstrap(self):
        peer, mac = self.pair()
        with closing(select.kqueue()) as queue:
            ev = select.kevent(
                peer.fileno(),
                filter=select.KQ_FILTER_READ,
                flags=select.KQ_EV_ADD | select.KQ_EV_ENABLE,
            )
            queue.control([ev], 0, 0)
            mac.sendall(b"UW GET 0 0\n")
            self.assertFalse(queue.control(None, 1, 1)[0].flags & select.KQ_EV_EOF)
            mac.close()
            self.assertTrue(queue.control(None, 1, 1)[0].flags & select.KQ_EV_EOF)

    def test_barriers(self):
        for tail in (
            b"\nEND 2\n\nEND 1\n",
            b"\nEND 1\nEXTRA",
            b"\nEND 1\n\nEND 1\n",
            b"\nEND 2\n",
            b"\nEND 1\n",
        ):
            from unittest.mock import Mock, patch

            port = Mock()
            port.recv.side_effect = [b"UR 6 incomplete" + tail[:3], tail[3:], b""]
            with patch.object(duo.select, "select", return_value=([port], [], [])):
                if tail == b"\nEND 1\n":
                    self.assertIsNone(duo.end_slot(port, 1))
                else:
                    with self.assertRaises((ValueError, EOFError)):
                        duo.end_slot(port, 1)
            port.sendall.assert_called_once_with(b"STOP 1\n")

    def test_early(self):
        a, b = self.pair()
        b.sendall(b"START 1 77\n")
        with self.assertRaises(InterruptedError):
            duo.line_from(a, 1, lambda: True)

    def test_broken_write(self):
        a, b = self.pair()
        b.close()
        with self.assertRaises(OSError):
            duo.send_record(a, b"UW GET 0 0\n")
        self.assertEqual(a.fileno(), -1)

    def test_blocked_reader(self):
        w, output, web, app = self.launch("W", 1)
        c, unused, calc, gal = self.launch("C", 1)
        output.sendall(
            b"UR 1 " + base64.b64encode(zlib.compress(os.urandom(589824))) + b"\n"
        )
        if not select.select([web], [], [], 2)[0]:
            w.result(0.1)
            self.fail()
        calc.sendall(b"UW KEY 6 0\n")
        self.assertEqual(gal.recv(64), b"UW KEY 6 0\n")
        self.assertFalse(w.done())
        calc.close()
        c.result(1)

    def test_port_reuse(self):
        listen = socket.socket()
        self.stack.enter_context(listen)
        listen.bind(("127.0.0.1", 0))
        listen.listen()
        port, manager = self.pair()
        live = SimpleNamespace(poll=lambda: None)
        f = self.pool.submit(
            duo.slot_worker, "C", listen, live, self.cancel, live, port
        )

        def connect():
            return self.stack.enter_context(
                socket.create_connection(listen.getsockname(), timeout=2)
            )

        first = connect()
        self.assertEqual(duo.line_from(manager), b"GO 1")
        first.close()
        self.assertEqual(duo.line_from(manager), b"STOP 1")
        second = connect()
        manager.sendall(b"START 1 11\nUR 1 partial\nEN")
        self.assertFalse(select.select([manager], [], [], 0.1)[0])
        manager.sendall(b"D 1\n")
        self.assertEqual(duo.line_from(manager), b"GO 2")
        manager.sendall(b"START 2 22\nAPP 44 /usr/bin/galculator\nUW READY\n")
        second.sendall(b"UW GET 0 0\n")
        self.assertEqual(duo.line_from(manager), b"UW GET 0 0")
        second.close()
        self.assertEqual(duo.line_from(manager), b"STOP 2")
        manager.sendall(b"\nEND 1\n\nEND 2\n")
        f.result(2)
        self.assertEqual(manager.recv(32), b"")


if __name__ == "__main__":
    unittest.main()
