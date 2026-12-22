"""Tests for the driver-partition half of apm.py (#365 research).

The ROM's `.ATALoad` finds drivers via the block-0 Driver Descriptor Record, loads `pmBootSize`
bytes of each, and validates the image against `pmBootCksum`. #365 wants to SYNTHESISE that
container so a user can boot from a bare HFS image with no Apple disk utility and no donor — this
file pins the part we can already generate.

Two tiers, on purpose:
  * algorithm + container tests use synthetic data, so they run in CI with no assets;
  * a round-trip test against the real 9.2.1 boot disk runs only where that disk exists, and is
    the strongest evidence we have (it reproduces Apple's own container byte-for-byte).

Run: python3 -m unittest test_apm_driver  (from SheepShaver/tools/)
"""

import struct
import unittest
from pathlib import Path

import apm

# The canonical boot disk is proprietary and absent from CI; asset-dependent tests skip.
REAL_DISK = Path("/Users/Shared/macemu/q314-bootable-ata-locked-20260723.dsk")

# Measured on that disk, 2026-07-25. Kept as literals so the expectation survives even if the
# asset does not: the loader partition and the .ATADisk partition respectively.
REAL_DRIVERS = [(64, 21, 0x0701), (118, 34, 0xf8ff)]
REAL_CKSUMS = {2: 0xE4EE, 3: 0xCA71}
REAL_BOOT_SIZES = {2: 10752, 3: 17408}


class BootCksumCase(unittest.TestCase):
    """The algorithm: add each byte, THEN rotate the 16-bit accumulator left."""

    def test_known_vectors(self):
        # Synthetic, so this runs anywhere. Regenerating these by hand is the check that the
        # add-then-rotate ORDER has not been silently swapped.
        for data, expected in (
            (b"", 0x0000),
            (b"\x01", 0x0002),
            (bytes(4), 0x0000),
            (b"\xff", 0x01FE),
            (b"abc", 0x0556),
            (bytes(range(256)), 0xC1FF),
            (b"\x01" * 16, 0xFFFF),
        ):
            with self.subTest(data=data[:8], n=len(data)):
                self.assertEqual(apm.boot_cksum(data), expected)

    def test_rotate_then_add_is_NOT_the_algorithm(self):
        """Guards the one mistake that costs a day: the other operand order reproduces neither of
        Apple's real checksums. It was my first guess and it was wrong."""
        def rotate_then_add(image):
            s = 0
            for b in image:
                s = ((s << 1) | (s >> 15)) & 0xFFFF
                s = (s + b) & 0xFFFF
            return s
        data = bytes(range(256))
        self.assertNotEqual(rotate_then_add(data), apm.boot_cksum(data))

    def test_result_is_always_16_bit(self):
        for n in (1, 2, 1000, 17408):
            with self.subTest(n=n):
                self.assertLessEqual(apm.boot_cksum(b"\xa5" * n), 0xFFFF)

    def test_a_single_bit_flip_changes_the_checksum(self):
        """Why a byte flip anywhere in the loaded image makes the ROM refuse the disk."""
        base = bytes(range(256)) * 4
        flipped = bytearray(base)
        flipped[1000] ^= 0x01
        self.assertNotEqual(apm.boot_cksum(base), apm.boot_cksum(bytes(flipped)))


