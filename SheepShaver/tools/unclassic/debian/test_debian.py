#!/usr/bin/env python3
"""Host unit tests for Debian 13 appliance provisioning and QEMU launch helpers."""

from __future__ import annotations

import json
from pathlib import Path
import socket
import tempfile
import threading
import unittest

import launch
import provision


class DebianApplianceTests(unittest.TestCase):
    def test_build_qemu_args_audio_and_discard_flags(self) -> None:
        args_gui = launch.build_qemu_args(
            disk=Path("/tmp/appliance.qcow2"),
            kernel=Path("/tmp/vmlinuz"),
            initrd=Path("/tmp/initrd.img"),
            root_uuid="1111-2222",
            mux_socket=Path("/tmp/uc.mux"),
            pkg_socket=Path("/tmp/uc.pkg"),
            net_fd=9,
            audio=True,
            platform="darwin",
        )
        joined = " ".join(args_gui)
        self.assertIn("discard=unmap,detect-zeroes=unmap", joined)
        self.assertIn("coreaudio,id=snd0,in.voices=0", joined)
        self.assertIn("virtio-sound-pci,audiodev=snd0,streams=1", joined)
        self.assertIn("name=uc.mux", joined)
        self.assertIn("name=uc.pkg", joined)
        self.assertIn("addr.type=fd,addr.str=9", joined)
        self.assertIn("root=UUID=1111-2222", joined)

        args_headless = launch.build_qemu_args(
            disk=Path("/tmp/appliance.qcow2"),
            kernel=Path("/tmp/vmlinuz"),
            initrd=Path("/tmp/initrd.img"),
            root_uuid="1111-2222",
            mux_socket=Path("/tmp/uc.mux"),
            pkg_socket=Path("/tmp/uc.pkg"),
            net_fd=None,
            audio=False,
            platform="darwin",
        )
        joined_headless = " ".join(args_headless)
        self.assertIn("none,id=snd0", joined_headless)
        self.assertNotIn("coreaudio", joined_headless)
        self.assertNotIn("-netdev", joined_headless)

    def test_pkgd_client_roundtrip_and_error(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ucpkgcli") as td:
            sock_path = Path(td) / "uc.pkg"
            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(str(sock_path))
            srv.listen(4)

            def serve_once(ok: bool) -> None:
                conn, _ = srv.accept()
                with conn:
                    line = conn.makefile("rb").readline().decode("utf-8")
                    req = json.loads(line)
                    if ok:
                        resp = {"id": req["id"], "op": req["op"], "ok": True, "distro": "debian 13"}
                    else:
                        resp = {"id": req["id"], "op": req["op"], "ok": False, "error": "blocked"}
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

            try:
                t1 = threading.Thread(target=serve_once, args=(True,), daemon=True)
                t1.start()
                client = launch.PkgdClient(sock_path, timeout_s=5.0)
                hello = client.hello()
                t1.join(timeout=2)
                self.assertEqual(hello["distro"], "debian 13")

                t2 = threading.Thread(target=serve_once, args=(False,), daemon=True)
                t2.start()
                with self.assertRaises(launch.PkgdError):
                    client.install("org.gnome.Calculator")
                t2.join(timeout=2)
            finally:
                srv.close()

    def test_timemachine_exclusion_helper(self) -> None:
        calls: list[list[str]] = []

        class _Res:
            returncode = 0

        def fake_run(cmd, check=False, capture_output=False):
            calls.append(list(cmd))
            return _Res()

        self.assertTrue(
            provision.exclude_from_timemachine(Path("/tmp/uc-deb"), platform="darwin", runner=fake_run)
        )
        self.assertEqual(calls, [["tmutil", "addexclusion", "/tmp/uc-deb"]])
        self.assertFalse(
            provision.exclude_from_timemachine(Path("/tmp/uc-deb"), platform="linux", runner=fake_run)
        )

    def test_build_stage_tar_packages_bins_and_units(self) -> None:
        import tarfile

        with tempfile.TemporaryDirectory(prefix="ucstage") as td:
            root = Path(td)
            bdir = root / "build"
            bdir.mkdir()
            for name in provision.REQUIRED_APPLIANCE_BINS:
                (bdir / name).write_bytes(b"ELF")
            tar_path = root / "payload.tar"
            provision.build_stage_tar(bdir, tar_path)
            self.assertTrue(tar_path.is_file())
            self.assertGreater(tar_path.stat().st_size, 0)
            with tarfile.open(tar_path, "r:") as tf:
                names = set(tf.getnames())
            for req in ("bins/uc-print", "platinum.css", "gtk-settings.ini", "user.js", "sheepstation-pdf.ppd"):
                self.assertIn(req, names)
            default_script = provision.render_guest_provision_script(with_3d=False)
            self.assertNotIn("linux-image-arm64-16k", default_script)
            script_3d = provision.render_guest_provision_script(with_3d=True)
            self.assertIn("linux-image-arm64-16k", script_3d)
            self.assertIn('KERNEL=="renderD*|card*"', script_3d)
            with tarfile.open(tar_path, "r:") as tf:
                udev_rules = tf.extractfile("99-virtio-ports.rules").read().decode("utf-8")
                audio_sh = tf.extractfile("unclassic-audio-launch.sh").read().decode("utf-8")
                gtk_ini = tf.extractfile("gtk-settings.ini").read().decode("utf-8")
            self.assertIn('ATTR{name}=="uc.audio"', udev_rules)
            self.assertIn('GROUP="audio"', udev_rules)
            self.assertIn("/dev/virtio-ports/uc.audio", audio_sh)
            self.assertIn("pw-cat --record --target=auto_null", audio_sh)
            self.assertIn("gtk-decoration-layout=:", gtk_ini)
            ff_args = provision.INITIAL_MANIFEST["apps"]["firefox"]["args"]
            self.assertNotIn("-no-remote", ff_args)
            self.assertEqual(ff_args, ["-profile", "{HOME}/profile"])


if __name__ == "__main__":
    unittest.main()
