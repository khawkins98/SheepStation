"""Synthetic partition provenance; same ROM bytes cannot identify a volume."""
import contextlib
import hashlib
import importlib.machinery
import importlib.util
import io
import json
import struct
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import assets, rom_media
import test_rom_media as existing
import test_ns_hfs_disk_receipt as plus

BS = 512
STARTS = (16, 80)
VOLUME_BLOCKS = 50
PAYLOAD = b"synthetic ROM".ljust(BS, b".")


def two_volumes(*, second_payload=PAYLOAD, ddm_block_size=BS):
    wrapped = existing.plus_image()
    bare = wrapped[plus.BASE * BS:(plus.BASE + VOLUME_BLOCKS) * BS]
    image = bytearray(160 * BS)
    struct.pack_into(">HHI", image, 0, 0x4552, ddm_block_size, 160)
    plus.apm_entry(image, 1, 3, 1, 3, "Apple", "Apple_partition_map")
    for index, start in enumerate(STARTS, 2):
        plus.apm_entry(image, index, 3, start, VOLUME_BLOCKS, f"Volume {index}", "Apple_HFS")
        image[start * BS:(start + VOLUME_BLOCKS) * BS] = bare
    image[(STARTS[1] + 30) * BS:(STARTS[1] + 31) * BS] = second_payload
    return image


class PartitionProvenanceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / "source.dsk"
        self.cache = self.root / "cache"

    def write(self, image):
        self.source.write_bytes(image)
        return self.source

    def allow(self, payload=PAYLOAD):
        spec = assets.AssetSpec(name="rom-newworld-922", size=len(payload),
                                md5=hashlib.md5(payload).hexdigest())
        return mock.patch.object(assets, "load_manifest", return_value=({spec.name: spec}, 0))

    def test_same_rom_cache_retains_distinct_selected_partition_provenance(self):
        original = bytes(two_volumes())
        self.write(original)
        with self.allow():
            with self.assertRaisesRegex(rom_media.RomMediaError, "unambiguous"):
                rom_media.resolve(self.source, self.cache)
            self.assertFalse(self.cache.exists())
            first = rom_media.resolve(self.source, self.cache, partition=2)
            second = rom_media.resolve(self.source, self.cache, partition=3)
        self.assertEqual(first["path"], second["path"])
        self.assertEqual(first["sha256"], second["sha256"])
        for index, binding in enumerate((first, second), 2):
            self.assertEqual(binding["partition_index"], index)
            self.assertEqual(binding["partition_offset_bytes"], STARTS[index - 2] * BS)
            self.assertEqual(binding["partition_size_bytes"], VOLUME_BLOCKS * BS)
        self.assertEqual(self.source.read_bytes(), original)

    def test_selector_reads_exact_volume_not_first_supported_rom(self):
        alternate = b"other synthetic bytes".ljust(BS, b"!")
        original = bytes(two_volumes(second_payload=alternate))
        self.write(original)
        self.assertEqual(rom_media.extract(self.source, 2)[0], PAYLOAD)
        self.assertEqual(rom_media.extract(self.source, 3)[0], alternate)
        self.assertEqual(self.source.read_bytes(), original)

    def test_selector_is_one_based_apm_index_and_not_hfs_ordinal(self):
        self.write(two_volumes())
        for index in (-1, 0, 1, 4):
            with self.subTest(index=index), self.assertRaisesRegex(rom_media.RomMediaError, "unambiguous"):
                rom_media.extract(self.source, index)

    def test_optical_ddm_transport_size_does_not_change_apm_byte_units(self):
        self.write(two_volumes(ddm_block_size=2048))
        data, report = rom_media.extract(self.source, 3)
        self.assertEqual(data, PAYLOAD)
        self.assertEqual(report["partition_offset_bytes"], STARTS[1] * BS)
        self.assertEqual(report["partition_size_bytes"], VOLUME_BLOCKS * BS)

    def test_bare_media_records_whole_source_and_manual_file_records_no_partition(self):
        wrapped = existing.plus_image()
        bare = wrapped[plus.BASE * BS:(plus.BASE + VOLUME_BLOCKS) * BS]
        data, report = rom_media.extract(self.write(bare))
        self.assertEqual(data, PAYLOAD)
        self.assertIsNone(report["partition_index"])
        self.assertEqual(report["partition_offset_bytes"], 0)
        self.assertEqual(report["partition_size_bytes"], len(bare))
        manual = self.root / "manual.rom"
        manual.write_bytes(PAYLOAD)
        with self.allow():
            _, binding = rom_media.identify_file(manual)
        for field in ("partition_index", "partition_offset_bytes", "partition_size_bytes"):
            self.assertIsNone(binding[field])
        with self.assertRaisesRegex(rom_media.RomMediaError, "without an Apple"):
            rom_media.extract(self.source, 2)

    def test_invalid_self_entry_refuses_before_reading_any_volume(self):
        for start, count, kind in ((2, 3, "Apple_partition_map"),
                                   (1, 2, "Apple_partition_map"), (1, 3, "Apple_HFS")):
            image = two_volumes()
            plus.apm_entry(image, 1, 3, start, count, "Apple", kind)
            self.assert_map_refusal(image, "self-entry")

    def test_physical_overlap_refuses_even_when_explicit_selected_volume_is_valid(self):
        image = two_volumes()
        plus.apm_entry(image, 3, 3, 40, 50, "Overlap", "Apple_Free")
        self.assert_map_refusal(image, "Overlapping")
        map_overlap = two_volumes()
        plus.apm_entry(map_overlap, 3, 3, 2, 2, "Overlap", "Apple_Free")
        self.assert_map_refusal(map_overlap, "Overlapping")

    def test_empty_inert_entries_and_metadata_aliases_do_not_select_rom(self):
        image = two_volumes()
        # Keep both HFS candidates; extend the self-entry to hold inert records.
        for index in (1, 2, 3):
            struct.pack_into(">I", image, index * BS + 4, 7)
        struct.pack_into(">I", image, BS + 12, 7)
        plus.apm_entry(image, 4, 7, 0, 0, "Void", "Apple_Void")
        plus.apm_entry(image, 5, 7, 130, 0, "Extra", "Apple_Extra")
        plus.apm_entry(image, 6, 7, 132, 20, "Driver", "Apple_Driver43_CD")
        plus.apm_entry(image, 7, 7, 140, 15, "Patches", "Apple_Patches")
        original = bytes(image)
        data, report = rom_media.extract(self.write(image), partition=3)
        self.assertEqual(data, PAYLOAD)
        self.assertEqual(report["partition_index"], 3)
        self.assertEqual(self.source.read_bytes(), original)

    def test_hfs_candidate_cannot_overlap_driver_free_or_another_hfs(self):
        for kind in ("Apple_Driver43_CD", "Apple_Free", "Apple_HFS"):
            image = two_volumes()
            plus.apm_entry(image, 3, 3, STARTS[0] + 2, 3, "Overlap", kind)
            with self.subTest(kind=kind):
                self.assert_map_refusal(image, "Overlapping")
        image = two_volumes()
        plus.apm_entry(image, 3, 3, 2, 2, "Map overlap", "Apple_Driver43_CD")
        self.assert_map_refusal(image, "Overlapping")

    def test_opaque_metadata_overhang_is_not_a_reader_authority(self):
        for kind, start, count in (("Apple_Free", 160, 8),
                                   ("Apple_Driver43_CD", 200, 30),
                                   ("Apple_Extra", 200, 0)):
            image = two_volumes()
            plus.apm_entry(image, 3, 3, start, count, "Opaque", kind)
            data, report = rom_media.extract(self.write(image), partition=2)
            self.assertEqual(data, PAYLOAD)
            self.assertEqual(report["partition_index"], 2)
        overlapping = two_volumes()
        plus.apm_entry(overlapping, 3, 3, 40, 200, "Overhang", "Apple_Free")
        self.assert_map_refusal(overlapping, "Overlapping")
        map_overhang = two_volumes()
        plus.apm_entry(map_overhang, 1, 3, 1, 200, "Map", "Apple_partition_map")
        self.assert_map_refusal(map_overhang)

    def test_duplicate_map_out_of_range_and_empty_entries_refuse(self):
        for start, count, kind in ((80, 50, "Apple_partition_map"),
                                   (150, 50, "Apple_HFS"), (80, 0, "Apple_HFS")):
            image = two_volumes()
            plus.apm_entry(image, 3, 3, start, count, "Invalid", kind)
            self.assert_map_refusal(image)

    def assert_map_refusal(self, image, pattern=None):
        self.write(image)
        original = bytes(image)
        original_read = rom_media.plus.Reader.read

        def map_only(reader, offset, count, what="read"):
            if offset >= STARTS[0] * BS:
                raise AssertionError("malformed map reached volume bytes")
            return original_read(reader, offset, count, what)

        with mock.patch.object(rom_media.plus.Reader, "read", map_only), \
                self.assertRaisesRegex(rom_media.RomMediaError, pattern or "."):
            rom_media.identify(self.source, partition=2)
        self.assertEqual(self.source.read_bytes(), original)
        self.assertFalse(self.cache.exists())

    def test_cli_json_preserves_selector_and_byte_span(self):
        tool = Path(__file__).resolve().parents[1] / "core" / "sheep"
        loader = importlib.machinery.SourceFileLoader("partition_sheep_cli", str(tool))
        spec = importlib.util.spec_from_loader(loader.name, loader)
        cli = importlib.util.module_from_spec(spec)
        loader.exec_module(cli)
        self.write(two_volumes())
        args = types.SimpleNamespace(media=str(self.source), partition=3,
                                     cache_dir=self.cache, json=True)
        stdout = io.StringIO()
        with self.allow(), contextlib.redirect_stdout(stdout):
            self.assertEqual(cli.cmd_rom_from_media(args), 0)
        binding = json.loads(stdout.getvalue())
        self.assertEqual(binding["partition_index"], 3)
        self.assertEqual(binding["partition_offset_bytes"], STARTS[1] * BS)
        self.assertEqual(binding["partition_size_bytes"], VOLUME_BLOCKS * BS)


if __name__ == "__main__":
    unittest.main()
