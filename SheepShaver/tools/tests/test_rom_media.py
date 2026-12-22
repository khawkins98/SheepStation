"""Synthetic media, source-selection and cache refusals; no Apple bytes."""
import hashlib
import io
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import assets, rom_media
from sheeplib import hfs
import test_sheep_hfs as classic
import test_ns_hfs_disk_receipt as plus
import test_ns_hfs_vm_off_delta as endpoint


def classic_image(**kwargs):
    data = bytearray(classic.synthetic_hfs(**kwargs))
    struct.pack_into(">I", data, 1024 + 92, classic.SYSTEM_FOLDER_CNID)
    return data


def plus_image(*, overflow=False):
    data = bytearray(endpoint.raw_hfs_endpoint(20, 2, 30, 20))
    # Only one boot volume. The diagnostic companion becomes inert free space.
    plus.apm_entry(data, 8, 8, plus.PROBE, 64, "Free", "Apple_Free")
    record = bytearray(plus.catalog_record(
        200, 512, 2 if overflow else 1, 30, "ROM", primary_count=1, parent=100))
    key = struct.unpack_from(">H", record)[0]
    value = 2 + key + (key & 1)
    record[value + 48:value + 56] = b"tbxichrp"
    start = (plus.BASE + 8) * 512
    data[start:start + 512] = plus.node(-1, [
        plus.catalog_folder_record(100, 2, "Systemordner"), record], blink=2)
    data[(plus.BASE + 30) * 512:(plus.BASE + 31) * 512] = b"synthetic ROM".ljust(512, b".")
    return data


class RomMediaTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.source = self.root / "source.dsk"
        self.cache = self.root / "cache"

    def write(self, data):
        self.source.write_bytes(data)
        return self.source

    def allow(self, payload, name="rom-newworld-922"):
        spec = assets.AssetSpec(name=name, size=len(payload),
                                md5=hashlib.md5(payload).hexdigest())
        patch = mock.patch.object(assets, "load_manifest", return_value=({spec.name: spec}, 0))
        patch.start()
        self.addCleanup(patch.stop)

    def test_localized_fragmented_classic_rom_and_cache(self):
        original = bytes(classic_image())
        self.write(original)
        self.allow(classic.ROM_DATA)
        first = rom_media.resolve(self.source, self.cache)
        self.assertEqual(Path(first["path"]).read_bytes(), classic.ROM_DATA)
        self.assertEqual(first["catalog_path"], "Systemordner:Mac OS ROM")
        self.assertEqual(first, rom_media.resolve(self.source, self.cache))
        self.assertEqual(self.source.read_bytes(), original)

    def test_discovery_retains_literal_outer_geometry_and_file_identity(self):
        data, binding = rom_media.extract(self.write(plus_image()))
        self.assertEqual(binding["partition_index"], 6)
        self.assertEqual(binding["partition_offset_bytes"], 16 * 512)
        self.assertNotEqual(binding["partition_offset_bytes"], plus.BASE * 512)
        stat = self.source.stat()
        self.assertEqual(binding["source_device"], stat.st_dev)
        self.assertEqual(binding["source_inode"], stat.st_ino)
        self.assertEqual(binding["source_ctime_ns"], stat.st_ctime_ns)
        self.assertGreater(binding["partition_size_bytes"], 0)
        _, bare = rom_media.extract(self.write(classic_image()))
        self.assertIsNone(bare["partition_index"])
        self.assertEqual(bare["partition_offset_bytes"], 0)
        self.assertEqual(bare["partition_size_bytes"], self.source.stat().st_size)

    def test_other_folder_rom_does_not_override_blessed_rom(self):
        data, _ = rom_media.extract(self.write(classic_image(extra_candidate=True)))
        self.assertEqual(data, classic.ROM_DATA)

    def test_classic_rom_reads_logical_bytes_not_large_allocation_padding(self):
        # A legal one-block fork may have a tiny logical length inside a 2 GiB
        # allocation block. Mock physical I/O so a regression cannot allocate it.
        payload = b"bounded ROM"
        self.write(classic_image())
        volume = hfs.HfsVolume(io.BytesIO(classic_image()))
        volume.al_blk_siz = 2 * 1024 * 1024 * 1024
        volume.num_allocation_blocks = 2
        node = hfs.FileRec(classic.SYSTEM_FOLDER_CNID, "ROM", classic.ROM_CNID,
                           len(payload), 0, dext=[(1, 1)])
        reads = []

        def bounded_read(offset, length):
            reads.append((offset, length))
            self.assertLessEqual(length, len(payload))
            return payload[:length]

        with mock.patch.object(hfs, "HfsVolume", return_value=volume), \
                mock.patch.object(volume, "find_files", return_value=[node]), \
                mock.patch.object(volume, "path_of", return_value=("Systemordner", "ROM")), \
                mock.patch.object(volume, "_read_exact", side_effect=bounded_read):
            data, _ = rom_media.extract(self.source)
        self.assertEqual(data, payload)
        self.assertEqual(reads, [(volume._allocation_offset(1), len(payload))])

    def test_no_blessing_refuses_even_a_named_rom(self):
        image = bytearray(classic.synthetic_hfs())
        struct.pack_into(">I", image, 1024 + 92, 0)
        self.write(image)
        with self.assertRaisesRegex(rom_media.RomMediaError, "blessed"):
            rom_media.extract(self.source)

    def test_missing_rom_refuses(self):
        with self.assertRaisesRegex(rom_media.RomMediaError, "found 0"):
            rom_media.extract(self.write(classic_image(include_rom=False)))

    def test_wrong_identity_never_publishes_cache(self):
        self.write(classic_image())
        with self.assertRaisesRegex(rom_media.RomMediaError, "[Uu]nsupported"):
            rom_media.resolve(self.source, self.cache)
        self.assertFalse(self.cache.exists())

    def test_corrupt_cache_is_not_used(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA)
        result = rom_media.resolve(self.source, self.cache)
        Path(result["path"]).write_bytes(b"?" * len(classic.ROM_DATA))
        with self.assertRaisesRegex(rom_media.RomMediaError, "Corrupt"):
            rom_media.resolve(self.source, self.cache)

    def test_symlink_cache_is_not_used(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA)
        result = rom_media.resolve(self.source, self.cache)
        path = Path(result["path"])
        path.unlink()
        path.symlink_to(self.source)
        with self.assertRaisesRegex(rom_media.RomMediaError, "Invalid"):
            rom_media.resolve(self.source, self.cache)

    def test_wrapped_hfsplus_selects_classic_blessing_and_finder_metadata(self):
        data, report = rom_media.extract(self.write(plus_image()))
        self.assertEqual(data, b"synthetic ROM".ljust(512, b"."))
        self.assertEqual(report["filesystem"], "hfsplus")
        self.assertEqual(report["catalog_path"], "/Systemordner/ROM")

    def test_bare_hfsplus_reads_the_same_fork(self):
        wrapped = plus_image()
        bare = wrapped[plus.BASE * 512:(plus.BASE + 50) * 512]
        data, report = rom_media.extract(self.write(bare))
        self.assertEqual(data, b"synthetic ROM".ljust(512, b"."))
        self.assertEqual(report["filesystem"], "hfsplus")

    def test_identification_is_read_only_and_does_not_make_cache(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA)
        data, binding = rom_media.identify(self.source)
        self.assertEqual(data, classic.ROM_DATA)
        self.assertEqual(binding["family"], "v02.28")
        self.assertFalse(self.cache.exists())

    def test_each_supported_manual_identity_uses_its_own_asset(self):
        override = self.root / "chosen.rom"
        override.write_bytes(classic.ROM_DATA)
        for name, family in rom_media.SUPPORTED_ASSETS.items():
            spec = assets.AssetSpec(name=name, size=len(classic.ROM_DATA),
                                    md5=hashlib.md5(classic.ROM_DATA).hexdigest())
            with self.subTest(family=family), mock.patch.object(
                    assets, "load_manifest", return_value=({name: spec}, 0)):
                _, binding = rom_media.identify_file(override)
                self.assertEqual((binding["family"], binding["asset"]), (family, name))

    def test_exact_v0227_candidate_retains_manual_override_authority(self):
        self.write(classic_image())
        original = self.source.read_bytes()
        override = self.root / "chosen.rom"
        override.write_bytes(classic.ROM_DATA)
        for name in ("rom-newworld",):
            spec = assets.AssetSpec(name=name, size=len(classic.ROM_DATA),
                                    md5=hashlib.md5(classic.ROM_DATA).hexdigest())
            with self.subTest(asset=name), mock.patch.object(
                    assets, "load_manifest", return_value=({name: spec}, 0)):
                family_cache = self.cache / name
                automatic = rom_media.resolve(self.source, family_cache)
                self.assertEqual(automatic["asset"], name)
                self.assertEqual(automatic["family"], "v02.27")
                manual = rom_media.resolve_file(override, family_cache)
                self.assertEqual(manual["asset"], name)
                self.assertEqual(Path(manual["path"]).read_bytes(), classic.ROM_DATA)
                self.assertEqual(self.source.read_bytes(), original)

    def test_exact_automatic_candidate_families_select_their_own_asset(self):
        self.write(classic_image())
        original = self.source.read_bytes()
        for name, family in tuple(rom_media.SUPPORTED_ASSETS.items()):
            spec = assets.AssetSpec(name=name, size=len(classic.ROM_DATA),
                                   md5=hashlib.md5(classic.ROM_DATA).hexdigest())
            with self.subTest(family=family), mock.patch.object(
                    assets, "load_manifest", return_value=({name: spec}, 0)):
                binding = rom_media.resolve(self.source, self.cache / name)
                self.assertEqual((binding["asset"], binding["family"]), (name, family))
                self.assertEqual(Path(binding["path"]).read_bytes(), classic.ROM_DATA)
                self.assertEqual(self.source.read_bytes(), original)

    def test_consumer_allowlist_cannot_open_an_identity_outside_global_candidates(self):
        self.write(classic_image())
        spec = assets.AssetSpec(name="rom-newworld", size=len(classic.ROM_DATA),
                                md5=hashlib.md5(classic.ROM_DATA).hexdigest())
        with mock.patch.object(assets, "load_manifest", return_value=({spec.name: spec}, 0)), \
                mock.patch.object(rom_media, "AUTOMATIC_ASSETS", frozenset({"rom-newworld-922"})):
            with self.assertRaisesRegex(rom_media.RomMediaError, "not yet qualified"):
                rom_media.resolve(self.source, self.cache, allowed_assets={spec.name})
            self.assertFalse(self.cache.exists())

    def test_consumer_allowlist_restricts_exact_candidates_before_cache(self):
        self.write(classic_image())
        for name in ("rom-newworld-921", "rom-newworld", "rom-newworld-881",
                     "rom-newworld-922", "rom-newworld-922-1021"):
            spec = assets.AssetSpec(name=name, size=len(classic.ROM_DATA),
                                    md5=hashlib.md5(classic.ROM_DATA).hexdigest())
            with self.subTest(asset=name), mock.patch.object(
                    assets, "load_manifest", return_value=({name: spec}, 0)):
                cache = self.cache / name
                if name == "rom-newworld-922":
                    bound = rom_media.resolve(self.source, cache,
                                              allowed_assets={"rom-newworld-922"})
                    self.assertEqual(Path(bound["path"]).read_bytes(), classic.ROM_DATA)
                else:
                    with self.assertRaises(rom_media.RomMediaError):
                        rom_media.resolve(self.source, cache,
                                          allowed_assets={"rom-newworld-922"})
                    self.assertFalse(cache.exists())
                if name == "rom-newworld":
                    # The draft exact candidate resolves, but a consumer's narrower
                    # admission above still refuses before cache creation.
                    self.assertEqual(rom_media.resolve(self.source, cache,
                                                      allowed_assets={name})["asset"], name)
                if name == "rom-newworld-921":
                    with self.assertRaisesRegex(rom_media.RomMediaError,
                                               "this consumer.*v02.24"):
                        rom_media.identify(self.source,
                                           allowed_assets={"rom-newworld-922"})
                    # The candidate product consumer still resolves 921 explicitly.
                    self.assertEqual(rom_media.resolve(self.source, cache)["asset"], name)

    def test_research_identity_is_not_product_support(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA, "rom-newworld-91-v0221")
        with self.assertRaisesRegex(rom_media.RomMediaError, "Unsupported"):
            rom_media.resolve(self.source, self.cache)
        self.assertFalse(self.cache.exists())

    def test_explicit_file_and_media_share_identity_and_cache(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA)
        override = self.root / "chosen.rom"
        override.write_bytes(classic.ROM_DATA)
        media = rom_media.resolve(self.source, self.cache)
        manual = rom_media.resolve_file(override, self.cache)
        self.assertEqual(media["path"], manual["path"])
        self.assertEqual(manual["source_path"], str(override.resolve()))
        self.assertEqual(manual["filesystem"], "rom-file")
        self.assertEqual(override.read_bytes(), classic.ROM_DATA)

    def test_explicit_partition_resolves_ambiguous_map_without_guessing(self):
        image = plus_image()
        plus.apm_entry(image, 8, 8, plus.PROBE, 64, "Other", "Apple_HFS")
        self.write(image)
        with self.assertRaisesRegex(rom_media.RomMediaError, "unambiguous"):
            rom_media.extract(self.source)
        payload, _ = rom_media.extract(self.source, partition=6)
        self.assertEqual(payload, b"synthetic ROM".ljust(512, b"."))
        with self.assertRaisesRegex(rom_media.RomMediaError, "unambiguous"):
            rom_media.extract(self.source, partition=2)

    def test_partition_on_bare_volume_refuses(self):
        with self.assertRaisesRegex(rom_media.RomMediaError, "without an Apple"):
            rom_media.extract(self.write(classic_image()), partition=4)

    def test_dangling_cache_symlink_refuses(self):
        self.write(classic_image())
        self.allow(classic.ROM_DATA)
        result = rom_media.resolve(self.source, self.cache)
        cached = Path(result["path"])
        cached.unlink()
        cached.symlink_to(self.root / "absent.rom")
        with self.assertRaisesRegex(rom_media.RomMediaError, "Invalid"):
            rom_media.resolve(self.source, self.cache)

    def test_hfsplus_missing_overflow_records_are_explicit_refusal(self):
        with self.assertRaisesRegex(rom_media.RomMediaError, "overflow"):
            rom_media.extract(self.write(plus_image(overflow=True)))

    def test_source_change_discards_discovery(self):
        self.write(classic_image())
        original = rom_media._snapshot
        calls = 0

        def changed(value):
            nonlocal calls
            calls += 1
            return original(value) if calls < 4 else (*original(value)[:4], -1)

        with mock.patch.object(rom_media, "_snapshot", side_effect=changed):
            with self.assertRaisesRegex(rom_media.RomMediaError, "changed during"):
                rom_media.resolve(self.source, self.cache)
        self.assertFalse(self.cache.exists())

    def test_archives_refuse_by_magic_bytes_even_when_renamed_to_iso(self):
        tar_header = bytearray(512)
        tar_header[0:9] = b"macos.iso"
        tar_header[257:263] = b"ustar\x00"
        cases = [
            ("zip", b"PK\x03\x04" + b"\x00" * 33, "compressed ZIP archive"),
            ("zip-empty", b"PK\x05\x06" + b"\x00" * 18, "compressed ZIP archive"),
            ("7z", b"7z\xbc\xaf\x27\x1c" + b"\x00" * 31, "compressed 7z archive"),
            ("rar4", b"Rar!\x1a\x07\x00" + b"\x00" * 30, "compressed RAR archive"),
            ("rar5", b"Rar!\x1a\x07\x01\x00" + b"\x00" * 30, "compressed RAR archive"),
            ("sit-classic", b"SIT!" + b"\x00" * 33, "compressed StuffIt archive"),
            ("sit-v5", b"StuffIt (c)1997-2002 Aladdin" + b"\x00" * 10, "compressed StuffIt archive"),
            ("sitx", b"StuffIt!" + b"\x00" * 30, "compressed StuffIt X archive"),
            ("gz", b"\x1f\x8b\x08" + b"\x00" * 34, "compressed gzip archive"),
            ("bz2", b"BZh91AY&SY" + b"\x00" * 30, "compressed bzip2 archive"),
            ("xz", b"\xfd7zXZ\x00" + b"\x00" * 30, "compressed XZ archive"),
            ("tar", bytes(tar_header), "tar archive"),
        ]
        # Name the synthetic file .iso to prove magic bytes drive the refusal.
        renamed = self.root / "renamed.iso"
        for label, payload, expected in cases:
            with self.subTest(format=label):
                renamed.write_bytes(payload)
                with self.assertRaisesRegex(
                        rom_media.RomMediaError,
                        rf"The selected file is a {expected}, not a disk image\."):
                    rom_media.resolve(renamed, self.cache)
                self.assertFalse(self.cache.exists())

    def test_udbz_dmg_with_koly_trailer_is_not_classified_as_bzip2_archive(self):
        # A UDBZ-compressed .dmg starts with a bzip2 block but ends with a 512-byte 'koly' trailer.
        udbz = b"BZh91AY&SY" + b"\x00" * 505 + b"koly" + b"\x00" * 508
        self.write(udbz)
        with self.assertRaisesRegex(rom_media.RomMediaError, "whole-sector regular disk image"):
            rom_media.extract(self.source)

    def test_non_archive_unaligned_file_keeps_whole_sector_refusal(self):
        self.write(b"not an archive or disk image")
        with self.assertRaisesRegex(rom_media.RomMediaError, "whole-sector regular disk image"):
            rom_media.extract(self.source)


if __name__ == "__main__":
    unittest.main()
