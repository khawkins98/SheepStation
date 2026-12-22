"""Asset-free HFS+ ROM overflow coverage using TN1150 on-disk keys.

These fixtures exercise extraction, not boot compatibility. The existing receipt
reader deliberately remains primary-extents-only; product discovery owns this
additional layout coverage. All payloads are generated here, without Apple bytes.
"""
import hashlib
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import sys as _ns_sys; from pathlib import Path as _NsPath
for _sub in (_NsPath(__file__).resolve().parents[1], _NsPath(__file__).resolve().parents[1] / "diagnostics"):
    if str(_sub) not in _ns_sys.path:
        _ns_sys.path.insert(0, str(_sub))
from sheeplib import assets, rom_media
import ns_hfs_disk_receipt as receipt
import test_ns_hfs_disk_receipt as plus

BS = plus.BS
TOTAL = 128
ROM_CNID = 200
FOLDER_CNID = 100
ROM_BLOCKS = list(range(32, 66, 2))
PAYLOAD = bytes((i * 37 + 11) % 256 for i in range(16 * BS + 17))


def overflow_record(file_id, start_block, extents, fork_type=0):
    # HFSPlusExtentKey: keyLength excludes itself; forkType precedes fileID.
    # startBlock is a FORK-LOGICAL allocation block, never a physical address.
    key = struct.pack(">HBBII", 10, fork_type, 0, file_id, start_block)
    value = bytearray(64)
    for index, (start, count) in enumerate(extents):
        struct.pack_into(">II", value, index * 8, start, count)
    return key + value


def normal_records(catalog_overflow=False):
    records = []
    if catalog_overflow:
        records.append(overflow_record(4, 8, [(24, 1), (26, 1)]))
    records.extend([
        overflow_record(ROM_CNID, 8, [(x, 1) for x in ROM_BLOCKS[8:16]]),
        overflow_record(ROM_CNID, 16, [(ROM_BLOCKS[16], 1)]),
    ])
    return records


def fixture(*, records=None, catalog_overflow=False, blessed=FOLDER_CNID,
            parent=FOLDER_CNID, name="起動 ROM", folder="Système", identity=b"tbxichrp"):
    data = bytearray(TOTAL * BS)
    vh = 2 * BS
    struct.pack_into(">HH", data, vh, 0x482B, 4)
    struct.pack_into(">IIIIII", data, vh + 32, 1, 2, BS, TOTAL, 80, 61)
    struct.pack_into(">III", data, vh + 64, 201, 1, 0)
    struct.pack_into(">I", data, vh + 92, blessed)
    plus.fork(data, vh + 112, BS, 1, 3, 1)
    records = normal_records(catalog_overflow) if records is None else records
    # Separate leaf nodes keep the chain honest even for several records.
    chunks = [records[i:i + 4] for i in range(0, len(records), 4)] or [[]]
    nodes = [plus.header_node(1, len(chunks), len(chunks) + 1)]
    struct.pack_into(">I", nodes[0], 14 + 6, len(records))
    struct.pack_into(">H", nodes[0], 14 + 20, 10)
    nodes.extend(plus.node(-1, chunk, flink=i + 2 if i + 1 < len(chunks) else 0,
                           blink=i if i else 0) for i, chunk in enumerate(chunks))
    plus.fork(data, vh + 192, len(nodes) * BS, len(nodes), 4, len(nodes))
    for number, node in enumerate(nodes):
        data[(4 + number) * BS:(5 + number) * BS] = node
    plus.fork(data, vh + 272, (10 if catalog_overflow else 5) * BS,
              10 if catalog_overflow else 5, 8, 1 if catalog_overflow else 5)
    if catalog_overflow:
        for index, location in enumerate(range(8, 24, 2)):
            struct.pack_into(">II", data, vh + 272 + 16 + 8 * index, location, 1)
    file_record = bytearray(plus.catalog_record(
        ROM_CNID, len(PAYLOAD), 17, ROM_BLOCKS[0], name,
        primary_count=1, parent=parent))
    fork_at = 2 + struct.unpack_from(">H", file_record)[0] + 88
    for index, location in enumerate(ROM_BLOCKS[:8]):
        struct.pack_into(">II", file_record, fork_at + 16 + 8 * index, location, 1)
    value_at = 2 + struct.unpack_from(">H", file_record)[0]
    file_record[value_at + 48:value_at + 56] = identity
    count = 10 if catalog_overflow else 5
    leaf_numbers = [2, 3, count - 1]
    leaf_records = [plus.catalog_folder_record(2, 1, "Volume"),
                    plus.catalog_folder_record(FOLDER_CNID, 2, folder), file_record]
    index_records = []
    for number, record in zip(leaf_numbers, leaf_records):
        key_end = 2 + struct.unpack_from(">H", record)[0]
        index_records.append(record[:key_end] + struct.pack(">I", number))
    root_node = plus.node(0, index_records)
    root_node[9] = 2
    catalog = [bytearray(BS) for _ in range(count)]
    catalog[0] = plus.header_node(2, count - 1, count, root=1,
                                  allocated={0, 1, *leaf_numbers})
    struct.pack_into(">H", catalog[0], 14, 2)
    struct.pack_into(">I", catalog[0], 14 + 6, 3)
    struct.pack_into(">H", catalog[0], 14 + 20, 516)
    catalog[1] = root_node
    for index, (number, record) in enumerate(zip(leaf_numbers, leaf_records)):
        catalog[number] = plus.node(-1, [record],
            flink=leaf_numbers[index + 1] if index < 2 else 0,
            blink=leaf_numbers[index - 1] if index else 0)
    locations = list(range(8, 28, 2)) if catalog_overflow else [8, 9, 10, 11, 12]
    for location, node in zip(locations, catalog):
        data[location * BS:(location + 1) * BS] = node
    for index, block in enumerate(ROM_BLOCKS):
        data[block * BS:(block + 1) * BS] = PAYLOAD[index * BS:(index + 1) * BS].ljust(BS, b"\xa5")
    return data


