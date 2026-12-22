#!/usr/bin/env python3
"""Focused, directly runnable product HFS+ creation/roundtrip gate."""
import json
import os
import platform
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from unittest import mock
import importlib.util
from pathlib import Path

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import media

TOOLS = Path(__file__).resolve().parents[1]
HELPER = TOOLS / "core/native-hfsplus.py"

SPEC = importlib.util.spec_from_file_location("native_hfsplus", HELPER)
native = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(native)


def product_fixture(path, *, ddm_size=512, ddm_blocks=64, replicated_counts=None,
                    hfs_status=0x20, hfs_type=b"Apple_HFS",
                    free_start=48, free_blocks=16, free_type=b"Apple_Free",
                    map_start=1, map_type=b"Apple_partition_map",
                    header=b"H+", attributes=0):
    """Write the smallest synthetic image that exercises verify's whole APM contract."""
    count = 3
    image = bytearray(64 * 512)
    struct.pack_into(">2sHI", image, 0, b"ER", ddm_size, ddm_blocks)
    parts = [
        (1, count, map_start, count, map_type, 0),
        (2, count, 8, 40, hfs_type, hfs_status),
        (3, count, free_start, free_blocks, free_type, 0x20),
    ]
    for index, map_count, start, blocks, ptype, status in parts:
        offset = index * 512
        image[offset:offset + 2] = b"PM"
        struct.pack_into(">III", image, offset + 4,
                         (replicated_counts or {}).get(index, map_count), start, blocks)
        image[offset + 48:offset + 48 + len(ptype)] = ptype
        struct.pack_into(">I", image, offset + 0x58, status)
    header_offset = (8 + 2) * 512
    image[header_offset:header_offset + 2] = header
    struct.pack_into(">I", image, header_offset + 4, attributes)
    path.write_bytes(image)