class SyntheticContainerCase(unittest.TestCase):
    """Generating a Driver Descriptor Record + boot fields from nothing but our own code."""

    def blank(self, blocks=8):
        return bytearray(blocks * apm.BS)

    def test_round_trip_driver_descriptors(self):
        buf = self.blank()
        want = [apm.DriverDescriptor(64, 21, 0x0701), apm.DriverDescriptor(118, 34, 0xf8ff)]
        apm.set_drivers(buf, want, blk_count=1310975)
        got = apm.parse_drivers(buf)
        self.assertEqual([(d.block, d.size_blocks, d.dtype) for d in got],
                         [(d.block, d.size_blocks, d.dtype) for d in want])
        self.assertEqual(struct.unpack_from(">H", buf, 0)[0], apm.DDM_SIG)
        self.assertEqual(struct.unpack_from(">I", buf, apm.DDM_BLK_COUNT)[0], 1310975)

    def test_size_bytes_is_blocks_times_block_size(self):
        self.assertEqual(apm.DriverDescriptor(118, 34, 0).size_bytes, 34 * 512)
        self.assertEqual(apm.DriverDescriptor(118, 34, 0).size_bytes, 17408)

    def test_shrinking_the_driver_table_clears_stale_entries(self):
        """Dropping a driver must not leave the old descriptor readable -- the ROM would try to
        load it. (Exactly the failure mode of the hand-edited DDM during scoping.)"""
        buf = self.blank()
        apm.set_drivers(buf, [apm.DriverDescriptor(64, 21, 0x0701),
                              apm.DriverDescriptor(118, 34, 0xf8ff)])
        apm.set_drivers(buf, [apm.DriverDescriptor(118, 34, 0xf8ff)])
        self.assertEqual(len(apm.parse_drivers(buf)), 1)
        self.assertEqual(buf[apm.DDM_DRVR_TAB + 8:apm.DDM_DRVR_TAB + 16], b"\0" * 8)

    def test_parse_drivers_rejects_a_non_apm_block0(self):
        self.assertEqual(apm.parse_drivers(bytearray(apm.BS)), [])
        self.assertEqual(apm.parse_drivers(b"short"), [])

    def test_boot_fields_round_trip(self):
        buf = self.blank()
        img = bytes(range(256)) * 68                      # 17408 B, like the real .ATADisk
        ck = apm.boot_cksum(img)
        apm.set_driver_boot_fields(buf, 3, boot_size=len(img), cksum=ck)
        got = apm.driver_boot_fields(buf, 3)
        self.assertEqual(got["boot_size"], 17408)
        self.assertEqual(got["boot_cksum"], ck)
        self.assertEqual(got["processor"], "68000")
        # The real driver partitions carry zero in all three of these.
        self.assertEqual((got["lg_boot_start"], got["boot_addr"], got["boot_entry"]), (0, 0, 0))


@unittest.skipUnless(REAL_DISK.exists(), f"needs the proprietary boot disk at {REAL_DISK}")
class RealDiskRoundTripCase(unittest.TestCase):
    """THE strong evidence: our generator reproduces Apple's own container byte-for-byte.

    If this passes, everything the ROM needs in order to FIND and ACCEPT a driver can be generated
    by us, and #365 reduces to writing the driver code itself.
    """

    @classmethod
    def setUpClass(cls):
        with REAL_DISK.open("rb") as f:
            cls.buf = bytearray(f.read(1216 * apm.BS))

    def test_parses_the_expected_drivers(self):
        got = [(d.block, d.size_blocks, d.dtype) for d in apm.parse_drivers(self.buf)]
        self.assertEqual(got, REAL_DRIVERS)

    def test_our_checksum_reproduces_apples(self):
        for pidx, drv in zip((2, 3), apm.parse_drivers(self.buf)):
            with self.subTest(partition=pidx):
                img = bytes(self.buf[drv.block * apm.BS: drv.block * apm.BS + drv.size_bytes])
                self.assertEqual(apm.boot_cksum(img), REAL_CKSUMS[pidx])
                self.assertEqual(apm.driver_boot_fields(self.buf, pidx)["boot_cksum"],
                                 REAL_CKSUMS[pidx])

    def test_pmBootSize_equals_ddSize_times_block_size(self):
        for pidx, drv in zip((2, 3), apm.parse_drivers(self.buf)):
            with self.subTest(partition=pidx):
                self.assertEqual(apm.driver_boot_fields(self.buf, pidx)["boot_size"],
                                 drv.size_bytes)
                self.assertEqual(drv.size_bytes, REAL_BOOT_SIZES[pidx])

    def test_regenerating_block0_is_byte_identical(self):
        buf = bytearray(self.buf)
        original = bytes(buf[:apm.BS])
        blk_count = struct.unpack_from(">I", buf, apm.DDM_BLK_COUNT)[0]
        apm.set_drivers(buf, apm.parse_drivers(buf), blk_count=blk_count)
        self.assertEqual(bytes(buf[:apm.BS]), original)

    def test_regenerating_both_map_entries_is_byte_identical(self):
        buf = bytearray(self.buf)
        for pidx, drv in zip((2, 3), apm.parse_drivers(buf)):
            with self.subTest(partition=pidx):
                original = bytes(buf[pidx * apm.BS:(pidx + 1) * apm.BS])
                img = bytes(buf[drv.block * apm.BS: drv.block * apm.BS + drv.size_bytes])
                apm.set_driver_boot_fields(buf, pidx, boot_size=drv.size_bytes,
                                           cksum=apm.boot_cksum(img))
                self.assertEqual(bytes(buf[pidx * apm.BS:(pidx + 1) * apm.BS]), original)


if __name__ == "__main__":
    unittest.main()