def large_node_catalog_fixture():
    """A 1024-byte catalog node makes one valid file record cross two extents."""
    image = fixture(catalog_overflow=True)
    long_name = "R" * 200
    file_record = bytearray(plus.catalog_record(ROM_CNID, len(PAYLOAD), 17,
        ROM_BLOCKS[0], long_name, primary_count=1, parent=FOLDER_CNID))
    value_at = 2 + struct.unpack_from(">H", file_record)[0]
    file_record[value_at + 48:value_at + 56] = b"tbxichrp"
    for index, location in enumerate(ROM_BLOCKS[:8]):
        struct.pack_into(">II", file_record, value_at + 88 + 16 + index * 8, location, 1)
    records = [plus.catalog_folder_record(2, 1, "Volume"),
               plus.catalog_folder_record(FOLDER_CNID, 2, "Système"), file_record]

    def node(kind, contents, flink=0, blink=0, height=1):
        raw = bytearray(1024)
        struct.pack_into(">IIbBHH", raw, 0, flink, blink, kind, height, len(contents), 0)
        position, offsets = 14, []
        for record in contents:
            offsets.append(position)
            raw[position:position + len(record)] = record
            position += len(record)
        offsets.append(position)
        for index, offset in enumerate(offsets):
            struct.pack_into(">H", raw, 1024 - 2 * (index + 1), offset)
        return raw

    header = bytearray(plus.header_node(2, 4, 5, root=1)[14:120])
    struct.pack_into(">H", header, 0, 2)
    struct.pack_into(">I", header, 6, 3)
    struct.pack_into(">HH", header, 18, 1024, 516)
    index_records = []
    for number, record in enumerate(records, 2):
        key_end = 2 + struct.unpack_from(">H", record)[0]
        index_records.append(record[:key_end] + struct.pack(">I", number))
    nodes = [node(1, [header, bytes(128), b"\xf8" + bytes(767)]),
             node(0, index_records, height=2)]
    nodes.extend(node(-1, [record], flink=number + 1 if number < 4 else 0,
                      blink=number - 1 if number > 2 else 0)
                 for number, record in enumerate(records, 2))
    tree = b"".join(nodes)
    for logical, physical in enumerate(range(8, 28, 2)):
        image[physical * BS:(physical + 1) * BS] = tree[logical * BS:(logical + 1) * BS]
    return image


class RomMediaOverflowTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / "source.dsk"

    def extract(self, data):
        original = bytes(data)
        self.source.write_bytes(original)
        try:
            return rom_media.extract(self.source)
        finally:
            self.assertEqual(self.source.read_bytes(), original, "discovery modified source media")

    def refuses(self, data):
        with self.assertRaises(rom_media.RomMediaError):
            self.extract(data)

    def test_fragmented_data_fork_uses_two_genuine_overflow_keys(self):
        payload, report = self.extract(fixture())
        self.assertEqual(payload, PAYLOAD)
        self.assertEqual(report["catalog_path"], "/Système/起動 ROM")
        self.assertEqual(report["filesystem"], "hfsplus")

    def test_fragmented_catalog_and_rom_are_resolved_together(self):
        payload, report = self.extract(fixture(catalog_overflow=True))
        self.assertEqual(payload, PAYLOAD)
        self.assertEqual(report["catalog_path"], "/Système/起動 ROM")

    def test_localized_names_do_not_replace_blessing_and_finder_identity(self):
        payload, report = self.extract(fixture(folder="Systemordner", name="Bootdatei"))
        self.assertEqual(payload, PAYLOAD)
        self.assertEqual(report["catalog_path"], "/Systemordner/Bootdatei")
        self.refuses(fixture(blessed=0))
        self.refuses(fixture(parent=2))
        self.refuses(fixture(identity=b"ROM ????"))

    def test_wrong_cnid_or_resource_key_cannot_supply_data_blocks(self):
        for file_id, fork_type in ((201, 0), (ROM_CNID, 0xff)):
            records = [overflow_record(file_id, 8, [(x, 1) for x in ROM_BLOCKS[8:16]], fork_type),
                       overflow_record(file_id, 16, [(64, 1)], fork_type)]
            with self.subTest(file_id=file_id, fork_type=fork_type):
                self.refuses(fixture(records=records))

    def test_unrelated_resource_and_other_cnid_records_do_not_contaminate_rom(self):
        records = normal_records() + [overflow_record(201, 1, [(70, 1)]),
                                     overflow_record(ROM_CNID, 1, [(72, 1)], 0xff)]
        records.sort(key=lambda r: (struct.unpack_from(">I", r, 4)[0], r[2],
                                    struct.unpack_from(">I", r, 8)[0]))
        payload, _ = self.extract(fixture(records=records))
        self.assertEqual(payload, PAYLOAD)

    def test_missing_overflow_record_and_logical_gap_refuse(self):
        self.refuses(fixture(records=normal_records()[:1]))
        records = normal_records()
        records[1] = overflow_record(ROM_CNID, 17, [(64, 1)])
        self.refuses(fixture(records=records))

    def test_extra_selected_fork_keys_cannot_hide_unconsumed_extents(self):
        # Only cumulative boundaries 8 and 16 belong to this 17-block fork.
        # Matching CNID/type is insufficient: stale/interior/trailing keys must
        # not coexist with an otherwise complete selected-fork chain.
        for logical_start in (0, 9, 17):
            records = normal_records() + [overflow_record(ROM_CNID, logical_start, [(70, 1)])]
            records.sort(key=lambda raw: (struct.unpack_from(">I", raw, 4)[0], raw[2],
                                         struct.unpack_from(">I", raw, 8)[0]))
            with self.subTest(logical_start=logical_start):
                self.refuses(fixture(records=records))

    def test_duplicate_logical_key_refuses(self):
        records = normal_records()
        self.refuses(fixture(records=[records[0], records[0], records[1]]))

    def test_physical_overlap_with_inline_or_overflow_extents_refuses(self):
        for block in (32, 48):
            records = normal_records()
            records[1] = overflow_record(ROM_CNID, 16, [(block, 1)])
            with self.subTest(block=block):
                self.refuses(fixture(records=records))

    def test_out_of_volume_extent_and_excess_allocation_refuse(self):
        for extent in ((TOTAL, 1), (TOTAL - 1, 2), (64, 2)):
            records = normal_records()
            records[1] = overflow_record(ROM_CNID, 16, [extent])
            with self.subTest(extent=extent):
                self.refuses(fixture(records=records))

    def test_nonzero_extent_after_terminator_refuses(self):
        records = normal_records()
        records[1] = overflow_record(ROM_CNID, 16, [(64, 1), (0, 0), (70, 1)])
        self.refuses(fixture(records=records))

    def test_malformed_key_length_and_invalid_fork_type_refuse(self):
        for offset, replacement in ((0, b"\x00\x09"), (2, b"\x01")):
            records = normal_records()
            broken = bytearray(records[0])
            broken[offset:offset + len(replacement)] = replacement
            records[0] = bytes(broken)
            with self.subTest(offset=offset):
                self.refuses(fixture(records=records))

    def test_incomplete_inline_descriptors_cannot_skip_to_overflow(self):
        image = fixture()
        # Find the file data fork independently in the physical final leaf.
        leaf_at = 12 * BS
        key_length = struct.unpack_from(">H", image, leaf_at + 14)[0]
        fork_at = leaf_at + 14 + 2 + key_length + 88
        image[fork_at + 16 + 7 * 8:fork_at + 16 + 8 * 8] = bytes(8)
        self.refuses(image)

    def test_extents_file_cannot_require_its_own_overflow_bootstrap(self):
        image = fixture()
        plus.fork(image, 2 * BS + 192, 2 * BS, 2, 4, 1)
        self.refuses(image)

    def test_overflow_leaf_cycle_and_free_leaf_refuse(self):
        cycle = fixture()
        struct.pack_into(">I", cycle, 5 * BS, 1)
        self.refuses(cycle)
        free_leaf = fixture()
        free_leaf[4 * BS:5 * BS] = plus.header_node(1, 1, 2, allocated={0})
        self.refuses(free_leaf)

    def test_padding_is_ignored_as_required_by_tn1150(self):
        records = normal_records()
        altered = bytearray(records[0])
        altered[3] = 0x7f
        records[0] = bytes(altered)
        payload, _ = self.extract(fixture(records=records))
        self.assertEqual(payload, PAYLOAD)

    def test_physical_extent_order_can_decrease_without_reordering_payload(self):
        with mock.patch.dict(globals(), ROM_BLOCKS=list(reversed(ROM_BLOCKS))):
            payload, _ = self.extract(fixture())
        self.assertEqual(payload, PAYLOAD)

    def test_empty_overflow_record_refuses(self):
        records = normal_records()
        records[1] = overflow_record(ROM_CNID, 16, [])
        self.refuses(fixture(records=records))

    def test_complete_allocation_required_even_when_logical_bytes_are_inline(self):
        image = fixture(records=[])
        leaf_at = 12 * BS
        key_length = struct.unpack_from(">H", image, leaf_at + 14)[0]
        fork_at = leaf_at + 14 + 2 + key_length + 88
        struct.pack_into(">Q", image, fork_at, BS)
        self.refuses(image)

    def test_catalog_and_overflow_limits_refuse_before_tree_io(self):
        from sheeplib import hfsplus_rom
        for constant, limit, forbidden in (("MAX_CATALOG_BYTES", BS, "catalog"),
                                           ("MAX_OVERFLOW_BYTES", BS, "extents overflow")):
            labels = []
            original = receipt.Reader.read

            def observed_read(reader, offset, count, what="read"):
                labels.append(what)
                return original(reader, offset, count, what)

            with self.subTest(constant=constant), \
                    mock.patch.object(hfsplus_rom, constant, limit), \
                    mock.patch.object(receipt.Reader, "read", observed_read):
                self.refuses(fixture())
            self.assertNotIn(forbidden, labels)
            self.assertNotIn("ROM data fork", labels)

    def test_empty_primary_cannot_be_bootstrapped_by_logical_zero_overflow(self):
        records = [overflow_record(ROM_CNID, 0, [(x, 1) for x in ROM_BLOCKS[:8]]),
                   *normal_records()]
        image = fixture(records=records)
        leaf_at = 12 * BS
        key_length = struct.unpack_from(">H", image, leaf_at + 14)[0]
        fork_at = leaf_at + 14 + 2 + key_length + 88
        image[fork_at + 16:fork_at + 80] = bytes(64)
        self.refuses(image)

    def test_catalog_provenance_maps_cross_extent_record_without_extent_scan(self):
        from sheeplib.hfsplus_rom import RomVolume
        self.source.write_bytes(large_node_catalog_fixture())
        reader = receipt.Reader(self.source)
        self.addCleanup(reader.close)
        volume = RomVolume(reader, 0, TOTAL)
        inventory = volume.catalog_inventory()
        file_item = next(item for item in inventory if item["cnid"] == ROM_CNID)
        record = file_item["recordSpan"]
        self.assertGreater(len(record.raw), BS)

        class IndexedOnly:
            def __init__(self, values):
                self.values, self.accesses = values, []

            def __iter__(self):
                raise AssertionError("mapping scanned all catalog extents")

            def __len__(self):
                return len(self.values)

            def __getitem__(self, index):
                self.accesses.append(index)
                return self.values[index]

        indexed = IndexedOnly(volume.catalog.extents)
        volume.catalog.extents = indexed
        with mock.patch.object(receipt, "checked_span", wraps=receipt.checked_span) as geometry:
            spans = volume.fork_physical_spans(volume.catalog,
                record.fork_logical_start, record.fork_logical_end, "catalog record")
            self.assertEqual(len(spans), 2)
            self.assertEqual(geometry.call_count, 0, "mapping revalidated every extent")
            reconstructed = b"".join(reader.read(span["start"], span["end"] - span["start"])
                                     for span in spans)
            self.assertEqual(reconstructed, record.raw)
            self.assertEqual(spans, file_item["recordPhysicalSpans"])
            self.assertEqual(len(indexed.accesses), 2)
            geometry.reset_mock()
            for position in (0, BS, volume.catalog.logical_size):
                self.assertEqual(volume.fork_physical_spans(
                    volume.catalog, position, position, "empty"), [])
            self.assertEqual(len(indexed.accesses), 2)
            self.assertEqual(geometry.call_count, 0)
            for start, end in ((-1, 0), (1, 0), (0, volume.catalog.logical_size + 1)):
                with self.subTest(start=start, end=end), self.assertRaises(receipt.ReceiptError):
                    volume.fork_physical_spans(volume.catalog, start, end, "invalid")

    def test_diagnostic_reader_keeps_its_primary_only_contract(self):
        self.source.write_bytes(fixture(catalog_overflow=True))
        reader = receipt.Reader(self.source)
        self.addCleanup(reader.close)
        with self.assertRaisesRegex(receipt.ReceiptError, "catalog primary extents are incomplete"):
            receipt.Volume(reader, 0, TOTAL)

    def test_resolve_publishes_only_logical_rom_bytes_without_source_writes(self):
        original = bytes(fixture(catalog_overflow=True))
        self.source.write_bytes(original)
        spec = assets.AssetSpec(name="rom-newworld-922", size=len(PAYLOAD),
                                md5=hashlib.md5(PAYLOAD).hexdigest())
        cache = self.root / "cache"
        with mock.patch.object(assets, "load_manifest", return_value=({spec.name: spec}, 0)):
            binding = rom_media.resolve(self.source, cache)
        self.assertEqual(Path(binding["path"]).read_bytes(), PAYLOAD)
        self.assertEqual(self.source.read_bytes(), original)
        self.assertEqual(binding["family"], "v02.28")


if __name__ == "__main__":
    unittest.main()