class NativeHfsPlusFaultTest(unittest.TestCase):
    def test_native_build_lock_serializes_concurrent_builds(self):
        active = 0
        peak = 0
        guard = threading.Lock()
        barrier = threading.Barrier(2)

        def contender():
            nonlocal active, peak
            barrier.wait()
            with native._native_build_lock():
                with guard:
                    active += 1
                    peak = max(peak, active)
                time.sleep(0.05)
                with guard:
                    active -= 1

        threads = [threading.Thread(target=contender) for _ in range(2)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(peak, 1)

    def test_missing_token_leaves_restart_recovery_identity(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); image = root / "disk.img"; product_fixture(image)
            state = root / "private" / "mount.json"
            with mock.patch.object(native, "_darwin"), mock.patch.object(
                    native, "_run", return_value="Apple_HFS mounted without device token"):
                with self.assertRaisesRegex(native.NativeHfsError, "ownership is uncertain"):
                    native.attach(image, state)
            record = json.loads(state.read_text())
            self.assertEqual(record["image"], str(image.resolve()))
            self.assertEqual(record["mountpoint"], str((state.parent / "volume").resolve()))
            self.assertEqual(record["phase"], "attaching")

    def test_restart_recovers_exact_device_from_image_and_mountpoint(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); image = root / "disk.img"; mount = root / "volume"
            state = root / "mount.json"
            state.write_text(json.dumps({"version": 1, "image": str(image.resolve()),
                                         "mountpoint": str(mount.resolve()), "device": "",
                                         "phase": "attaching"}))
            plist = subprocess.run(["/usr/bin/python3", "-c",
                "import plistlib,sys;sys.stdout.buffer.write(plistlib.dumps({'images':[{'image-path':[sys.argv[1]],'system-entities':[{'dev-entry':'/dev/disk77'},{'dev-entry':'/dev/disk77s2','mount-point':sys.argv[2]}]}]}))",
                str(image.resolve()), str(mount.resolve())], capture_output=True, check=True, timeout=120).stdout.decode()
            calls = []
            def run(argv):
                calls.append(argv)
                return plist if "info" in argv else ""
            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run):
                native.detach(state)
            self.assertIn(["/usr/bin/hdiutil", "detach", "/dev/disk77"], calls)
            self.assertFalse(state.exists())

    def test_exact_busy_device_uses_bounded_forced_detach(self):
        calls = []

        def run(argv):
            calls.append(argv)
            if argv == ["/usr/bin/hdiutil", "detach", "/dev/disk77"]:
                raise native.NativeHfsError("hdiutil: couldn't eject disk77 - Resource busy")
            return ""

        with mock.patch.object(native, "_run", side_effect=run):
            native._detach_exact_device("/dev/disk77")
        self.assertEqual(calls, [
            ["/usr/bin/hdiutil", "detach", "/dev/disk77"],
            ["/usr/bin/hdiutil", "detach", "-force", "/dev/disk77"],
        ])

    def test_non_busy_detach_error_is_not_forced(self):
        calls = []

        def run(argv):
            calls.append(argv)
            raise native.NativeHfsError("permission denied")

        with mock.patch.object(native, "_run", side_effect=run), \
                self.assertRaisesRegex(native.NativeHfsError, "permission denied"):
            native._detach_exact_device("/dev/disk77")
        self.assertEqual(calls, [["/usr/bin/hdiutil", "detach", "/dev/disk77"]])

    def test_repeated_busy_device_is_unmounted_then_detached_exactly(self):
        calls = []

        def run(argv):
            calls.append(argv)
            if argv[:3] == ["/usr/bin/hdiutil", "detach", "-force"]:
                raise native.NativeHfsError("Resource busy")
            if argv == ["/usr/bin/hdiutil", "detach", "/dev/disk77"] and len(calls) == 1:
                raise native.NativeHfsError("Resource busy")
            return ""

        with mock.patch.object(native, "_run", side_effect=run):
            native._detach_exact_device("/dev/disk77")
        self.assertEqual(calls, [
            ["/usr/bin/hdiutil", "detach", "/dev/disk77"],
            ["/usr/bin/hdiutil", "detach", "-force", "/dev/disk77"],
            ["/usr/sbin/diskutil", "unmountDisk", "force", "/dev/disk77"],
            ["/usr/bin/hdiutil", "detach", "/dev/disk77"],
        ])

    def test_state_write_and_detach_failure_retains_identity(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); image = root / "disk.img"; product_fixture(image)
            state = root / "private" / "mount.json"
            def run(argv):
                if "attach" in argv: return "/dev/disk88 Apple_HFS"
                raise native.NativeHfsError("injected exact-device detach failure")
            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run), \
                    mock.patch.dict(os.environ, {"NS_NATIVE_HFSPLUS_FAULT": "state-write"}):
                with self.assertRaisesRegex(native.NativeHfsError, "ownership is uncertain"):
                    native.attach(image, state)
            self.assertEqual(json.loads(state.read_text())["image"], str(image.resolve()))

    def test_copy_and_detach_failure_keeps_cleanup_uncertainty_and_recovery_media(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); source = root / "source"; source.mkdir()
            image = root / "disk.img"
            calls = []
            def create(path, _size, _name):
                path.write_bytes(b"product")
            def run(argv):
                calls.append(argv)
                if "attach" in argv:
                    return "/dev/disk91 Apple_HFS"
                if "ditto" in argv:
                    raise native.NativeHfsError("injected copy failure")
                if "detach" in argv:
                    raise native.NativeHfsError("injected exact-device detach failure")
                return ""
            with mock.patch.object(native, "create", side_effect=create), \
                    mock.patch.object(native, "verify"), \
                    mock.patch.object(native, "_darwin"), \
                    mock.patch.object(native, "_run", side_effect=run):
                with self.assertRaisesRegex(native.NativeHfsError, "ownership is uncertain"):
                    native.build(source, image, 32768, "Work Disk")
            state = image.parent / f".{image.name}.native-mount.json"
            self.assertTrue(image.exists(), "the recovery image must not be unlinked")
            self.assertEqual(json.loads(state.read_text())["device"], "/dev/disk91")
            self.assertTrue(any(Path(call[0]).name == "ditto" for call in calls))
            self.assertTrue(any("detach" in call for call in calls))

    def test_failed_attach_without_attachment_unlinks_state(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); image = root / "disk.img"; product_fixture(image)
            state = root / "private" / "mount.json"
            empty_plist = subprocess.run(
                ["/usr/bin/python3", "-c",
                 "import plistlib,sys;sys.stdout.buffer.write(plistlib.dumps({'images':[]}))"],
                capture_output=True, check=True, timeout=60,
            ).stdout.decode()
            def run(argv):
                if "attach" in argv:
                    raise native.NativeHfsError("Resource temporarily unavailable")
                return empty_plist
            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run):
                with self.assertRaisesRegex(native.NativeHfsError, "Resource temporarily unavailable"):
                    native.attach(image, state)
            self.assertFalse(state.exists())

    def test_failed_attach_with_live_attachment_retains_state(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp); image = root / "disk.img"; product_fixture(image)
            state = root / "private" / "mount.json"
            live_plist = subprocess.run(
                ["/usr/bin/python3", "-c",
                 "import plistlib,sys;sys.stdout.buffer.write(plistlib.dumps({'images':[{'image-path':[sys.argv[1]],'system-entities':[{'dev-entry':'/dev/disk88'}]}]}))",
                 str(image.resolve())],
                capture_output=True, check=True, timeout=60,
            ).stdout.decode()
            def run(argv):
                if "attach" in argv:
                    raise native.NativeHfsError("post-attach parse error")
                return live_plist
            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run):
                with self.assertRaisesRegex(native.NativeHfsError, "post-attach parse error"):
                    native.attach(image, state)
            self.assertTrue(state.exists())


