#!/usr/bin/env python3
"""Focused, directly runnable product HFS+ creation/roundtrip gate."""
import json
import os
import platform
import plistlib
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


def info_entry(image, disk, mount=None):
    """One attachment as macOS 27 reports it for our own attach flags."""
    volume = {"content-hint": "Apple_HFS", "dev-entry": f"{disk}s2"}
    if mount is not None:
        volume["mount-point"] = str(mount)
    return {"diskimages2": False, "hdid-pid": 10746, "image-path": str(image),
            "system-entities": [
                {"content-hint": "Apple_partition_scheme", "dev-entry": disk},
                {"content-hint": "Apple_partition_map", "dev-entry": f"{disk}s1"},
                volume]}


def info_plist(*entries):
    return plistlib.dumps({"framework": "704", "images": list(entries)}).decode()


class NativeHfsPlusOwnershipTest(unittest.TestCase):
    """detach must act on the device that holds our image now, never on a recorded number."""

    STEPS = [
        ["/usr/bin/hdiutil", "detach", "/dev/disk13"],
        ["/usr/bin/hdiutil", "detach", "-force", "/dev/disk13"],
        ["/usr/sbin/diskutil", "unmountDisk", "force", "/dev/disk13"],
        ["/usr/bin/hdiutil", "detach", "/dev/disk13"],
    ]

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.image = self.root / "x.dsk"
        self.mount = self.root / "volume"
        self.state = self.root / "mount.json"

    def ours(self, disk="/dev/disk13", mounted=True):
        return info_entry(self.image, disk, self.mount if mounted else None)

    @staticmethod
    def other(disk):
        return info_entry("/ss-other/y.dmg", disk, "/Volumes/Y")

    def detach(self, recorded, *replies, busy=0, processes="", error="Resource busy"):
        """Run detach against successive `hdiutil info` replies, the last one repeating.

        Returns (error or None, device commands issued, record kept)."""
        self.state.write_text(json.dumps({
            "version": 1, "image": str(self.image), "mountpoint": str(self.mount),
            "device": recorded, "phase": "mounted" if recorded else "attaching"}))
        replies = list(replies)
        issued = []

        def run(argv):
            if argv[0].endswith("/ps"):
                return processes
            if "info" in argv:
                reply = replies.pop(0) if len(replies) > 1 else replies[0]
                if isinstance(reply, Exception):
                    raise reply
                return reply
            issued.append(argv)
            if len(issued) <= busy:
                raise native.NativeHfsError(f"hdiutil: couldn't eject: {error}")
            return ""

        failure = None
        with mock.patch.object(native, "_darwin"), \
                mock.patch.object(native, "_run", side_effect=run):
            try:
                native.detach(self.state)
            except native.NativeHfsError as exc:
                failure = str(exc)
        return failure, issued, self.state.exists()

    def test_detaches_the_device_our_image_is_on_now(self):
        for recorded in ("/dev/disk13", "", "/dev/disk4"):
            with self.subTest(recorded=recorded):
                self.assertEqual(self.detach(recorded, info_plist(self.ours())),
                                 (None, self.STEPS[:1], False))

    def test_recorded_number_reused_by_another_image_is_never_touched(self):
        reattached = info_plist(self.other("/dev/disk4"), self.ours())
        self.assertEqual(self.detach("/dev/disk4", reattached), (None, self.STEPS[:1], False))
        absent = info_plist(self.other("/dev/disk4"))
        self.assertEqual(self.detach("/dev/disk4", absent), (None, [], False))

    def test_nothing_attached_clears_the_record(self):
        for recorded in ("", "/dev/disk4"):
            with self.subTest(recorded=recorded):
                self.assertEqual(self.detach(recorded, info_plist()), (None, [], False))

    def test_unmounted_image_is_ours_only_on_its_recorded_device(self):
        unmounted = info_plist(self.ours(mounted=False))
        self.assertEqual(self.detach("/dev/disk13", unmounted), (None, self.STEPS[:1], False))
        failure, issued, kept = self.detach("/dev/disk4", unmounted)
        self.assertIn("ownership is uncertain", failure)
        self.assertEqual((issued, kept), ([], True))

    def test_uncertain_ownership_touches_nothing_and_keeps_the_record(self):
        elsewhere = info_entry(self.image, "/dev/disk13", "/Volumes/X")
        foreign = info_entry("/ss-other/y.dmg", "/dev/disk9", self.mount)
        for why, reply in {
            "info failed": native.NativeHfsError("hdiutil info failed"),
            "not a plist": "hdiutil: Resource temporarily unavailable",
            "broken xml": "<?xml version='1.0'?><plist><dict>",
            "no images list": plistlib.dumps({}).decode(),
            "mounted elsewhere": info_plist(elsewhere),
            "another image at our mountpoint": info_plist(foreign),
            "attached twice": info_plist(self.ours(), self.ours("/dev/disk14")),
            "attachment without its image": info_plist({"system-entities": []}),
        }.items():
            for recorded in ("", "/dev/disk4"):
                with self.subTest(why=why, recorded=recorded):
                    failure, issued, kept = self.detach(recorded, reply)
                    self.assertIn("ownership is uncertain", failure or "")
                    self.assertEqual((issued, kept), ([], True))

    def test_unfinished_attach_blocks_absence_but_not_ownership(self):
        processes = "/sbin/launchd\n/usr/bin/hdiutil attach -readwrite /x.dsk\n"
        failure, issued, kept = self.detach("", info_plist(), processes=processes)
        self.assertIn("ownership is uncertain", failure or "")
        self.assertEqual((issued, kept), ([], True))
        self.assertEqual(self.detach("", info_plist(self.ours()), processes=processes),
                         (None, self.STEPS[:1], False))
        self.assertEqual(
            self.detach("", info_plist(), processes="vim hdiutil attach\nhdiutil info\n"),
            (None, [], False))

    def test_unlisted_live_mountpoint_blocks_absence(self):
        with mock.patch.object(native, "_mountpoint_is_free", return_value=False, create=True):
            failure, issued, kept = self.detach("", info_plist())
        self.assertIn("ownership is uncertain", failure or "")
        self.assertEqual((issued, kept), ([], True))

    def test_busy_device_escalates_in_bounded_steps(self):
        # hdiutil was measured to drop the mountpoint while it kept the busy device.
        unmounted = info_plist(self.ours(mounted=False))
        for recorded in ("/dev/disk13", ""):
            with self.subTest(recorded=recorded):
                self.assertEqual(self.detach(recorded, info_plist(self.ours()), busy=1),
                                 (None, self.STEPS[:2], False))
                self.assertEqual(
                    self.detach(recorded, info_plist(self.ours()), unmounted, busy=2),
                    (None, self.STEPS, False))
        failure, issued, kept = self.detach("/dev/disk13", info_plist(self.ours()), busy=3)
        self.assertIn("ownership is uncertain", failure)
        self.assertEqual((issued, kept), (self.STEPS[:3], True))

    def test_non_busy_detach_error_is_not_forced(self):
        failure, issued, kept = self.detach("/dev/disk13", info_plist(self.ours()), busy=1,
                                            error="permission denied")
        self.assertIn("permission denied", failure)
        self.assertEqual((issued, kept), (self.STEPS[:1], True))

    def test_each_escalation_step_needs_fresh_proof(self):
        ours = info_plist(self.ours())
        for why, lost, gone in (
                ("number reused", info_plist(self.other("/dev/disk13")), True),
                ("image moved", info_plist(self.ours("/dev/disk14")), False),
                ("info failed", native.NativeHfsError("hdiutil info failed"), False)):
            for held in (1, 2, 3):
                with self.subTest(why=why, held=held):
                    failure, issued, kept = self.detach(
                        "/dev/disk13", *[ours] * held, lost, busy=2)
                    self.assertEqual(issued, self.STEPS[:held])
                    self.assertEqual((failure is None, kept), (gone, not gone))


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
                "import plistlib,sys;sys.stdout.buffer.write(plistlib.dumps({'images':[{'image-path':sys.argv[1],'system-entities':[{'dev-entry':'/dev/disk77'},{'dev-entry':'/dev/disk77s2','mount-point':sys.argv[2]}]}]}))",
                str(image.resolve()), str(mount.resolve())], capture_output=True, check=True, timeout=120).stdout.decode()
            calls = []
            def run(argv):
                calls.append(argv)
                return plist if "info" in argv else ""
            with mock.patch.object(native, "_darwin"), mock.patch.object(native, "_run", side_effect=run):
                native.detach(state)
            self.assertIn(["/usr/bin/hdiutil", "detach", "/dev/disk77"], calls)
            self.assertFalse(state.exists())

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
                if "info" in argv:
                    return info_plist(info_entry(image.resolve(), "/dev/disk91",
                                                 (root / "volume").resolve()))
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
                 "import plistlib,sys;sys.stdout.buffer.write(plistlib.dumps({'images':[{'image-path':sys.argv[1],'system-entities':[{'dev-entry':'/dev/disk88'}]}]}))",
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
