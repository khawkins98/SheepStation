"""Offline tests for the user-facing media adapter added with #365."""

import hashlib
import json
import struct
import subprocess
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import apm
import ata_driver
import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import media


def bare_hfs(blocks=12, name="TestVol", partial=False):
    out = bytearray(blocks * apm.BS - (7 if partial else 0))
    struct.pack_into(">H", out, 0, apm.LK)
    struct.pack_into(">H", out, 2 * apm.BS, apm.BD)
    encoded = name.encode("mac_roman")
    out[2 * apm.BS + 0x24] = len(encoded)
    out[2 * apm.BS + 0x25:2 * apm.BS + 0x25 + len(encoded)] = encoded
    struct.pack_into(">I", out, 2 * apm.BS + 0x5C, 42)
    return bytes(out)


def atapi_image(hfs):
    out = bytearray(apm.wrap_hfs_with_driver(hfs, ata_driver.driver_image()))
    off = 2 * apm.BS + apm.PM_TYPE
    out[off:off + apm.NAME_LEN] = b"Apple_Driver_ATAPI".ljust(apm.NAME_LEN, b"\0")
    return bytes(out)


def bare_hfs_data(blocks=8, name="Software"):
    """A raw (non-APM) HFS volume with a valid MDB but NO 'LK' boot block.

    The shape a volume fresh out of hformat actually has: never booted, so
    never blessed. media.inspect() classifies this as "bare-hfs-data", the
    bare-volume counterpart of an APM apm-hfs-data disc.
    """
    body = bytearray(blocks * apm.BS)
    struct.pack_into(">H", body, 2 * apm.BS, apm.BD)
    encoded = name.encode("latin1")
    body[2 * apm.BS + 0x24] = len(encoded)
    body[2 * apm.BS + 0x25:2 * apm.BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def data_volume_image(blocks=8, name="Software"):
    """An APM disk holding an Apple_HFS partition with NO 'LK' boot block.

    `apm.wrap_hfs_with_driver` refuses a non-bootable HFS body outright, so a
    non-bootable data volume (a never-booted software disc) has to be built by
    hand: block 0 DDM, block 1 partition entry, then the HFS body (block 2 MDB,
    no boot block) at partition start.
    """
    body = bare_hfs_data(blocks, name)

    start = 64
    out = bytearray(start * apm.BS + len(body))
    struct.pack_into(">H", out, 0, apm.DDM_SIG)
    struct.pack_into(">H", out, apm.BS, apm.PM_SIG)
    struct.pack_into(">I", out, apm.BS + apm.PM_MAP_CNT, 1)
    struct.pack_into(">I", out, apm.BS + apm.PM_PY_START, start)
    struct.pack_into(">I", out, apm.BS + apm.PM_BLK_CNT, len(body) // apm.BS)
    out[apm.BS + apm.PM_TYPE:apm.BS + apm.PM_TYPE + len("Apple_HFS")] = b"Apple_HFS"
    out[start * apm.BS:start * apm.BS + len(body)] = body
    return bytes(out)


def stale_driver_disk(name="NewSheep Exchange", writable=True):
    """A writable generated ATA disk whose driver models a historical NewSheep payload.

    Returns (bytes, sha256 of the loaded driver extent). Callers patch that hash into
    media.REFRESHABLE_DRIVER_SHA256: the real historical payloads are not fixtures here,
    so a distinct checksum-valid payload stands in for one (as the refresh test does).
    """
    disk = bytearray(apm.wrap_hfs_with_driver(
        bare_hfs(name=name), ata_driver.driver_image(), writable=writable))
    _count, parts = apm.parse(bytes(disk))
    idx = next(p.idx for p in parts if p.type == "Apple_Driver_ATA")
    driver = apm.parse_drivers(disk)[0]
    at = driver.block * apm.BS
    disk[at + driver.size_bytes - 1] = 0x5a
    loaded = bytes(disk[at:at + driver.size_bytes])
    apm.set_driver_boot_fields(
        disk, idx, boot_size=driver.size_bytes, cksum=apm.boot_cksum(loaded),
        processor="68000")
    return bytes(disk), hashlib.sha256(loaded).hexdigest()


def foreign_driver_disk(name="Third Party", writable=True):
    """A writable ATA disk whose checksum-valid driver lacks SheepStation provenance.

    Models an Apple or third-party driver: the generated payload with its clean-room marker
    blanked and the boot checksum recomputed, so only the provenance test can reject it.
    """
    disk = bytearray(apm.wrap_hfs_with_driver(
        bare_hfs(name=name), ata_driver.driver_image(), writable=writable))
    _count, parts = apm.parse(bytes(disk))
    idx = next(p.idx for p in parts if p.type == "Apple_Driver_ATA")
    driver = apm.parse_drivers(disk)[0]
    at = driver.block * apm.BS
    marker = b"NewSheep clean-room ATA driver"
    extent = bytes(disk[at:at + driver.size_bytes])
    assert marker in extent
    extent = extent.replace(marker, b"X" * len(marker))
    disk[at:at + driver.size_bytes] = extent
    apm.set_driver_boot_fields(
        disk, idx, boot_size=driver.size_bytes, cksum=apm.boot_cksum(extent),
        processor="68000")
    return bytes(disk)


class MediaCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def put(self, name, payload):
        path = self.root / name
        path.write_bytes(payload)
        return path

    def test_inspects_bare_hfs_without_loading_or_changing_it(self):
        payload = bare_hfs(partial=True)
        path = self.put("boot.hfs", payload)
        info = media.inspect(path)
        self.assertEqual(info.kind, "bare-hfs")
        self.assertEqual(info.volume, "TestVol")
        self.assertEqual(info.blessed_dir, 42)
        self.assertEqual(info.hfs_blocks, 12)
        self.assertEqual(path.read_bytes(), payload)

    def test_inspect_json_exposes_stable_tooling_contract(self):
        path = self.put(
            "writable.dsk",
            apm.wrap_hfs_with_driver(
                bare_hfs(name="Managed System"), ata_driver.driver_image(), writable=True))
        result = subprocess.run(
            [str(Path(__file__).resolve().parents[1] / "core" / "sheep"), "media", "inspect", str(path), "--json"],
            text=True, capture_output=True, timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        facts = json.loads(result.stdout)
        self.assertEqual(facts["kind"], "apm-ata")
        self.assertEqual(facts["volume"], "Managed System")
        self.assertTrue(facts["has_ata_driver"])
        self.assertFalse(facts["partition_locked"])

    def test_wrap_streams_and_pads_partial_hfs_into_locked_ata_disk(self):
        payload = bare_hfs(partial=True)
        source = self.put("boot.hfs", payload)
        output = self.root / "wrapped.dsk"
        media.wrap(source, output)
        info = media.inspect(output)
        self.assertEqual(info.kind, "apm-ata")
        self.assertTrue(info.partition_locked)
        self.assertEqual(output.read_bytes()[info.hfs_start * apm.BS:
                                             info.hfs_start * apm.BS + len(payload)], payload)
        self.assertEqual(source.read_bytes(), payload, "wrapping must be non-destructive")

    def test_apm_cd_hfs_partition_can_be_extracted_and_wrapped(self):
        payload = bare_hfs(name="Install CD")
        source = self.put("install.iso", atapi_image(payload))
        self.assertEqual(media.inspect(source).kind, "apm-cd")
        output = self.root / "boot.dsk"
        media.wrap(source, output)
        wrapped = media.inspect(output)
        self.assertTrue(wrapped.ata_ready)
        self.assertTrue(wrapped.profile_ready)
        self.assertEqual(wrapped.volume, "Install CD")

    def test_writable_ata_input_is_normalized_locked_for_profile_boot(self):
        source = self.put(
            "writable.dsk",
            apm.wrap_hfs_with_driver(
                bare_hfs(), ata_driver.driver_image(), writable=True))
        info = media.inspect(source)
        self.assertTrue(info.ata_ready)
        self.assertFalse(info.profile_ready)
        output = self.root / "boot-copy.dsk"
        _, how = media.clone_or_wrap_for_boot(source, output)
        normalized = media.inspect(output)
        self.assertIn("normalized", how)
        self.assertTrue(normalized.profile_ready)

    def test_preserve_ata6_copies_real_bytes_geometry_and_guest_writability(self):
        for writable in (False, True):
            with self.subTest(writable=writable):
                data = apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image(),
                                                writable=writable)
                source = self.put(f"prepared-{writable}.dsk", data)
                output = self.root / f"preserved-{writable}.dsk"
                before = media.inspect(source)
                _, how = media.clone_or_wrap_for_boot(source, output, preserve_ata6=True)
                copied = media.inspect(output)
                self.assertEqual(source.read_bytes(), data)
                self.assertEqual(output.read_bytes(), data)
                self.assertEqual((copied.partition_index, copied.hfs_start, copied.hfs_blocks,
                                  copied.partition_locked),
                                 (6, before.hfs_start, before.hfs_blocks, not writable))
                self.assertIn("without changing guest lock", how)

    def test_preserve_ata6_refuses_bare_or_non6_before_creating_output(self):
        raw = self.put("raw.hfs", bare_hfs())
        other = bytearray(apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image()))
        # Move the real HFS entry to physical index 5 while leaving its span intact.
        other[5 * apm.BS:6 * apm.BS], other[6 * apm.BS:7 * apm.BS] = (
            other[6 * apm.BS:7 * apm.BS], other[5 * apm.BS:6 * apm.BS])
        non6 = self.put("other-partition.dsk", bytes(other))
        for source in (raw, non6):
            output = self.root / (source.name + ".copy")
            with self.assertRaisesRegex(media.MediaError, "preserve_ata6 requires"):
                media.clone_or_wrap_for_boot(source, output, preserve_ata6=True)
            self.assertFalse(output.exists())

    def test_existing_output_needs_force_and_source_cannot_be_output(self):
        source = self.put("boot.hfs", bare_hfs())
        output = self.put("exists.dsk", b"keep")
        with self.assertRaisesRegex(media.MediaError, "output exists"):
            media.wrap(source, output)
        self.assertEqual(output.read_bytes(), b"keep")
        with self.assertRaisesRegex(media.MediaError, "must differ"):
            media.wrap(source, source, force=True)

    def test_refresh_preserves_private_fields_and_refuses_unsafe_growth(self):
        old = b"NewSheep clean-room ATA driver".ljust(6 * apm.BS, b"!")
        disk = bytearray(apm.wrap_hfs_with_driver(bare_hfs(), old))
        disk[32] = 42
        source = self.put("old.dsk", disk)
        output = self.root / "new.dsk"
        with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", {hashlib.sha256(old).hexdigest()}):
            media.refresh_generated_driver(source, output)
            self.assertEqual(output.read_bytes()[32], 42)
            output.unlink()
            for offset, value in ((70 * apm.BS, 1), (6 * apm.BS + 11, 70),
                                  (7 * apm.BS, 0), (3 * apm.BS + 7, 6)):
                damaged = disk.copy()
                damaged[offset] = value
                source.write_bytes(damaged)
                with self.subTest(offset=offset), self.assertRaises(media.MediaError):
                    media.refresh_generated_driver(source, output)
                self.assertEqual(source.read_bytes(), damaged)
                self.assertFalse(output.exists())

    def test_refresh_does_not_remove_concurrent_output(self):
        source = self.put("source.dsk", b"source")
        output = self.root / "winner.dsk"
        def race(path, force):
            path.write_bytes(b"winner")
            raise FileExistsError(path)
        with mock.patch.object(media.platform, "system", return_value="Linux"), \
                mock.patch.object(media, "_open_output", side_effect=race), \
                self.assertRaises(FileExistsError):
            media._clone_or_copy_media(source, output, force=False)
        self.assertEqual(output.read_bytes(), b"winner")

    def test_driver_refresh_is_copy_only_and_preserves_hfs_partitions(self):
        disk = bytearray(apm.wrap_hfs_with_driver(
            bare_hfs(blocks=40, name="Installer"),
            ata_driver.driver_image(), writable=False))
        disk, target_idx = apm.graft_hfs(
            disk, bare_hfs(blocks=24, name="Installed"),
            writable=True, reuse_free=True)
        source = self.put("legacy-combined.dsk", disk)
        legacy = bytearray(source.read_bytes())
        legacy_driver = apm.parse_drivers(legacy)[0]
        legacy_driver_at = legacy_driver.block * apm.BS
        # Model a distinct, checksum-valid historical generated payload without
        # embedding another 2.6 KiB binary fixture in this test module.
        legacy[legacy_driver_at + legacy_driver.size_bytes - 1] = 0x5a
        apm.set_driver_boot_fields(
            legacy, 2, boot_size=legacy_driver.size_bytes,
            cksum=apm.boot_cksum(
                legacy[legacy_driver_at:legacy_driver_at + legacy_driver.size_bytes]),
            processor="68000")
        source.write_bytes(legacy)
        output = self.root / "refreshed.dsk"
        before = source.read_bytes()
        _count, parts = apm.parse(before)
        hfs_ranges = [(p.start * apm.BS, p.count * apm.BS)
                      for p in parts if p.type == "Apple_HFS"]
        driver = apm.parse_drivers(before)[0]
        old = before[driver.block * apm.BS:(driver.block + driver.size_blocks) * apm.BS]
        with mock.patch.object(
                media, "REFRESHABLE_DRIVER_SHA256",
                frozenset({hashlib.sha256(old).hexdigest()})):
            result = media.refresh_generated_driver(source, output)
        self.assertEqual(result.source_sha256, hashlib.sha256(old).hexdigest())
        self.assertEqual(result.target_sha256, hashlib.sha256(ata_driver.padded_driver_image()).hexdigest())
        after = output.read_bytes()
        self.assertTrue(result.changed)
        self.assertEqual(source.read_bytes(), before)
        self.assertEqual(len(after), len(before))
        for offset, size in hfs_ranges:
            self.assertEqual(after[offset:offset + size], before[offset:offset + size])
        self.assertEqual(target_idx, 7)
        refreshed = apm.parse_drivers(after)[0]
        payload = after[refreshed.block * apm.BS:
                        (refreshed.block + refreshed.size_blocks) * apm.BS]
        self.assertEqual(payload, ata_driver.padded_driver_image())
        self.assertEqual(
            apm.driver_boot_fields(after, 2)["boot_cksum"],
            apm.boot_cksum(payload))
        self.assertEqual(media.generated_driver_identity(output), ("current", result.target_sha256))

    def test_generated_driver_state_is_read_only(self):
        current = self.put(
            "current.dsk",
            apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image(), writable=True))
        payload, old_hash = stale_driver_disk()
        stale = self.put("stale.dsk", payload)
        with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", frozenset({old_hash})):
            self.assertEqual(media.generated_driver_state(current), "current")
            self.assertEqual(media.generated_driver_state(stale), "stale")
        # Provenance proven but identity not in either known set: unknown-generated (#70),
        # reported with its hash so the caller can warn; never "stale", never refused.
        self.assertEqual(media.generated_driver_identity(stale), ("unknown-generated", old_hash))
        self.assertEqual(stale.read_bytes(), payload, "the check must never write")
        bare = self.put("bare.hfs", bare_hfs())
        self.assertEqual(media.generated_driver_identity(bare), ("unmanaged", None))
        # A checksum-valid driver without the clean-room marker (Apple/third-party shape)
        # stays unmanaged and silent.
        foreign = self.put("foreign.dsk", foreign_driver_disk())
        self.assertEqual(media.generated_driver_identity(foreign), ("unmanaged", None))

    def test_driver_refresh_refuses_unknown_or_in_place_media(self):
        source = self.put(
            "current.dsk",
            apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image()))
        with self.assertRaisesRegex(media.MediaError, "must differ"):
            media.refresh_generated_driver(source, source, force=True)
        alias = self.root / "hard-link.dsk"
        alias.hardlink_to(source)
        before = source.read_bytes()
        with self.assertRaisesRegex(media.MediaError, "hard-link alias"):
            media.refresh_generated_driver(source, alias, force=True)
        self.assertEqual(source.read_bytes(), before)
        damaged = bytearray(source.read_bytes())
        driver = apm.parse_drivers(damaged)[0]
        damaged[driver.block * apm.BS + 0x120] ^= 1
        unknown = self.put("unknown.dsk", damaged)
        with self.assertRaisesRegex(media.MediaError, "checksum-invalid"):
            media.refresh_generated_driver(unknown, self.root / "nope.dsk")

    def test_driver_refresh_and_identity_share_one_predicate(self):
        current = self.put(
            "current.dsk", apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image()))
        payload, old_hash = stale_driver_disk()
        stale = self.put("stale.dsk", payload)
        damaged = bytearray(current.read_bytes())
        driver = apm.parse_drivers(damaged)[0]
        damaged[driver.block * apm.BS + 0x120] ^= 1
        damaged = self.put("damaged.dsk", damaged)
        with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", frozenset({old_hash})):
            self.assertEqual(media.generated_driver_identity(stale), ("stale", old_hash))
            self.assertTrue(media.refresh_generated_driver(stale, self.root / "fixed.dsk").changed)
        self.assertFalse(media.refresh_generated_driver(current, self.root / "copy.dsk").changed)
        with self.assertRaisesRegex(media.DriverNotManaged, "unknown clean-room identity"):
            media.refresh_generated_driver(stale, self.root / "unknown.dsk")
        self.assertEqual(media.generated_driver_identity(damaged), ("unmanaged", None))
        with self.assertRaisesRegex(media.MediaError, "checksum-invalid"):
            media.refresh_generated_driver(damaged, self.root / "damaged-copy.dsk")
        with self.assertRaises(media.MediaError):
            media.generated_driver_identity(self.root / "missing.dsk")

    def test_refreshed_copy_path_sits_beside_the_original(self):
        self.assertEqual(media.refreshed_copy_path("/m/bench.dsk"), Path("/m/bench-refreshed.dsk"))
        self.assertEqual(media.refreshed_copy_path("/m/disk"), Path("/m/disk-refreshed.dsk"))

    def test_blank_volume_is_sparse_sized_and_not_silently_overwritten(self):
        output = self.root / "scratch.hfv"
        media.create_blank(output, size=1024 * 1024)
        self.assertEqual(output.stat().st_size, 1024 * 1024)
        with self.assertRaisesRegex(media.MediaError, "output exists"):
            media.create_blank(output, size=2 * 1024 * 1024)
        self.assertEqual(output.stat().st_size, 1024 * 1024)
        with self.assertRaisesRegex(media.MediaError, "800K and 32G"):
            media.create_blank(self.root / "never.hfv", size=media.MAX_BLANK_BYTES + 1)

    def test_size_parser_has_hfsplus_bounds(self):
        self.assertEqual(media.parse_size("256M"), 256 * 1024 * 1024)
        self.assertEqual(media.parse_size("1GB"), 1000 * 1000 * 1000)
        self.assertEqual(media.parse_size("3G"), 3 * 1024 * 1024 * 1024)
        # Boundary rows pin to the production constants so a future policy move can't
        # strand this test on a stale ceiling again (#1075: the #1007 2G->8G raise left
        # this test still asserting that 3G must fail).
        self.assertEqual(media.parse_size("800K"), media.MIN_BLANK_BYTES)
        self.assertEqual(media.parse_size("32G"), media.MAX_BLANK_BYTES)
        for bad in ("799K", str(media.MAX_BLANK_BYTES + 1), "33G", "lots"):
            with self.subTest(bad=bad), self.assertRaises(media.MediaError):
                media.parse_size(bad)

    def test_rejects_unrecognised_or_unbootable_images(self):
        with self.assertRaises(media.MediaError):
            media.inspect(self.put("random.bin", b"x" * 4096))

    def test_apm_hfs_without_boot_block_classifies_as_non_bootable_data_volume(self):
        path = self.put("software.img", data_volume_image(name="Software"))
        info = media.inspect(path)
        self.assertEqual(info.kind, "apm-hfs-data")
        self.assertTrue(info.is_data_volume)
        self.assertFalse(info.is_bootable)
        self.assertFalse(info.is_cd)
        self.assertEqual(info.volume, "Software")

    def test_bare_hfs_without_boot_block_classifies_as_non_bootable_data_volume(self):
        """Bare-volume counterpart of the apm-hfs-data case above: a raw HFS
        volume fresh out of hformat, never booted/blessed, has no APM wrapper
        at all. #1000 follow-up: this is the same asymmetry Task 1 fixed for
        the APM path, now fixed for the bare path too."""
        path = self.put("volume.img", bare_hfs_data(name="Software"))
        info = media.inspect(path)
        self.assertEqual(info.kind, "bare-hfs-data")
        self.assertTrue(info.is_data_volume)
        self.assertFalse(info.is_bootable)
        self.assertFalse(info.is_cd)
        self.assertEqual(info.volume, "Software")

    def test_bare_hfs_with_boot_block_still_classifies_as_bootable(self):
        """Adding the bare-hfs-data fallback must not change today's outcome
        for a blessed bare volume: bootable-first, unchanged."""
        path = self.put("boot.hfs", bare_hfs(name="TestVol"))
        info = media.inspect(path)
        self.assertEqual(info.kind, "bare-hfs")
        self.assertTrue(info.is_bootable)
        self.assertFalse(info.is_data_volume)

    def test_graft_combines_media_and_target_onto_one_ata_device(self):
        source = self.put("install.iso", atapi_image(bare_hfs(blocks=40, name="Installer")))
        target = self.put("target.hfv", bare_hfs(blocks=24, name="TargetVol"))
        output = self.root / "combined.dsk"
        info, source_idx, target_idx = media.graft(
            source, target, output, target_name="Macintosh HD")
        self.assertEqual(info.volume, "Installer")
        self.assertEqual(source_idx, 6)
        self.assertGreater(target_idx, source_idx)
        _, parts = apm.parse(output.read_bytes())
        by_idx = {p.idx: p for p in parts}
        self.assertEqual(by_idx[source_idx].name, "Installer")
        self.assertFalse(by_idx[source_idx].writable)
        self.assertEqual(by_idx[target_idx].name, "Macintosh HD")
        self.assertTrue(by_idx[target_idx].writable)
        # the source ISO is never modified
        self.assertEqual(source.read_bytes(), atapi_image(bare_hfs(blocks=40, name="Installer")))

    def test_graft_target_may_be_blank_unformatted(self):
        source = self.put("install.iso", atapi_image(bare_hfs(blocks=40, name="Installer")))
        target = self.root / "blank.hfv"
        media.create_blank(target, size=800 * 1024)
        output = self.root / "combined.dsk"
        info, source_idx, target_idx = media.graft(source, target, output)
        _, parts = apm.parse(output.read_bytes())
        grafted = next(p for p in parts if p.idx == target_idx)
        self.assertTrue(grafted.writable)

    def test_graft_target_size_creates_a_blank_target_in_one_step(self):
        # #445: no separate 'media create' call + throwaway file to manage.
        source = self.put("install.iso", atapi_image(bare_hfs(blocks=40, name="Installer")))
        output = self.root / "combined.dsk"
        info, source_idx, target_idx = media.graft(
            source, None, output, target_size=800 * 1024, target_name="Macintosh HD")
        self.assertEqual(info.volume, "Installer")
        _, parts = apm.parse(output.read_bytes())
        grafted = next(p for p in parts if p.idx == target_idx)
        self.assertEqual(grafted.name, "Macintosh HD")
        self.assertTrue(grafted.writable)
        # no leftover temp target file anywhere under the tmp root
        self.assertEqual(sorted(p.name for p in self.root.iterdir()), ["combined.dsk", "install.iso"])

    def test_graft_requires_exactly_one_of_target_or_target_size(self):
        source = self.put("install.iso", atapi_image(bare_hfs(blocks=40, name="Installer")))
        target = self.put("target.hfv", bare_hfs(blocks=24, name="TargetVol"))
        output = self.root / "combined.dsk"
        with self.assertRaisesRegex(media.MediaError, "exactly one of"):
            media.graft(source, target, output, target_size=800 * 1024)
        with self.assertRaisesRegex(media.MediaError, "exactly one of"):
            media.graft(source, None, output)

    def test_graft_output_cannot_collide_with_inputs(self):
        source = self.put("install.iso", atapi_image(bare_hfs(blocks=40, name="Installer")))
        target = self.put("target.hfv", bare_hfs(blocks=24, name="TargetVol"))
        with self.assertRaisesRegex(media.MediaError, "must differ"):
            media.graft(source, target, source)
        with self.assertRaisesRegex(media.MediaError, "must differ"):
            media.graft(source, target, target)

    def test_wrap_hfsplus_data_volume_yields_exact_ddm_apm_hfsplus_ata(self):
        # SPUD HFS+ source: DDM block count equals media blocks, 1 writable Apple_HFS ('H+').
        hfsplus_body = bytearray(16 * apm.BS)
        hfsplus_body[2 * apm.BS:2 * apm.BS + 2] = b"H+"
        spud = bytearray((64 + 16) * apm.BS)
        struct.pack_into(">2sHI", spud, 0, b"ER", apm.BS, len(spud) // apm.BS)
        struct.pack_into(">2s", spud, apm.BS, b"PM")
        struct.pack_into(">III", spud, apm.BS + 4, 2, 1, 2)
        spud[apm.BS + apm.PM_NAME:apm.BS + apm.PM_NAME + 5] = b"Apple"
        spud[apm.BS + apm.PM_TYPE:apm.BS + apm.PM_TYPE + 19] = b"Apple_partition_map"
        struct.pack_into(">I", spud, apm.BS + apm.PM_STATUS, 0x3F)
        struct.pack_into(">2s", spud, 2 * apm.BS, b"PM")
        struct.pack_into(">III", spud, 2 * apm.BS + 4, 2, 64, 16)
        spud[2 * apm.BS + apm.PM_NAME:2 * apm.BS + apm.PM_NAME + 17] = b"NewSheep Exchange"
        spud[2 * apm.BS + apm.PM_TYPE:2 * apm.BS + apm.PM_TYPE + 9] = b"Apple_HFS"
        struct.pack_into(">I", spud, 2 * apm.BS + apm.PM_STATUS, apm.STATUS_WRITABLE)
        spud[64 * apm.BS:] = hfsplus_body

        source = self.put("spud.dsk", bytes(spud))
        src_info = media.inspect(source)
        self.assertEqual(src_info.kind, "apm-hfsplus-data")
        self.assertFalse(src_info.has_ata_driver)
        self.assertFalse(src_info.exchange_ready)

        output = self.root / "exchange.dsk"
        media.wrap(source, output, writable=True)
        wrapped = media.inspect(output)
        self.assertEqual(wrapped.kind, "apm-hfsplus-ata")
        self.assertTrue(wrapped.has_ata_driver)
        self.assertFalse(wrapped.ata_ready)
        self.assertTrue(wrapped.exchange_ready)
        self.assertFalse(wrapped.is_bootable)
        self.assertTrue(wrapped.is_data_volume)
        self.assertFalse(wrapped.partition_locked)
        self.assertEqual(wrapped.blessed_dir, 0)
        self.assertEqual(wrapped.volume, "NewSheep Exchange")
        ddr_blocks, _ = apm.parse(output.read_bytes())
        self.assertEqual(ddr_blocks, len(output.read_bytes()) // apm.BS)

    def test_permission_error_raises_media_read_error_not_unmanaged_or_raw_oserror(self):
        disk = self.put(
            "tcc.dsk",
            apm.wrap_hfs_with_driver(bare_hfs(), ata_driver.driver_image(), writable=True))
        real_open = Path.open

        def deny_target(path_self, mode="r", *args, **kwargs):
            if path_self.resolve() == disk.resolve() and "r" in mode:
                raise PermissionError(1, "Operation not permitted", str(path_self))
            return real_open(path_self, mode, *args, **kwargs)

        with mock.patch.object(Path, "open", deny_target):
            with self.assertRaises(media.MediaReadError) as ctx:
                media.generated_driver_identity(disk)
            self.assertIsInstance(ctx.exception.__cause__, PermissionError)
            with self.assertRaises(media.MediaReadError):
                media.inspect(disk)
            with self.assertRaises(media.MediaReadError):
                media.overlay_eligible(disk, "0" * 64)

        def deny_is_file(path_self):
            if path_self == disk.resolve():
                raise PermissionError(13, "Permission denied", str(path_self))
            return True

        with mock.patch.object(Path, "is_file", deny_is_file):
            with self.assertRaises(media.MediaReadError):
                media.generated_driver_identity(disk)


if __name__ == "__main__":
    unittest.main()