class NativeHfsPlusVerifyTest(unittest.TestCase):
    def verify_fixture(self, **changes):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        image = Path(temporary.name) / "fixture.img"
        product_fixture(image, **changes)
        return image

    def test_complete_product_fixture_is_accepted(self):
        native.verify(self.verify_fixture())

    def test_short_ddm_count_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "DDM does not describe"):
            native.verify(self.verify_fixture(ddm_blocks=63))

    def test_non_512_ddm_block_size_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "DDM does not describe"):
            native.verify(self.verify_fixture(ddm_size=1024))

    def test_bad_partition_map_self_entry_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "self-entry"):
            native.verify(self.verify_fixture(map_type=b"Apple_Free"))

    def test_replicated_map_count_mismatch_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "entry 2 disagrees"):
            native.verify(self.verify_fixture(replicated_counts={2: 2}))

    def test_out_of_bounds_entry_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "outside the media"):
            native.verify(self.verify_fixture(free_start=63, free_blocks=2))

    def test_overlapping_entry_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "entries 2 and 3 overlap"):
            native.verify(self.verify_fixture(free_start=47, free_blocks=17))

    def test_locked_hfs_partition_is_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "partition is locked"):
            native.verify(self.verify_fixture(hfs_status=0))

    def test_multiple_hfs_partitions_are_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "exactly one Apple_HFS"):
            native.verify(self.verify_fixture(free_type=b"Apple_HFS"))

    def test_hfsx_and_journaled_hfsplus_are_rejected(self):
        with self.assertRaisesRegex(native.NativeHfsError, "HFSX"):
            native.verify(self.verify_fixture(header=b"HX"))
        with self.assertRaisesRegex(native.NativeHfsError, "journaled"):
            native.verify(self.verify_fixture(attributes=0x2000))

    def test_attach_rejects_before_publishing_recovery_state(self):
        image = self.verify_fixture(header=b"BD")
        state = image.parent / "private" / "mount.json"
        with mock.patch.object(native, "_darwin"):
            with self.assertRaisesRegex(native.NativeHfsError, r"not HFS\+"):
                native.attach(image, state)
        self.assertFalse(state.exists())


