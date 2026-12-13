"""Offline acceptance for the clean-room ATA boot driver (#365)."""

import hashlib
import struct
import unittest

import apm
import ata_driver


def identify_wire_bytes_are_removable(word0):
    """Mirror the 68k driver's direct test of ATA word 0's low wire byte."""
    wire = struct.pack("<H", word0)
    return bool(wire[0] & 0x80)


def bare_hfs(blocks=32):
    """Small deterministic HFS-shaped fixture; payload bytes are deliberately nonzero."""
    out = bytearray((i * 37 + 11) & 0xFF for i in range(blocks * apm.BS))
    struct.pack_into(">H", out, 0, apm.LK)
    struct.pack_into(">H", out, 2 * apm.BS, apm.BD)
    out[2 * apm.BS + 0x24] = 4
    out[2 * apm.BS + 0x25:2 * apm.BS + 0x29] = b"Test"
    struct.pack_into(">I", out, 2 * apm.BS + 0x5C, 2)
    return bytes(out)


class DriverArtifactCase(unittest.TestCase):
    def test_driver_history(self):
        # Pin the ordered history through #70, including today's driver when
        # it eventually becomes stale. Appending a release preserves this pin.
        history = "".join(ata_driver.PADDED_IDENTITIES[:5]).encode()
        self.assertEqual(hashlib.sha256(history).hexdigest(),
                         "f9445a6f71510b716ae058fd7f731932587b2a4be8e8ce9ccfd7cc45e781fad4")
        self.assertEqual(hashlib.sha256(ata_driver.padded_driver_image()).hexdigest(),
                         ata_driver.PADDED_IDENTITIES[-1])

    def test_only_historical_drivers_can_be_retired(self):
        import contextlib
        import io
        from unittest import mock
        import gen_ata_overlay

        history = ata_driver.PADDED_IDENTITIES
        for digest in (history[-1], "0" * 64):
            with mock.patch.object(ata_driver, "COPY_ONLY_IDENTITIES", {digest}), \
                    self.assertRaisesRegex(ValueError, "only historical"):
                gen_ata_overlay.emit()
        with mock.patch.object(ata_driver, "COPY_ONLY_IDENTITIES", set(history[:-1])), \
                contextlib.redirect_stdout(io.StringIO()) as header:
            gen_ata_overlay.emit()
        for digest in history:
            self.assertNotIn(digest, header.getvalue())

    def test_file_overlay_matches_refresh(self):
        import contextlib
        import os
        from pathlib import Path
        import subprocess
        import tempfile
        from unittest import mock

        import gen_ata_overlay
        from sheeplib import media

        tools = Path(__file__).resolve().parent
        # Build a shorter, checksum-valid stand-in. Never ship a synthetic
        # hash in the production allowlist or depend on a historical image.
        old = b"NewSheep clean-room ATA driver".ljust(6 * 512, b"!")
        digest = hashlib.sha256(old).hexdigest()
        disk = apm.wrap_hfs_with_driver(bare_hfs(), old)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, dst, exe = root / "disk", root / "copy", root / "fixture"
            src.write_bytes(disk)
            with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", {digest}):
                media.refresh_generated_driver(src, dst)
            retired = old[:-1] + b"?"
            retired_hash = hashlib.sha256(retired).hexdigest()
            ledger = (digest, retired_hash, *ata_driver.PADDED_IDENTITIES)
            with mock.patch.object(ata_driver, "PADDED_IDENTITIES", ledger), \
                    mock.patch.object(ata_driver, "COPY_ONLY_IDENTITIES", {retired_hash}), \
                    (root / "ata_overlay_data.h").open("w") as out, contextlib.redirect_stdout(out):
                gen_ata_overlay.emit()
            subprocess.run(["c++", "-std=c++11", "-DMACHINE_PROFILE_STANDALONE_TEST",
                            "-DSS_ATA_OVERLAY", "-I", tmp, "-I../src/include",
                            "-I../../shared/include", "-include", "cstdint", "-include", "cstring",
                            "-include", "cstdlib", "-include", "cstdio", "-include", "cassert",
                            "ata_overlay_fixture.cpp", "../src/machine/dev_atapi.cpp", "-o", exe],
                           cwd=tools, check=True, timeout=120)

            def check(data, enabled=None, active=False):
                src.write_bytes(data)
                env = os.environ.copy()
                env.pop("NS_ATA_DRIVER_OVERLAY", None)
                if enabled is not None:
                    env["NS_ATA_DRIVER_OVERLAY"] = str(int(enabled))
                if enabled is None:
                    self.assertEqual(media.overlay_eligible(src, digest), active)
                subprocess.run([exe, src, dst if active else src, str(int(active))],
                               check=True, timeout=15, env=env)
                expected = bytearray(data)
                if active:
                    expected[63*512:65*512] = b"*" * 1024
                    expected[128*512:129*512] = b"*" * 512
                self.assertEqual(src.read_bytes(), expected)

            check(disk, enabled=False)
            check(disk, active=True)
            check(disk, enabled=True, active=True)
            check(dst.read_bytes())
            check(apm.wrap_hfs_with_driver(bare_hfs(), retired))
            check(apm.wrap_hfs_with_driver(bare_hfs(), old[:-1] + b"~"))
            for offset in (16, 32, 1024 + 116, 6*512 + 8, 7*512 + 12, 70*512):
                malformed = bytearray(disk)
                malformed[offset] ^= 1
                check(malformed)
            graft, _ = apm.graft_hfs(disk, bare_hfs(), reuse_free=True)
            src.write_bytes(graft)
            with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", {digest}):
                media.refresh_generated_driver(src, dst, force=True)
            check(graft, active=True)
            malformed = bytearray(graft)
            malformed[7*512 + 11] ^= 1
            check(malformed)

    def test_committed_payload_is_reproducible_from_source(self):
        committed = ata_driver.driver_image()
        rebuilt = ata_driver.assemble()
        self.assertEqual(rebuilt, committed)
        self.assertEqual(hashlib.sha256(committed).hexdigest(), ata_driver.DRIVER_SHA256)

    def test_entry_points_and_standard_driver_header(self):
        info = ata_driver.inspect_driver(ata_driver.driver_image())
        self.assertEqual(info["primary_entry"], 0)
        self.assertEqual(info["secondary_entry"], 8)
        self.assertEqual(
            struct.unpack_from(">H", ata_driver.driver_image(), 6)[0], 0xD0D1
        )
        self.assertEqual(info["name"], ".ATADisk")
        self.assertTrue(info["read"])
        self.assertTrue(info["write"])
        self.assertTrue(info["control"])
        self.assertTrue(info["status"])
        for key in ("open", "prime", "control", "status", "close"):
            self.assertLess(info[key], len(ata_driver.driver_image()))

    def test_assembled_driver_advertises_driver_gestalt(self):
        rebuilt = ata_driver.assemble()

        # The installed DCE flags include Driver Gestalt and Event Manager time.
        install = bytes.fromhex("303c6f24")
        legacy_install = bytes.fromhex("303c6f20")
        self.assertEqual(rebuilt.count(install), 1)
        self.assertNotIn(legacy_install, rebuilt)
        self.assertEqual(ata_driver.DRIVER_GESTALT_ENABLE_MASK, 0x0004)
        self.assertEqual(ata_driver.INSTALLED_DCE_FLAGS, 0x6F24)

        source = ata_driver.SOURCE.read_text()
        self.assertIn("kDriverGestaltEnableMask, 0x0004", source)
        self.assertIn(
            "kDCEFlagsOpen | kDriverGestaltEnableMask", source
        )

        # The ordinary driver-header capabilities remain advertised.
        info = ata_driver.inspect_driver(rebuilt)
        self.assertEqual(struct.unpack_from(">H", rebuilt, info["header"])[0], 0x6F00)
        for capability in ("read", "write", "control", "status"):
            self.assertTrue(info[capability])

    def test_assembled_driver_retains_real_gestalt_dispatch_and_cases(self):
        rebuilt = ata_driver.assemble()
        expected_unique_instructions = {
            "csCode=43": bytes.fromhex("0c40002b"),
            "intf": bytes.fromhex("0c80696e7466"),
            "dvrf": bytes.fromhex("0c8064767266"),
            "boot": bytes.fromhex("0c80626f6f74"),
        }
        for label, instruction in expected_unique_instructions.items():
            with self.subTest(label=label):
                self.assertEqual(rebuilt.count(instruction), 1)

        # Match the admitted Apple ATA driver's observed contract: StartLib's
        # 'ofpt' query gets statusErr and falls back to the packed 'boot'
        # response, preserving the one-based APM index rather than incrementing
        # an already one-based value.
        self.assertNotIn(bytes.fromhex("0c806f667074"), rebuilt)
        self.assertNotIn(bytes.fromhex("0c806f666274"), rebuilt)

    def test_startlib_driver_gestalt_admission_replay(self):
        self.assertFalse(
            ata_driver.startlib_admits_driver_gestalt(
                ata_driver.LEGACY_DCE_FLAGS
            )
        )
        self.assertTrue(
            ata_driver.startlib_admits_driver_gestalt(
                ata_driver.INSTALLED_DCE_FLAGS
            )
        )
        self.assertFalse(
            ata_driver.startlib_admits_driver_gestalt(
                ata_driver.LEGACY_DCE_FLAGS | 0x0008
            )
        )

    def test_payload_has_clean_room_identity_marker(self):
        self.assertIn(b"NewSheep clean-room ATA driver", ata_driver.driver_image())

    def test_prime_chunks_device_manager_requests_to_ata_sector_limit(self):
        source = ata_driver.SOURCE.read_text()
        self.assertIn("prime_chunk:", source)
        self.assertIn("cmpi.l  #255,%d4", source)
        self.assertIn("move.l  #255,%d4", source)
        self.assertIn("sub.l   %d1,%d6", source)
        self.assertIn("bne.w   prime_chunk", source)

    def test_driver_supports_startlib_physical_partition_map_reads(self):
        source = ata_driver.SOURCE.read_text()
        self.assertIn("cmpi.w  #17,%d0", source)
        self.assertIn("control_physical_io:", source)
        self.assertIn("tst.w   raw_io_enabled(%pc)", source)
        self.assertIn("lea     raw_io_enabled(%pc),%a3", source)

    def test_driver_publishes_and_selects_multiple_hfs_partitions(self):
        source = ata_driver.SOURCE.read_text()
        self.assertIn(".equ    kMaxDrives,         4", source)
        self.assertIn("install_build_drive:", source)
        self.assertIn("install_post_event:", source)
        self.assertIn("select_drive_record:", source)
        self.assertIn("install_snapshots:", source)
        self.assertIn("drive_records:", source)

    def test_master_and_slave_use_disjoint_device_manager_identities(self):
        source = ata_driver.SOURCE.read_text()
        self.assertIn("kMasterRefNum,      -54", source)
        self.assertIn("kMasterDriveNum,    8", source)
        self.assertIn("kSlaveRefNum,       -55", source)
        self.assertIn("kSlaveDriveNum,     9", source)
        self.assertIn("move.w  install_refnum(%pc),48(%a2)", source)
        self.assertIn("move.w  install_drive_base(%pc),%d0", source)
        self.assertIn("bne.s   install_leave_boot_drive", source)

    def test_event_manager_announces_slave_after_startup(self):
        source = ata_driver.SOURCE.read_text()
        self.assertIn("kDriverNeedTimeMask, 0x2000", source)
        self.assertIn("cmpi.w  #65,%d0", source)
        self.assertIn("control_announce:", source)
        self.assertIn("andi.w  #0xdfff,4(%a5)", source)

    def test_identify_classifies_and_executes_removable_eject(self):
        source = ata_driver.SOURCE.read_text()
        # The Device Manager record is Finder's authoritative media-kind input;
        # copy the real IDENTIFY bit rather than assuming every ATA slave is ejectable.
        self.assertIn("identify_device_kind:", source)
        self.assertIn("move.b  #0xec,79(%a2)", source)
        self.assertIn("btst    #7,(%a4)", source)
        self.assertIn("tst.b   install_removable(%pc)", source)
        self.assertIn("move.b  #1,stDiskInPlace(%a6)", source)
        self.assertIn("control_eject:", source)
        self.assertIn("move.b  #0xed,79(%a2)", source)
        self.assertIn("control_eject_clear_records:", source)

    def test_identify_wire_byte_classifies_removable_not_fixed(self):
        self.assertTrue(identify_wire_bytes_are_removable(0x0080))
        self.assertFalse(identify_wire_bytes_are_removable(0x0040))


