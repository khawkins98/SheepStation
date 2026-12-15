import errno
import io
import os
import select
import socket
import tempfile
import unittest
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
        hello = b"HELLO T 1 2 47fa29e8-38a1-40a2-be88-968868d22d60"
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
                {"T": Mock()},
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
        hello = b"HELLO T 1 2 47fa29e8-38a1-40a2-be88-968868d22d60"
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
                {"T": listener},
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

    def test_early(self):
        a, b = self.pair()
        b.sendall(b"START 1 77\n")
        with self.assertRaises(InterruptedError):
            duo.line_from(a, 1, lambda: True)

    def test_libreoffice_memory_limit(self):
        with (
            patch.object(duo.run, "linux_args", return_value=["-m", "4096M"]),
            patch.object(duo.sp, "Popen", side_effect=OSError) as spawn,
            patch.object(duo.run, "stop_linux"),
            self.assertRaises(OSError),
        ):
            duo.shared(
                Path("/tmp/work"),
                None,
                {"T": Mock()},
                self.cancel,
                SimpleNamespace(boot="", live=""),
                None,
                app_ids=("libreoffice-writer",),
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
        self.assertIn("MUX|MUXT|MUXD|MUXTD|MUXN", start_sh)
        self.assertIn('extra_apk="!qt6-qtmultimedia-ffmpeg"', start_sh)
        self.assertIn("add sway wayvnc neatvnc aml $apps font-dejavu xkeyboard-config $extra_apk", start_sh)
        self.assertIn("/tmp/uc-mux --port /run/uc-mux --manifest /tmp/manifest", start_sh)
        self.assertNotIn("/tmp/helper", start_sh)

    def test_mux_prepare_uprf_v2_and_uc3_binding(self):
        import hashlib
        import json
        import tarfile
        import icons
        from icons.test_icons import archive, png, read_resources, template

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build_out"
            (build / "build").mkdir(parents=True)
            uc_mux = build / "uc-mux"
            uc_mux.write_bytes(b"muxbin")
            app_tmpl = build / "build/UnclassicApp.bin"
            app_tmpl.write_bytes(template(b"UcAp"))
            pins = {
                "uc-mux": duo.digest(uc_mux),
                "build/UnclassicApp.bin": duo.digest(app_tmpl),
            }
            (build / "pins").write_text(
                "".join(f"{h}  {name}\n" for name, h in pins.items())
            )
            repo_tar = root / "repo.tar"
            # Build a synthetic repo containing both firefox and geany PNGs
            import gzip

            def make_apk(files):
                return gzip.compress(archive([(".PKGINFO", b"x")])) + gzip.compress(archive(files))

            blob = archive([
                ("main/aarch64/APKINDEX.tar.gz", gzip.compress(b"\nP:sway\nV:1.10-r0\nA:aarch64\nS:4\n")),
                (
                    "community/aarch64/APKINDEX.tar.gz",
                    gzip.compress(
                        b"\nP:wayvnc\nV:0.10.2-r0\nA:aarch64\nS:3\n"
                        b"\nP:neatvnc\nV:1.0.4-r0\nA:aarch64\nS:3\n"
                        b"\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:3\n"
                    ),
                ),
                ("main/aarch64/sway-1.10-r0.apk", b"sway"),
                ("community/aarch64/wayvnc-0.10.2-r0.apk", b"wvn"),
                ("community/aarch64/neatvnc-1.0.4-r0.apk", b"nvn"),
                ("community/aarch64/aml-1.0.0-r0.apk", b"aml"),
                ("community/aarch64/firefox-161.0.1-r0.apk", make_apk([
                    ("usr/lib/firefox/browser/chrome/icons/default/default16.png", png(16)),
                    ("usr/lib/firefox/browser/chrome/icons/default/default32.png", png(32)),
                ])),
                ("community/aarch64/geany-2.1-r0.apk", make_apk([
                    ("usr/share/icons/hicolor/16x16/apps/geany.png", png(16)),
                    ("usr/share/icons/hicolor/32x32/apps/geany.png", png(32)),
                ])),
            ])
            repo_tar.write_bytes(blob)
            repo_pin = hashlib.sha256(blob).hexdigest()
            site_tar = root / "site.tar"
            site_tar.write_bytes(b"site")
            site_pin = duo.digest(site_tar)

            work = root / "work"
            work.mkdir(mode=0o700)
            args = SimpleNamespace(
                build=build,
                repo=[repo_tar, repo_pin],
                site=[site_tar, site_pin],
            )
            apps = duo.prepare_mux(args, work, ("firefox", "geany"))
            self.assertEqual([p.name for p in apps], ["Firefox.bin", "Geany.bin"])

            # Verify 'UPrf' v2 exact byte layout
            fx_uprf = read_resources(apps[0].read_bytes())[b"UPrf", 128]
            self.assertEqual(fx_uprf, b"2\x01\x07firefox\x07Firefox")
            ge_uprf = read_resources(apps[1].read_bytes())[b"UPrf", 128]
            self.assertEqual(ge_uprf, b"2\x02\x05geany\x05Geany")
            self.assertEqual(apps[1].read_bytes()[69:73], b"UcGy")

            # Verify helper.tar has manifest + uc-mux + profile=MUX
            with tarfile.open(work / "assets/helper.tar") as tar:
                self.assertEqual(tar.extractfile("profile").read(), b"MUX")
                manifest = json.loads(tar.extractfile("manifest").read())
                self.assertEqual(set(manifest["apps"]), {"firefox", "geany"})
                self.assertEqual(manifest["apps"]["geany"]["executable"], "/usr/bin/geany")
                self.assertIn("uc-mux", tar.getnames())

            # Verify bind_uc3 binds both work/uc3 and $NS_UNCLASSIC_DIR/uc3
            ns_dir = root / "ns_dir"
            ns_dir.mkdir(mode=0o700)
            with patch.dict(os.environ, {"NS_UNCLASSIC_DIR": str(ns_dir)}), ExitStack() as st:
                listeners = duo.bind_uc3(st, work)
                self.assertEqual(len(listeners), 2)
                self.assertTrue((work / "uc3").exists())
                self.assertTrue((ns_dir / "uc3").exists())

            # Verify shared() attaches uc.mux and handles UC3_MUX_HELLO
            hello_pkt = duo.rfb_relay.pack_mux_frame(
                0, 0, duo.rfb_relay.UC3_MUX_HELLO, b"0 77 47fa29e8-38a1-40a2-be88-968868d22d60"
            )
            linux_mock = Mock(pid=1)
            linux_mock.poll.return_value = None
            mac_mock = Mock(returncode=0)
            mac_mock.poll.side_effect = [None, 0]
            with (
                patch.object(duo.run, "linux_args", return_value=[]),
                patch.object(duo.run, "stop_linux"),
                patch.object(duo, "bootstrap"),
                patch.object(duo, "mac_session", return_value=nullcontext(mac_mock)),
                patch.object(duo.sp, "Popen", return_value=nullcontext(linux_mock)) as popen,
                patch.object(duo.select, "select", return_value=([], [], [])),
            ):
                # Inject hello_pkt into the mux socketpair created by shared()
                orig_pair = socket.socketpair
                keep_alive = []

                def fake_pair():
                    a, b = orig_pair()
                    b.sendall(hello_pkt)
                    keep_alive.append(b)
                    return a, b

                try:
                    with patch.object(duo.socket, "socketpair", side_effect=fake_pair):
                        ln = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                        ln.bind(str(root / "uc3-test.sock"))
                        ln.listen(2)
                        code = duo.shared(
                            work,
                            [],
                            {"uc3": ln},
                            SimpleNamespace(signum=0),
                            SimpleNamespace(boot="", live=""),
                            None,
                        )
                        self.assertEqual(code, 0)
                finally:
                    for s in keep_alive:
                        s.close()
            linux_cmd = popen.call_args.args[0]
            self.assertTrue(any("name=uc.mux" in arg for arg in linux_cmd))
            # Keep icons import exercised
            self.assertEqual(icons.encode_uprf_v2("geany", "Geany", 2), b"2\x02\x05geany\x05Geany")

    def test_bind_unix_socket_safety_and_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            priv = root / "priv"
            priv.mkdir(mode=0o700)

            # Refuse regular file at socket path
            reg = priv / "uc3"
            reg.write_bytes(b"regular")
            with ExitStack() as st, self.assertRaisesRegex(RuntimeError, "non-socket"):
                duo._bind_unix_socket(st, priv, "uc3")
            reg.unlink()

            # Refuse overly long path (>= 104 bytes)
            long_dir = priv / ("d" * 95)
            long_dir.mkdir(mode=0o700)
            with ExitStack() as st, self.assertRaisesRegex(ValueError, "103 bytes"):
                duo._bind_unix_socket(st, long_dir, "uc3")

            # Refuse group/world-accessible directory
            bad_mode = root / "public"
            bad_mode.mkdir()
            bad_mode.chmod(0o755)
            with ExitStack() as st, self.assertRaisesRegex(RuntimeError, "private directory"):
                duo._bind_unix_socket(st, bad_mode, "uc3")

            # Unlink stale dead socket, refuse live listener, preserve replaced inode
            sock_path = priv / "uc3"
            stale = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            stale.bind(str(sock_path))
            stale.close()
            self.assertTrue(sock_path.exists())
            with ExitStack() as st:
                live = duo._bind_unix_socket(st, priv, "uc3")
                self.assertEqual(os.lstat(sock_path).st_mode & 0o777, 0o600)
                with ExitStack() as st2, self.assertRaisesRegex(RuntimeError, "live listener"):
                    duo._bind_unix_socket(st2, priv, "uc3")
                live.close()
            self.assertFalse(sock_path.exists())

            # Replaced inode is not unlinked on teardown
            with ExitStack() as st:
                duo._bind_unix_socket(st, priv, "uc3")
                sock_path.unlink()
                sock_path.write_bytes(b"foreign")
            self.assertEqual(sock_path.read_bytes(), b"foreign")
            sock_path.unlink()

            # Competing binders in the same directory serialize cleanly; exactly one wins.
            def race_bind():
                try:
                    with ExitStack() as st:
                        duo._bind_unix_socket(st, priv, "race")
                        select.select([], [], [], 0.05)
                        return "ok"
                except RuntimeError as exc:
                    return str(exc)

            with ThreadPoolExecutor(max_workers=2) as pool:
                outcomes = list(pool.map(lambda _: race_bind(), range(2)))
            self.assertEqual(sorted(outcomes), ["live listener already active", "ok"])

    def test_tenth_app_metadata_only_uses_fallback_artwork(self):
        import gzip
        import io
        import json
        import tarfile
        from icons.test_icons import read_resources, template
        from mousepad import profiles as uc_profiles

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build_out"
            (build / "build").mkdir(parents=True)
            uc_mux = build / "uc-mux"
            uc_mux.write_bytes(b"muxbin")
            app_tmpl = build / "build/UnclassicApp.bin"
            app_tmpl.write_bytes(template(b"UcAp"))
            pins = {
                "uc-mux": duo.digest(uc_mux),
                "build/UnclassicApp.bin": duo.digest(app_tmpl),
            }
            (build / "pins").write_text("".join(f"{h}  {n}\n" for n, h in pins.items()))
            repo_tar = root / "repo.tar"
            main_idx = gzip.compress(b"\nP:sway\nV:1.10-r0\nA:aarch64\nS:4\n")
            comm_idx = gzip.compress(
                b"\nP:wayvnc\nV:0.10.2-r0\nA:aarch64\nS:3\n"
                b"\nP:neatvnc\nV:1.0.4-r0\nA:aarch64\nS:3\n"
                b"\nP:aml\nV:1.0.0-r0\nA:aarch64\nS:3\n"
            )
            with tarfile.open(repo_tar, "w", format=tarfile.USTAR_FORMAT) as tar:
                for arcname, payload in (
                    ("main/aarch64/APKINDEX.tar.gz", main_idx),
                    ("community/aarch64/APKINDEX.tar.gz", comm_idx),
                    ("main/aarch64/sway-1.10-r0.apk", b"sway"),
                    ("community/aarch64/wayvnc-0.10.2-r0.apk", b"wvn"),
                    ("community/aarch64/neatvnc-1.0.4-r0.apk", b"nvn"),
                    ("community/aarch64/aml-1.0.0-r0.apk", b"aml"),
                ):
                    info = tarfile.TarInfo(arcname)
                    info.size = len(payload)
                    tar.addfile(info, io.BytesIO(payload))
            repo_pin = duo.digest(repo_tar)
            site_tar = root / "site.tar"
            site_tar.write_bytes(b"site")
            work = root / "work"
            work.mkdir(mode=0o700)
            args = SimpleNamespace(
                build=build,
                repo=[repo_tar, repo_pin],
                site=[site_tar, duo.digest(site_tar)],
            )
            # Also confirm prepare_mux rejects a grim-only repo without wayvnc/neatvnc/aml.
            grim_tar = root / "grim.tar"
            with tarfile.open(grim_tar, "w", format=tarfile.USTAR_FORMAT) as tar:
                for arcname, payload in (
                    ("main/aarch64/APKINDEX.tar.gz", main_idx),
                    ("community/aarch64/APKINDEX.tar.gz", gzip.compress(b"\nP:grim\nV:1-r0\nA:aarch64\nS:4\n")),
                    ("community/aarch64/grim-1-r0.apk", b"grim"),
                ):
                    info = tarfile.TarInfo(arcname)
                    info.size = len(payload)
                    tar.addfile(info, io.BytesIO(payload))
            bad_work = root / "bad_work"
            bad_work.mkdir(mode=0o700)
            bad_args = SimpleNamespace(build=build, repo=[grim_tar, duo.digest(grim_tar)], site=args.site)
            with self.assertRaisesRegex(ValueError, "wayvnc >= 0.9"):
                duo.prepare_mux(bad_args, bad_work, ("firefox",))
            tenth = uc_profiles._mux_entry("xournalpp", "Xournal", "xournalpp", "/usr/bin/xournalpp", caps=2)
            expanded_manifest = {**duo.MUX_MANIFEST, "xournalpp": tenth}
            with (
                patch.object(uc_profiles, "MUX_MANIFEST", expanded_manifest),
                patch.object(duo.documents, "MUX_MANIFEST", expanded_manifest),
                patch.object(duo, "MUX_MANIFEST", expanded_manifest),
            ):
                orig_tmpl_pin = duo.digest(app_tmpl)
                apps = duo.prepare_mux(args, work, ("xournalpp",))
                self.assertEqual(duo.digest(app_tmpl), orig_tmpl_pin)
                self.assertEqual([p.name for p in apps], ["Xournal.bin"])
                res = read_resources(apps[0].read_bytes())
                self.assertEqual(res[b"UPrf", 128], b"2\x02\x09xournalpp\x07Xournal")
                self.assertIn((b"icl8", 128), res)
                with tarfile.open(work / "assets/helper.tar") as tar:
                    manifest = json.loads(tar.extractfile("manifest").read())
                    self.assertEqual(set(manifest["apps"]), {"xournalpp"})
                    self.assertEqual(
                        tar.extractfile("manifest-packages").read(), b"xournalpp\n"
                    )

    def test_shared_stops_linux_on_relay_fatal_error_preserving_finder(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            ln = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            ln.bind(str(root / "uc3"))
            ln.listen(2)
            linux_mock = Mock(pid=1)
            linux_mock.poll.return_value = None
            mac_mock = Mock(returncode=0)
            # Stay alive once while relay failure is observed, then exit cleanly.
            mac_mock.poll.side_effect = [None, None, 0]
            relay_instance = Mock(fatal_error=RuntimeError("boom"), hello_info=("0", "77", "id"))
            relay_instance.serve.side_effect = lambda stop: stop.wait(0.5)
            with (
                patch.object(duo.run, "linux_args", return_value=[]),
                patch.object(duo.run, "stop_linux") as stop_linux,
                patch.object(duo, "bootstrap"),
                patch.object(duo, "mac_session", return_value=nullcontext(mac_mock)),
                patch.object(duo.sp, "Popen", return_value=nullcontext(linux_mock)),
                patch.object(duo.rfb_relay, "MuxRelay", return_value=relay_instance),
                patch.object(duo.time, "sleep"),
            ):
                code = duo.shared(
                    root,
                    [],
                    {"uc3": ln},
                    SimpleNamespace(signum=0),
                    SimpleNamespace(boot="", live=""),
                    None,
                )
            self.assertEqual(code, 1)
            stop_linux.assert_called_with(linux_mock)
            self.assertGreaterEqual(stop_linux.call_count, 1)

    def test_companion_serve_routes_through_uc_mux_and_runtime_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            kit = root / "kit"
            build = kit / "Macs" / ("a" * 32)
            state = build / "state"
            pkg_root = state / ".uc-packages"
            rt_dir = root / "rt"
            for d in (kit, build, state, pkg_root, rt_dir):
                d.mkdir(mode=0o700, parents=True)
            args = SimpleNamespace(
                action="companion",
                documents=True,
                expanded=False,
                center=SimpleNamespace(slots="WCT"),
                build=build,
                state=state,
                boot=build / "boot",
                live=build / "live.iso",
                repo=(root / "repo.tar", "0" * 64),
                site=(root / "site.tar", "1" * 64),
            )
            owner = SimpleNamespace(signum=0)
            with (
                patch.dict(os.environ, {"NS_BOOT_ADMITTED": "shared"}),
                patch.object(companion, "runtime", return_value=args),
                patch.object(companion.trials, "launch", return_value=0) as launch,
            ):
                code = companion.serve(kit, "a" * 32, owner, runtime_dir=rt_dir)
            self.assertEqual(code, 0)
            self.assertEqual(launch.call_args.args[0].runtime_dir, rt_dir)

    def test_linux_args_online_stream_vs_offline(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            boot = root / "boot"
            boot.mkdir()
            (boot / "vmlinuz-virt").write_bytes(b"k")
            (boot / "initramfs-virt").write_bytes(b"i")
            assets = root / "assets"
            assets.mkdir()
            for nm in ("repo", "helper", "site"):
                (assets / f"{nm}.tar").write_bytes(b"\x00" * 512)
            w1 = root / "w1"
            w2 = root / "w2"
            w1.mkdir()
            w2.mkdir()
            with (
                patch.object(duo.run, "KERNEL", duo.hashlib.sha256(b"k").hexdigest()),
                patch.object(duo.run, "INITRD", duo.hashlib.sha256(b"i").hexdigest()),
            ):
                off = duo.run.linux_args(boot, w1, False, None, assets, True)
                self.assertIn("-nic", off)
                self.assertIn("none", off)
                self.assertNotIn("-netdev", off)
                on = duo.run.linux_args(boot, w2, False, None, assets, True, net_fd=17)
                self.assertNotIn("-nic", on)
                self.assertIn("-netdev", on)
                self.assertIn("stream,id=net0,addr.type=fd,addr.str=17", on)
                self.assertIn("virtio-net-pci,netdev=net0,mac=5a:94:ef:e4:0c:ee", on)


if __name__ == "__main__":
    unittest.main()
