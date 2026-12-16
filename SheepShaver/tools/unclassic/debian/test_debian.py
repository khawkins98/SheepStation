#!/usr/bin/env python3
"""Host unit tests for Debian 13 appliance provisioning helpers."""

from __future__ import annotations

from pathlib import Path
import tempfile
import unittest

import provision


class DebianApplianceTests(unittest.TestCase):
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
            self.assertIn("grep -v -- '-16k$'", default_script)
            script_3d = provision.render_guest_provision_script(with_3d=True)
            self.assertIn("linux-image-arm64-16k", script_3d)
            self.assertIn('KERNEL=="renderD*|card*"', script_3d)
            self.assertIn("vmlinuz-16k", script_3d)
            self.assertIn("grep -v -- '-16k$'", script_3d)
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
