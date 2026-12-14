"""Host-only Gallery metadata, virtio-blk staging, and Mac drain checks."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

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

    def test_linux_args_attaches_block_aligned_tar_disks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            boot = root / "boot"
            assets = root / "assets"
            work = root / "work"
            boot.mkdir()
            assets.mkdir()
            work.mkdir()
            (boot / "vmlinuz-virt").write_bytes(b"k")
            (boot / "initramfs-virt").write_bytes(b"i")
            for name in ("repo.tar", "helper.tar", "site.tar"):
                (assets / name).write_bytes(b"\x00" * 512)
            with (
                patch.object(run, "KERNEL", run.hashlib.sha256(b"k").hexdigest()),
                patch.object(run, "INITRD", run.hashlib.sha256(b"i").hexdigest()),
            ):
                cmd = run.linux_args(boot, work, False, None, assets, True)
            joined = " ".join(str(x) for x in cmd)
            for name in ("repo", "helper", "site"):
                self.assertIn(f"virtio-blk-pci,drive={name}", joined)


if __name__ == "__main__":
    unittest.main()
