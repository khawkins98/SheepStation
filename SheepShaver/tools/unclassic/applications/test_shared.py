import base64
import errno
import io
import os
import select
import socket
import tempfile
import unittest
import zlib
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing, nullcontext
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

import companion
import shared as duo
import workspace


class MacOwnerTests(unittest.TestCase):
    def setUp(self):
        read, write = os.pipe()
        self.addCleanup(os.close, read)
        self.writer = os.fdopen(write, "wb")
        self.addCleanup(self.writer.close)
        self.reply = io.StringIO()
        self.owner = companion.MacOwner(read, self.reply)

    def test_restart_retries_only_busy_locks(self):
        with tempfile.TemporaryDirectory() as tmp, ExitStack() as previous:
            folder = Path(tmp).resolve()
            state = folder / "state"
            state.mkdir(mode=0o700)
            previous.enter_context(companion.provision._locked(state))
            poll = select.select

            def wait(read, write, errors, timeout):
                if timeout:
                    # No partial lock set is held between attempts.
                    with companion.provision._locked(folder):
                        previous.close()
                return poll(read, write, errors, 0)

            with patch.object(select, "select", side_effect=wait):
                with companion.runtime_locks(self.owner, folder, state):
                    with self.assertRaises(companion.provision.InUse):
                        with companion.provision._locked(state):
                            self.fail("missing runtime lock")
            with self.assertRaises(FileNotFoundError):
                with companion.runtime_locks(self.owner, folder / "missing"):
                    self.fail("invalid paths cannot be admitted")

    def test_restart_timeout_and_pipe_cancellation(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            with companion.provision._locked(folder):
                with (
                    patch.object(companion.time, "monotonic", side_effect=[0, 6]),
                    self.assertRaises(companion.provision.InUse),
                    companion.runtime_locks(self.owner, folder),
                ):
                    self.fail("restart deadline not enforced")
                poll = select.select

                def abandon(read, write, errors, timeout):
                    if timeout:
                        self.writer.close()
                    return poll(read, write, errors, 0)

                with (
                    patch.object(select, "select", side_effect=abandon),
                    self.assertRaises(InterruptedError),
                    companion.runtime_locks(self.owner, folder),
                ):
                    self.fail("abandoned restart was admitted")

    def test_abandoned_startup(self):
        self.writer.close()
        self.assertTrue(self.owner.signum)
        with self.assertRaises(InterruptedError):
            self.owner.ready("/tmp/work")
        self.assertEqual(self.reply.getvalue(), "")

    def test_no_mac_spawn_or_signal(self):
        hello = b"HELLO W 1 2 47fa29e8-38a1-40a2-be88-968868d22d60"
        linux = Mock(pid=1)
        owner = self.owner
        self.assertIsNone(owner.poll())
        with (
            patch.object(duo.run, "linux_args", return_value=[]),
            patch.object(duo.run, "stop_linux") as stop,
            patch.object(duo, "bootstrap"),
            patch.object(duo, "line_from", return_value=hello),
            patch.object(duo.threading, "Thread"),
            patch.object(duo, "mac_session", side_effect=AssertionError),
            patch.object(duo.sp, "Popen", return_value=nullcontext(linux)) as spawn,
        ):
            # Close only once the owner publishes readiness.
            original = owner.ready

            def ready(work):
                original(work)
                self.writer.close()

            owner.ready = ready
            code = duo.shared(
                Path("/tmp/work"),
                None,
                {"W": Mock()},
                owner,
                SimpleNamespace(boot="", live=""),
                None,
                owner=owner,
            )
            self.assertEqual(code, 0)
            self.assertEqual(self.reply.getvalue(), "/tmp/work\n")
            self.assertEqual(owner.poll(), 0)
            stop.assert_called_once_with(linux)
            spawn.assert_called_once()

    def test_refuse_unadmitted_launch_and_untrusted_token(self):
        with patch.dict(os.environ, {}, clear=True), self.assertRaises(ValueError):
            companion.serve(Path("/missing"), "a" * 32, self.owner)
        with (
            patch.dict(os.environ, {"NS_BOOT_ADMITTED": "shared"}),
            patch.object(companion.provision, "_locked", side_effect=AssertionError),
            self.assertRaises(ValueError),
        ):
            companion.serve(Path("/missing"), "../outside", self.owner)


class WorkspaceDrain(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.marker = self.root / "workspace.in-use"
        self.args = SimpleNamespace(boot="", live="", workspace_disk=self.root / "disk")
        self.mac = Mock(returncode=0)
        self.mac.poll.return_value = 0
        self.spawn = stack.enter_context(patch.object(duo.sp, "Popen"))
        self.drain = stack.enter_context(patch.object(duo.run, "drain_mac"))

    def test_refused_spawn_frees_marker(self):
        launcher = self.root / "sheep"
        for code in (errno.ENOENT, errno.EACCES):
            self.spawn.side_effect = OSError(code, "exec", str(launcher))
            with self.assertRaises(OSError), workspace.in_use(self.root) as guard:
                self.args.workspace_guard = guard
                with duo.mac_session(self.args, [launcher]):
                    self.fail("unexpected launch")
            self.assertFalse(self.marker.exists())
        self.drain.assert_not_called()

    def test_ambiguous_spawn_failure_keeps_marker(self):
        def fail(*args, **kwargs):
            self.assertTrue(self.args.workspace_guard.mac_active)
            raise error

        self.spawn.side_effect = fail
        for error in (
            OSError(errno.EIO, "pipe"),
            PermissionError(errno.EACCES, "other", "/other"),
        ):
            with self.assertRaises(OSError), workspace.in_use(self.root) as guard:
                self.args.workspace_guard = guard
                with duo.mac_session(self.args, [self.root / "sheep"]):
                    self.fail("unexpected launch")
            self.assertTrue(self.marker.exists())
            self.marker.unlink()
        self.drain.assert_not_called()

    def test_unguarded_disk(self):
        with self.assertRaises(ValueError), duo.mac_session(self.args, []):
            self.fail("unexpected launch")
        self.spawn.assert_not_called()

    def run_shared(self, listener):
        self.spawn.side_effect = [nullcontext(Mock(pid=1)), self.mac]
        hello = b"HELLO W 1 2 47fa29e8-38a1-40a2-be88-968868d22d60"
        with (
            workspace.in_use(self.root) as guard,
            patch.object(duo.run, "linux_args", return_value=[]),
            patch.object(duo.run, "stop_linux"),
            patch.object(duo, "bootstrap"),
            patch.object(duo, "line_from", return_value=hello),
            patch.object(duo.threading, "Thread"),
        ):
            self.args.workspace_guard = guard
            return duo.shared(
                self.root,
                [],
                {"W": listener},
                SimpleNamespace(signum=0),
                self.args,
                None,
            )

    def test_clean_drain(self):
        self.assertEqual(self.run_shared(Mock()), 0)
        self.drain.assert_called_once_with(self.mac)
        self.assertFalse(self.marker.exists())

    def test_disconnect_failure_still_drains(self):
        listener = Mock()
        listener.close.side_effect = OSError("disconnect")
        with self.assertRaisesRegex(OSError, "disconnect"):
            self.run_shared(listener)
        self.drain.assert_called_once_with(self.mac)
        self.assertFalse(self.marker.exists())

    def test_missing_drain_blocks_retry(self):
        self.drain.side_effect = PermissionError("group")
        with self.assertRaisesRegex(PermissionError, "group"):
            self.run_shared(Mock())
        self.assertTrue(self.marker.exists())
        with self.assertRaises(SystemExit), workspace.in_use(self.root):
            self.fail("uncertain writer")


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

    def test_expanded_slots_relay_and_memory(self):
        for slot, hello in (
            ("L", b"LIBRARY 51 /usr/lib/libreoffice/program/soffice.bin"),
            ("P", b"LIBRARY 52 /usr/bin/gnome-2048"),
        ):
            pid = int(hello.split()[1])
            opts = duo.documents.relay_options(slot, hello)
            job, worker, mac, _ = self.launch(slot, 1, **opts)
            worker.sendall(
                f"UT 1 {pid} 5 1 0\nUR 1 ".encode()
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
            worker.sendall(f"UE CLOSED {pid}\n".encode())
            self.assertEqual(mac.recv(8), bytes(4) + b"DONE")
            mac.close()
            job.result(2)

        with (
            patch.object(duo.run, "linux_args", return_value=["-m", "4096M"]),
            patch.object(duo.sp, "Popen", side_effect=OSError) as spawn,
            patch.object(duo.run, "stop_linux"),
            self.assertRaises(OSError),
        ):
            duo.shared(
                Path("/tmp/work"),
                None,
                {"W": Mock(), "L": Mock()},
                self.cancel,
                SimpleNamespace(boot="", live=""),
                None,
            )
        cmd = spawn.call_args.args[0]
        self.assertEqual(cmd[cmd.index("-m") + 1], "6144M")

    def test_bootstrap_fails_fast_on_login_respawn_and_lp_excludes_qt_ffmpeg(self):
        out_r, out_w = os.pipe()
        self.addCleanup(os.close, out_w)
        out_reader = os.fdopen(out_r, "rb", buffering=0)
        self.addCleanup(out_reader.close)

        class Written:
            def __init__(self):
                self.chunks = []

            def write(self, data):
                self.chunks.append(data)
                if data == b"root\r":
                    os.write(out_w, b"localhost:~# ")
                elif b"start.sh" in data:
                    os.write(out_w, b"1 error\nlocalhost login: ")

        os.write(out_w, b"localhost login: ")
        linux = SimpleNamespace(stdout=out_reader, stdin=Written())
        with self.assertRaisesRegex(RuntimeError, "Linux startup failed"):
            duo.bootstrap(linux, self.cancel)

        start_sh = (Path(__file__).resolve().parent / "start.sh").read_text()
        self.assertIn('*LP*) slots="M A G R L P T D"; extra_apk="!qt6-qtmultimedia-ffmpeg";;', start_sh)
        self.assertIn("add sway grim $apps font-dejavu xkeyboard-config $extra_apk", start_sh)


if __name__ == "__main__":
    unittest.main()