@unittest.skipUnless(platform.system() == "Darwin", "native HFS+ product path is macOS-only")
class NativeHfsPlusTest(unittest.TestCase):
    def run_helper(self, *args):
        return subprocess.run(["/usr/bin/python3", str(HELPER), *map(str, args)],
                              text=True, capture_output=True, check=True, timeout=120)

    def test_shape_and_metadata_roundtrip(self):
        with tempfile.TemporaryDirectory(prefix="newsheep-native-hfsplus-test-") as temp:
            root = Path(temp)
            source = root / "source"
            nested = source / "Nested"
            nested.mkdir(parents=True)
            long_name = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789x"
            original = nested / long_name
            original.write_bytes(b"data-fork")
            Path(f"{original}/..namedfork/rsrc").write_bytes(b"resource-fork")
            finder = bytes.fromhex("4150504c4d414353" + "00" * 24)  # APPL/MACS
            subprocess.run(["/usr/bin/xattr", "-wx", "com.apple.FinderInfo",
                            finder.hex(), str(original)], check=True, timeout=60)

            image = root / "product.img"
            self.run_helper("build", "--source", source, "--image", image,
                            "--size", 32 * 1024 * 1024, "--name", "NS1018")
            info = media.inspect(image)
            self.assertEqual(info.kind, "apm-hfsplus-data")
            self.assertEqual(info.partition_index, 2)  # entry 1 is the APM self-entry

            state = root / "mount.json"
            self.run_helper("attach", "--image", image, "--state", state)
            mounted = root / "volume"
            arrived = mounted / "Nested" / long_name
            self.assertEqual(arrived.read_bytes(), b"data-fork")
            self.assertEqual(Path(f"{arrived}/..namedfork/rsrc").read_bytes(), b"resource-fork")
            actual_finder = subprocess.run(
                ["/usr/bin/xattr", "-px", "com.apple.FinderInfo", str(arrived)],
                text=True, capture_output=True, check=True, timeout=60).stdout
            self.assertEqual(bytes.fromhex(actual_finder), finder)

            # Desktop DB/DF are guest-owned controls: a host edit and nested deletion
            # must not disturb them or flatten the rest of the tree.
            (mounted / "Desktop DB").write_bytes(b"db-control")
            (mounted / "Desktop DF").write_bytes(b"df-control")
            arrived.unlink()
            (nested_on_volume := mounted / "Nested").rmdir()
            self.run_helper("detach", "--state", state)

            self.run_helper("attach", "--image", image, "--state", state)
            self.assertFalse((root / "volume" / "Nested").exists())
            self.assertEqual((root / "volume" / "Desktop DB").read_bytes(), b"db-control")
            self.assertEqual((root / "volume" / "Desktop DF").read_bytes(), b"df-control")
            self.run_helper("detach", "--state", state)

    def test_wrapped_ata_hfsplus_exchange_disk_verifies_and_attaches_with_raw_class(self):
        import sys
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "exchange.dsk"
            product_fixture(image)
            state = root / "state.json"
            calls = []

            def run(argv):
                calls.append(argv)
                return "/dev/disk99\tApple_partition_map\n/dev/disk99s6\tApple_HFS\t/tmp/vol\n"

            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run):
                native.attach(image, state)
            attach_cmd = calls[0]
            self.assertEqual(attach_cmd[:4], ["/usr/bin/hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage"])

        if sys.platform != "darwin" or not Path("/usr/bin/hdiutil").is_file():
            self.skipTest("native HFS+ exchange roundtrip requires macOS hdiutil")
        import apm, ata_driver
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            spud = root / "spud.dsk"
            wrapped = root / "exchange.dsk"
            self.run_helper("create", "--image", spud, "--size", 4 * 1024 * 1024,
                            "--name", "NewSheep Exchange")
            spud_info = media.inspect(spud)
            hfs_bytes = spud.read_bytes()[spud_info.hfs_start * 512:
                                         (spud_info.hfs_start + spud_info.hfs_blocks) * 512]
            prefix = apm.synthetic_apm_prefix(
                spud_info.hfs_blocks, ata_driver.driver_image(), writable=True,
                name="NewSheep Exchange", exact_ddm_count=True)
            wrapped.write_bytes(prefix + hfs_bytes + (b"\0" * (16 * 512)))
            self.run_helper("verify", "--image", wrapped)
            info = media.inspect(wrapped)
            self.assertEqual(info.kind, "apm-hfsplus-ata")
            self.assertTrue(info.has_ata_driver)

            state = root / "mount.json"
            self.run_helper("attach", "--image", wrapped, "--state", state)
            try:
                payload = root / "volume" / "exchange-note.txt"
                payload.write_bytes(b"roundtrip over CRawDiskImage\n")
                self.assertEqual(payload.read_bytes(), b"roundtrip over CRawDiskImage\n")
            finally:
                self.run_helper("detach", "--state", state)


if __name__ == "__main__":
    unittest.main()
