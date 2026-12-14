"""Offline checks for the dedicated Mousepad launcher and view allowlist."""

import base64
import os
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, nullcontext
from pathlib import Path
import socket
import tarfile
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zlib

if __package__:
    from . import launch
else:  # check.sh also runs this suite from the worker directory.
    import launch


class Mousepad(unittest.TestCase):
    def test_disposable_trials(self):
        from alpine.stage import TRIALS
        from icons.experiment import artwork
        from icons.resources import suite

        self.assertEqual(TRIALS.keys(), launch.EXPERIMENTS.keys())
        for app, profile in launch.EXPERIMENTS.items():
            self.assertNotIn(app, launch.PROFILES)
            self.assertEqual(TRIALS[app], (" ".join((app, *profile.dependencies)),
                                           profile.executable))
            self.assertTrue(suite(artwork(app)))
            packet = f"LIBRARY 31 {profile.executable}".encode()
            self.assertEqual(launch.identity(packet, app), 31)
            with self.assertRaises(ValueError):
                launch.identity(packet + b" --open", app)
            for option in ("prepared", "volume_build", "workspace_disk"):
                with self.assertRaises(ValueError):
                    launch.prepare(SimpleNamespace(app=app, **{option: ""}), None)

    def test_single_process_profiles(self):
        for app in launch.PROFILES:
            packet = f"LIBRARY 31 {launch.executable(app)}".encode()
            self.assertEqual(launch.identity(packet, app), 31)
            for other in [None, *launch.PROFILES]:
                if app != other:
                    with self.assertRaises(ValueError):
                        launch.identity(packet, other)
            for bad in [
                packet + b" --open",
                packet + b"\n",
                packet.replace(b" 31 ", b" 0 "),
                packet.replace(b"LIBRARY", b"MOUSEPAD"),
            ]:
                with self.assertRaises(ValueError):
                    launch.identity(bad, app)
        with self.assertRaises(ValueError):
            launch.identity(b"LIBRARY 2 /usr/bin/gnumeric", "gnumeric")
        for app in ["", "sh", "../abiword", "mousepad\n", "cat /tmp/profile"]:
            with self.assertRaises(ValueError):
                launch.identity(f"LIBRARY 1 /usr/bin/{app}".encode(), app)

    def test_library_prepares_named_bundle_and_profile(self):
        from icons.test_icons import png, read_resources, repo, template

        for app, label in launch.PROFILES.items():
            with (
                self.subTest(app=app),
                tempfile.TemporaryDirectory() as tmp,
                patch.object(launch.run, "media") as media,
            ):
                root = Path(tmp)
                (root / "build").mkdir()
                (root / "library-helper").write_bytes(b"fixture")
                (root / "build/Library.bin").write_bytes(template(b"UcLb"))
                (root / "pins").write_text(
                    "\n".join(
                        launch.shared.digest(root / n) + "  " + n
                        for n in ("library-helper", "build/Library.bin")
                    )
                )
                archive = root / "repo"
                members = [(f"usr/bin/{app}", b"fixture")]
                members.extend(
                    (f"usr/share/icons/hicolor/{n}x{n}/apps/sample.png", png(n))
                    for n in (16, 32)
                )
                suffix = (
                    "--name org.gnumeric.gnumeric %U" if app == "gnumeric" else "%U"
                )
                members.append(
                    (
                        "usr/share/applications/name.desktop",
                        f"[Desktop Entry]\nType=Application\nName={label}\nExec={app} {suffix}\nIcon=sample\n".encode(),
                    )
                )
                args = SimpleNamespace(
                    system=root / "mac",
                    repo=[archive, repo(archive, app, members)],
                    build=root,
                    app=app,
                )
                launch.prepare(args, root)
                item = root / (label + ".bin")
                media.assert_called_once_with(root, [item], args.system, folder=True)
                data = item.read_bytes()
                self.assertEqual(data[65:73], b"APPLUcLb")
                self.assertEqual(
                    read_resources(data)[b"UcLb", 0],
                    bytes([len(label)]) + label.encode(),
                )
                with tarfile.open(root / "assets/helper.tar") as tar:
                    self.assertNotIn("volume", tar.getnames())
                    self.assertEqual(tar.extractfile("profile").read(), app.encode())
                    fields = tar.extractfile("install-profile").read().decode().split()
                    self.assertEqual(fields[:2], [app, launch.executable(app)])
                    self.assertEqual(
                        fields[2:], ["tumbler"] if app == "ristretto" else []
                    )
                    self.assertEqual(tar.extractfile("helper").read(), b"fixture")
                    self.assertEqual(
                        tar.extractfile("platinum.css").read(),
                        (launch.HERE.parent / "platinum.css").read_bytes(),
                    )
                if app == "abiword":
                    restored = root / "restored"
                    restored.mkdir()
                    layer = (
                        root
                        / f"abiword-{launch.shared.digest(root / 'library-helper')}.raw"
                    )
                    layer.write_bytes(b"fixture")
                    args.prepared = (layer, launch.shared.digest(layer))
                    with patch("prepared.cache.SIZE", layer.stat().st_size):
                        launch.prepare(args, restored)
                    with tarfile.open(restored / "assets/helper.tar") as tar:
                        self.assertIn("restore.sh", tar.getnames())
                        self.assertEqual(
                            tar.extractfile("platinum.css").read(),
                            (launch.HERE.parent / "platinum.css").read_bytes(),
                        )
                volume = root / "volume-build"
                (volume / "build").mkdir(parents=True)
                helper = volume / "volume"
                client = volume / "build/VolumeShare.bin"
                helper.write_bytes(b"service")
                client.write_bytes(template(b"UcVs"))
                (volume / "pins").write_text(
                    "\n".join(
                        launch.shared.digest(volume / n) + "  " + n
                        for n in ("volume", "build/VolumeShare.bin")
                    )
                )
                args.volume_build = volume
                trial = root / "sharing"
                trial.mkdir()
                if app == "abiword":
                    with patch("prepared.cache.SIZE", layer.stat().st_size):
                        launch.prepare(args, trial)
                else:
                    launch.prepare(args, trial)
                args.prepared = None
                media.assert_called_with(
                    trial,
                    [trial / item.name, trial / "Volume Sharing.bin"],
                    args.system,
                    folder=True,
                )
                with tarfile.open(trial / "assets/helper.tar") as tar:
                    self.assertEqual("restore.sh" in tar.getnames(), app == "abiword")
                    self.assertEqual(tar.extractfile("volume").read(), b"service")
                    self.assertEqual(tar.getmember("volume").mode, 0o755)
                for component in (helper, client):
                    bad = root / ("bad-" + component.name)
                    bad.mkdir()
                    original = component.read_bytes()
                    component.write_bytes(original + b"changed")
                    with self.assertRaises(ValueError):
                        launch.prepare(args, bad)
                    component.write_bytes(original)
                wrong = repo(archive, "other", members)
                with self.assertRaises(ValueError):
                    launch.shortcut(
                        root, root / "build/Library.bin", archive, wrong, app
                    )
                args.app = "unreviewed"
                with self.assertRaises(ValueError):
                    launch.prepare(args, root)
                args.app = app
                (root / "library-helper").write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "unapproved build input"):
                    launch.prepare(args, root)

    def test_desktop_discovery(self):
        from icons.test_icons import png, repo
        from mousepad.desktop import artwork

        name = "usr/share/applications/one.desktop"
        other = "usr/share/applications/two.desktop"
        good = (
            b"[Desktop Entry]\nType=Application\nName=Ristretto Image Viewer\n"
            b"Name[fr]=Visionneuse\nExec=ristretto %U\nIcon=org.sample.App\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "repo"
            images = {n: png(n) for n in (16, 32)}
            members = [
                (f"usr/share/icons/hicolor/{n}x{n}/apps/org.sample.App.png", data)
                for n, data in images.items()
            ]

            def read(entries, icons=members):
                digest = repo(archive, "ristretto", icons + entries)
                return artwork(archive, digest, "ristretto")

            # The first entry is for settings. Its Exec token also matches,
            # but visibility and the primary section determine the icon.
            hidden = (
                good.replace(b"Name=Ristretto Image Viewer", b"Name=Settings")
                + b"NoDisplay=true\n"
            )
            action = b"[Desktop Action Custom]\nExec=other\nIcon=bad\n"
            self.assertEqual(read([(other, hidden), (name, good + action)]), images)
            with self.assertRaises(ValueError):
                artwork(archive, "0" * 64, "ristretto")
            with self.assertRaises(ValueError):
                artwork(archive, launch.shared.digest(archive), "unknown")
            for bad in [
                hidden,
                good + b"Hidden=true\n",
                good + b"OnlyShowIn=Xfce;\n",
                good + b"NotShowIn=GNOME;\n",
                good + b"Terminal=true\n",
                good.replace(b"Application", b"Link"),
                good.replace(b"ristretto %U", b"ristretto-extra"),
                good.replace(b"ristretto %U", b"env ristretto"),
                good.replace(b"ristretto %U", b"ristretto --preferences"),
                good.replace(b"ristretto %U", b"ristretto %U ; other"),
                good + b"TryExec=other\n",
                good + b"DBusActivatable=true\n",
                good + b"Path=/tmp\n",
                good.replace(b"Ristretto Image Viewer", b"Ristretto Settings"),
                good.replace(b"org.sample.App", b"../../bad"),
                good.replace(b"org.sample.App", b"/tmp/icon"),
                good + b"Icon=duplicate\n",
                good + bytes(65536),
                None,
            ]:
                with (
                    self.subTest(entry=bad[:120] if bad else None),
                    self.assertRaises(ValueError),
                ):
                    read([(name, bad)])
            for second in (name, other):
                with self.assertRaises(ValueError):
                    read([(name, good), (second, good)])
            with self.assertRaises(ValueError):
                read([(name, good)], [(members[0][0], None), members[1]])

    def test_discover_combined_closure(self):
        import gzip
        from icons.test_icons import archive, png
        from mousepad.desktop import discover_all

        def apk(name, label, ident, size=32):
            desktop = f"[Desktop Entry]\nType=Application\nName={label}\nExec={name} %U\nIcon=sample\n"
            files = [
                ("usr/share/icons/hicolor/16x16/apps/sample.png", png(16)),
                ("usr/share/icons/hicolor/32x32/apps/sample.png", png(size)),
                (f"usr/share/applications/{ident}.desktop", desktop.encode()),
            ]
            return f"community/aarch64/{name}-1.0-r0.apk", gzip.compress(archive(files))

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"

            def scan(*entries):
                repo.write_bytes(archive(entries))
                return discover_all(repo, launch.shared.digest(repo))

            mouse = apk("mousepad", "Mousepad", "org.xfce.mousepad")
            abi = apk("abiword", "AbiWord", "abiword")
            # An unrelated package cannot acquire an identity by bundling
            # the same desktop entry and icon as a reviewed program.
            other = ("community/aarch64/not-approved-1.0-r0.apk", mouse[1])
            self.assertEqual(scan(other), {})
            items = scan(abi, other, mouse)
            self.assertEqual(set(items), {"abiword", "mousepad"})
            self.assertEqual(items["mousepad"].desktop_id, "org.xfce.mousepad.desktop")
            self.assertEqual(items["abiword"].label, "AbiWord")
            self.assertEqual(items["abiword"].icon, "sample")
            self.assertEqual(set(items["abiword"].images), {16, 32})
            with self.assertRaises(ValueError):
                discover_all(repo, "0" * 64)
            for bad in (
                mouse,
                apk("abiword", "AbiWord", "org.xfce.mousepad"),
                apk("abiword", "AbiWord", "invalid id"),
                apk("abiword", "AbiWord", "abiword", 16),
                apk("abiword", "Mousepad", "abiword"),
                apk("gnumeric", "Gnumeric", "gnumeric"),
            ):
                with self.assertRaises(ValueError):
                    scan(mouse, bad)

    def test_library_punctuation(self):
        import string

        extra = set(string.punctuation.encode()) - set(b".-")
        for code in range(256):
            token = bytearray(b"UW KEY " + bytes([code]) + b" 0")
            self.assertEqual(
                launch.library_allowed(token, False),
                code in extra or launch.allowed(token, False),
            )
            self.assertFalse(launch.library_allowed(token, True))
            if code in extra:
                self.assertFalse(launch.allowed(token, False))
        for bad in (
            b"UW KEY ++ 0",
            b"UW KEY + 1",
            b"UW KEY + 0\n",
            b"UW KEY + 0 extra",
        ):
            self.assertFalse(launch.library_allowed(bad, False))

    def test_isolated_commands(self):
        for command in [
            b"KEY saveas 0",
            b"KEY A 0",
            b"KEY window 0",
            b"KEY cut 0",
            b"KEY copy 0",
            b"KEY paste 0",
            b"KEY find 0",
            b"CLICK 511 383",
            b"GET 0 0",
        ]:
            self.assertTrue(launch.allowed(bytearray(b"UW " + command), False))
            self.assertTrue(launch.library_allowed(bytearray(b"UW " + command), False))
            self.assertFalse(launch.allowed(b"UW " + command, True))
        for command in [
            b"KEY reload 0",
            b"KEY escape 1",
            b"KEY back 0",
            b"CLICK 512 0",
            b"KEY quit 0\n",
        ]:
            self.assertFalse(launch.allowed(b"UW " + command, False))

    def test_reject_stale_views(self):
        views = launch.Views(4)
        for record in [
            b"UR 1 payload",
            b"UT 1 4 5 0 0",
            b"UT 1 4 5 128 1",
            b"UT 1 5 5 2 0",
            b"UT 2 4 5 2 0",
            b"UT 1 4 " + b"9" * 70 + b" 1 1",
        ]:
            with self.assertRaises(ValueError):
                views(record, 1)
        good = b"UT 1 4 5 1 1"
        self.assertTrue(views(good, 1))
        with self.assertRaises(ValueError):
            views(good, 1)
        self.assertFalse(views(b"UR 1 payload", 1))

    def test_serial_end_stops_remaining_port(self):
        left, right = socket.socketpair()
        with left, right:
            guest = launch.Companion(SimpleNamespace(stdout=left, poll=lambda: None))
            self.assertIsNone(guest.poll())
            right.sendall(b"UC EDITOR ENDED\n")
            self.assertIsNotNone(guest.poll())

    def test_only_pinned_inputs(self):
        with (
            tempfile.TemporaryDirectory() as tmp,
            patch.object(launch.run, "media") as media,
        ):
            root = Path(tmp)
            (root / "build").mkdir()
            (root / "helper").write_bytes(b"fixture")
            (root / "build/Mousepad.bin").write_bytes(b"mac")
            (root / "repo").write_bytes(b"repository")
            args = SimpleNamespace(
                system=root / "mac",
                repo=[root / "repo", launch.shared.digest(root / "repo")],
                build=root,
            )
            pins = [
                launch.shared.digest(root / n) + "  " + n
                for n in ("helper", "build/Mousepad.bin")
            ]
            (root / "pins").write_text("\n".join(pins))
            launch.prepare(args, root)
            media.assert_called_once_with(
                root, root / "build/Mousepad.bin", args.system
            )
            with tarfile.open(root / "assets/helper.tar") as tar:
                self.assertEqual(tar.getnames(), ["helper", "start.sh", "sway.conf"])
            args.volume_build = root
            with self.assertRaisesRegex(ValueError, "requires an approved library app"):
                launch.prepare(args, root)
            del args.volume_build
            (root / "repo").write_bytes(b"wrong")
            with self.assertRaises(ValueError):
                launch.prepare(args, root)

    def _startup(self, hello, volume=None, *, guard=None):
        # Exercise the real identity read, view record parser, socket
        # listener, relay and teardown without launching either machine.
        with ExitStack() as stack:
            work = Path(stack.enter_context(tempfile.TemporaryDirectory(dir="/tmp")))
            serial, other = socket.socketpair()
            stack.enter_context(serial)
            stack.enter_context(other)
            linux = SimpleNamespace(stdout=serial, pid=1, poll=lambda: None)
            mac = SimpleNamespace(returncode=0, stopped=False)
            mac.poll = lambda: 0 if mac.stopped else None
            stack.enter_context(
                patch.object(launch, "prepare", return_value=("clone", "gallery"))
            )
            stack.enter_context(
                patch.object(launch.run, "linux_args", return_value=["-m", "2048M"])
            )
            stack.enter_context(patch.object(launch.shared, "bootstrap"))
            actions = []

            def stop(proc):
                actions.append("linux")

            def drain(proc):
                self.assertTrue(proc.stopped, "terminated Mac on companion error")
                actions.append("mac")
                if guard:
                    raise PermissionError("trial drain")

            def after_fault(seconds):
                self.assertIn("linux", actions)
                actions.append("finder")
                mac.stopped = True

            def check_share(*args, **kwargs):
                # Before the native client presses Share the only bytes on
                # the volume port have been the HELLO in the other direction.
                disk.setblocking(False)
                with self.assertRaises(BlockingIOError):
                    disk.recv(1)
                disk.settimeout(2)
                sharing.sendall(b"+")
                self.assertEqual(disk.recv(1), b"+")
                disk.sendall(b"test")
                self.assertEqual(sharing.recv(4, socket.MSG_WAITALL), b"test")
                actions.append("shared")

            def spawn(command, **options):
                nonlocal disk, sharing
                if "pass_fds" in options:
                    self.assertEqual(
                        len(options["pass_fds"]), 1 if volume is None else 2
                    )
                    if volume is not None:
                        self.assertIn(
                            "virtserialport,bus=ucport.0,nr=2,chardev=D,name=uc.D",
                            command,
                        )
                        disk = stack.enter_context(
                            socket.socket(fileno=os.dup(options["pass_fds"][1]))
                        )
                        disk.sendall(volume + b"\n")
                    fd = options["pass_fds"][0]
                    guest = stack.enter_context(socket.socket(fileno=os.dup(fd)))
                    guest.sendall(hello + b"\nUT 1 4 7 1 0\nUR 1 YmFk\n")
                    return nullcontext(linux)
                self.assertEqual((work / "D").exists(), volume is not None)
                if volume is not None:
                    sharing = stack.enter_context(socket.socket(socket.AF_UNIX))
                    sharing.settimeout(2)
                    sharing.connect(str(work / "D"))
                actions.append("start")
                client = stack.enter_context(socket.socket(socket.AF_UNIX))
                client.connect(str(work / "W"))
                return mac

            stack.enter_context(patch.object(launch.run, "stop_linux", stop))
            stack.enter_context(patch.object(launch.run, "drain_mac", drain))
            stack.enter_context(patch.object(launch.sp, "Popen", spawn))
            stack.enter_context(patch.object(launch.time, "sleep", after_fault))
            args = SimpleNamespace(boot=work, live=work, timeout=10, vnc=True)
            if guard:
                args.workspace_guard = guard
                args.workspace_disk = work / "disk"
            disk = sharing = None
            if volume is not None:
                args.app = "mousepad"
                args.volume_build = work
                stack.enter_context(patch.object(launch.shared, "relay", check_share))
            launch.serve(work, args, SimpleNamespace(signum=0))
            if volume is not None:
                self.assertEqual(disk.recv(1), b"-")
                self.assertEqual(disk.recv(1), b"")
            return actions

    def test_workspace_trial_retains_marker_on_uncertain_drain(self):
        import workspace

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with (
                self.assertRaisesRegex(PermissionError, "trial drain"),
                workspace.in_use(root) as guard,
            ):
                self._startup(
                    b"LIBRARY 4 /usr/bin/mousepad",
                    b"HELLO D 1001 8 47fa29e8-38a1-40a2-be88-968868d22d60",
                    guard=guard,
                )
            self.assertTrue((root / "workspace.in-use").exists())

    def test_volume_is_a_separate_one_shot_port(self):
        hello = b"LIBRARY 4 /usr/bin/mousepad"
        service = b"HELLO D 1001 8 47fa29e8-38a1-40a2-be88-968868d22d60"
        for bad in (service.replace(b"D", b"T"), service.replace(b" 8 ", b" 4 "), b"+"):
            with self.assertRaisesRegex(ValueError, "unexpected volume service"):
                self._startup(hello, bad)
        actions = self._startup(hello, service)
        self.assertEqual(actions[:5], ["start", "shared", "linux", "finder", "mac"])

    def test_wrong_identity_refused_before_mac_start(self):
        with self.assertRaisesRegex(ValueError, "unexpected application"):
            self._startup(b"MOUSEPAD 4 /usr/bin/other")

    def test_malformed_rgb_keeps_finder_alive(self):
        actions = self._startup(b"MOUSEPAD 4 /usr/bin/mousepad")
        self.assertEqual(actions[:4], ["start", "linux", "finder", "mac"])

    def test_real_relay_on_socketpairs(self):
        with ExitStack() as stack:
            pool = stack.enter_context(ThreadPoolExecutor(1))
            peer, mac = socket.socketpair()
            port, guest = socket.socketpair()
            for sock in (peer, mac, port, guest):
                sock.settimeout(3)
                stack.enter_context(sock)
            live = SimpleNamespace(poll=lambda: None)
            cancel = SimpleNamespace(signum=0)
            stack.callback(setattr, cancel, "signum", 1)
            worker = pool.submit(
                launch.shared.relay,
                live,
                live,
                port,
                peer,
                cancel,
                False,
                "W",
                1,
                allowed=launch.allowed,
                telemetry=launch.Views(4),
            )
            mac.sendall(b"UW GET 0 0\n")
            self.assertEqual(launch.shared.line_from(guest, 2), b"UW GET 0 0")
            guest.sendall(
                b"UT 1 4 7 2 1\nUR 1 "
                + base64.b64encode(zlib.compress(bytes(512 * 384 * 3)))
                + b"\n"
            )
            # A flat black frame needs one RLE entry per 255 pixels.
            target = 8 + 8 * ((512 * 384 + 254) // 255)
            reply = bytearray()
            while len(reply) < target:
                chunk = mac.recv(target - len(reply))
                self.assertTrue(chunk)
                reply.extend(chunk)
            self.assertEqual(int.from_bytes(reply[:4], "big"), 1)
            mac.sendall(b"UW ACK 1 0\nUW KEY saveas 0\n")
            self.assertEqual(launch.shared.line_from(guest, 2), b"UW ACK 1 0")
            self.assertEqual(launch.shared.line_from(guest, 2), b"UW KEY saveas 0")
            mac.close()
            worker.result(timeout=3)


if __name__ == "__main__":
    unittest.main()