class SyntheticDiskCase(unittest.TestCase):
    def test_wraps_bare_hfs_with_one_first_driver(self):
        hfs = bare_hfs()
        disk = apm.wrap_hfs_with_driver(hfs, ata_driver.driver_image(), writable=False)
        drivers = apm.parse_drivers(disk)
        self.assertEqual(
            [(d.block, d.size_blocks, d.dtype) for d in drivers],
            [(apm.SYNTH_DRIVER_START, len(ata_driver.padded_driver_image()) // apm.BS, 0x0701)],
        )
        _, parts = apm.parse(disk)
        self.assertEqual([p.type for p in parts],
                         ["Apple_partition_map", "Apple_Driver_ATA",
                          "Apple_Free", "Apple_Free", "Apple_Free",
                          "Apple_HFS", "Apple_Free"])
        self.assertEqual(next(p.idx for p in parts if p.type == "Apple_HFS"), 6)

    def test_driver_boot_metadata_matches_generated_payload(self):
        disk = apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image())
        driver = apm.parse_drivers(disk)[0]
        fields = apm.driver_boot_fields(disk, 2)
        image = disk[driver.block * apm.BS:(driver.block + driver.size_blocks) * apm.BS]
        self.assertEqual(fields["boot_size"], len(image))
        self.assertEqual(fields["boot_cksum"], apm.boot_cksum(image))
        self.assertEqual(fields["processor"], "68000")

    def test_hfs_payload_is_preserved_exactly(self):
        hfs = bare_hfs()
        disk = apm.wrap_hfs_with_driver(hfs, ata_driver.driver_image())
        _, parts = apm.parse(disk)
        part = next(p for p in parts if p.type == "Apple_HFS")
        got = disk[part.start * apm.BS:part.start * apm.BS + len(hfs)]
        self.assertEqual(got, hfs)

    def test_locked_is_default_and_writable_is_explicit(self):
        locked = apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image())
        writable = apm.wrap_hfs_with_driver(
            bare_hfs(), ata_driver.driver_image(), writable=True
        )
        self.assertFalse(next(p for p in apm.parse(locked)[1] if p.type == "Apple_HFS").writable)
        self.assertTrue(next(p for p in apm.parse(writable)[1] if p.type == "Apple_HFS").writable)

    def test_output_does_not_depend_on_donor_bytes(self):
        hfs = bare_hfs()
        first = apm.wrap_hfs_with_driver(hfs, ata_driver.driver_image())
        second = apm.wrap_hfs_with_driver(hfs, ata_driver.driver_image())
        self.assertEqual(first, second)


class AssembleTimeoutTests(unittest.TestCase):
    def test_assemble_passes_timeout_and_propagates_timeout_expired(self):
        from unittest.mock import patch
        with patch.object(ata_driver, "_tool", return_value="/usr/bin/fake-tool"):
            with patch.object(
                ata_driver.subprocess,
                "run",
                side_effect=ata_driver.subprocess.TimeoutExpired(["as"], 60),
            ) as run_mock:
                with self.assertRaises(ata_driver.subprocess.TimeoutExpired):
                    ata_driver.assemble()
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
