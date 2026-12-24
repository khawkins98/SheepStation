"""Synthetic, asset-free tests for ns_hfs_disk_receipt.py."""

import json
import os
import struct
import tempfile
import unittest
from pathlib import Path

import ns_hfs_disk_receipt as receipt

BS = 512
MAIN = 16
PROBE = 80
BASE = MAIN + 4                 # wrapper allocation start 3 + embedded start 1


def fork(buf, off, logical, total, start, count):
    struct.pack_into(">QII", buf, off, logical, 0, total)
    struct.pack_into(">II", buf, off + 16, start, count)


def node(kind, records, flink=0, blink=0):
    out = bytearray(BS)
    struct.pack_into(">IIbBHH", out, 0, flink, blink, kind, 1, len(records), 0)
    at = 14
    offsets = []
    for record in records:
        offsets.append(at)
        out[at:at + len(record)] = record
        at += len(record)
    offsets.append(at)
    for i, value in enumerate(offsets):
        struct.pack_into(">H", out, BS - 2 * (i + 1), value)
    return out


def header_node(first_leaf=0, last_leaf=0, total_nodes=1, allocated=None,
                free_count=None, map_bytes=None, flink=0, root=None, blink=0):
    rec = bytearray(106)
    root = first_leaf if root is None else root
    struct.pack_into(">HI", rec, 0, 0 if root == 0 else 1, root)
    struct.pack_into(">H", rec, 18, BS)
    struct.pack_into(">II", rec, 10, first_leaf, last_leaf)
    struct.pack_into(">I", rec, 22, total_nodes)
    allocated = set(range(total_nodes)) if allocated is None else set(allocated)
    struct.pack_into(">I", rec, 26,
                     total_nodes - len(allocated) if free_count is None else free_count)
    if map_bytes is None:
        bits = bytearray(BS - 256)
        for number in allocated:
            bits[number // 8] |= 1 << (7 - number % 8)
        map_bytes = bytes(bits)
    elif len(map_bytes) < BS - 256:
        map_bytes = map_bytes.ljust(BS - 256, b"\0")
    return node(1, [rec, bytes(128), map_bytes], flink=flink, blink=blink)


def map_node(bits, flink=0, blink=0):
    return node(2, [bits.ljust(BS - 20, b"\0")], flink=flink, blink=blink)


def catalog_record(cnid=100, size=512, total=1, extent_start=20,
                   name_text="VM Storage", primary_count=None, parent=2,
                   resource_size=0, resource_total=0, resource_start=0):
    name = name_text.encode("utf-16-be")
    key_len = 6 + len(name)
    key = struct.pack(">HIH", key_len, parent, len(name) // 2) + name
    value = bytearray(248)
    struct.pack_into(">H", value, 0, 2)
    struct.pack_into(">I", value, 8, cnid)
    fork(value, 88, size, total, extent_start,
         total if primary_count is None else primary_count)
    fork(value, 168, resource_size, resource_total, resource_start,
         resource_total)
    return key + value


def catalog_folder_record(cnid=10, parent=2, name_text="Folder"):
    name = name_text.encode("utf-16-be")
    key_len = 6 + len(name)
    key = struct.pack(">HIH", key_len, parent, len(name) // 2) + name
    value = bytearray(88)
    struct.pack_into(">H", value, 0, 1)
    struct.pack_into(">I", value, 8, cnid)
    return key + value


def apm_entry(buf, index, count, start, blocks, name, ptype):
    off = index * BS
    struct.pack_into(">H", buf, off, 0x504D)
    struct.pack_into(">III", buf, off + 4, count, start, blocks)
    buf[off + 16:off + 48] = name.encode()[:31].ljust(32, b"\0")
    buf[off + 48:off + 80] = ptype.encode()[:31].ljust(32, b"\0")


def image(cnid=100, size=512, total=1, extent_start=20, file_probe=False,
          primary_count=None):
    buf = bytearray(160 * BS)
    struct.pack_into(">HHI", buf, 0, 0x4552, BS, 160)
    apm_entry(buf, 1, 5, 1, 5, "Apple", "Apple_partition_map")
    apm_entry(buf, 2, 5, 8, 4, "ATA Driver", "Apple_Driver_ATA")
    apm_entry(buf, 3, 5, 12, 4, "Patch Partition", "Apple_Patches")
    apm_entry(buf, 4, 5, MAIN, 64, "untitled", "Apple_HFS")
    apm_entry(buf, 5, 5, PROBE, 64, "FileMappingProbe", "Apple_HFS")
    mdb = MAIN * BS + 2 * BS
    struct.pack_into(">H", buf, mdb, 0x4244)
    struct.pack_into(">I", buf, mdb + 20, BS)
    struct.pack_into(">H", buf, mdb + 28, 3)
    struct.pack_into(">HHH", buf, mdb + 124, 0x482B, 1, 50)
    vh = (BASE + 2) * BS
    struct.pack_into(">HH", buf, vh, 0x482B, 4)
    struct.pack_into(">IIIIII", buf, vh + 32, 1, 1, BS, 50, 20, 7)
    struct.pack_into(">III", buf, vh + 64, 200, 3, 0)
    fork(buf, vh + 112, BS, 1, 3, 1)
    fork(buf, vh + 192, BS, 1, 4, 1)
    catalog_blocks = 4 if file_probe else 2
    fork(buf, vh + 272, catalog_blocks * BS, catalog_blocks, 5, catalog_blocks)
    buf[(BASE + 4) * BS:(BASE + 5) * BS] = header_node()
    buf[(BASE + 5) * BS:(BASE + 6) * BS] = header_node(
        2 if file_probe else 1, 3 if file_probe else 1, catalog_blocks,
        root=1 if file_probe else 1)
    if file_probe:
        buf[(BASE + 6) * BS:(BASE + 7) * BS] = node(0, [b"index"])
    leaf_start = BASE + 7 if file_probe else BASE + 6
    buf[leaf_start * BS:(leaf_start + 1) * BS] = node(
        -1, [catalog_folder_record(2, 1, "untitled"),
             catalog_record(cnid, size, total, extent_start,
                            primary_count=primary_count)], flink=3 if file_probe else 0)
    if file_probe:
        buf[(BASE + 8) * BS:(BASE + 9) * BS] = node(
            -1, [catalog_record(300, 512, 1, 30, "FileMappingProbe")], blink=2)
    return buf


class ReceiptFixture(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def write(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        return path

    def pair(self, source, clone):
        return self.write("source.dsk", source), self.write("clone.dsk", clone)

    def volume(self, data):
        path = self.write("volume.dsk", data)
        reader = receipt.Reader(path)
        parts = receipt.parse_apm(reader)
        _part, volume, _rejected = receipt.select_volume(reader, parts, "untitled")
        self.addCleanup(reader.close)
        return volume

    def test_detailed_btree_spans_preserve_projection_and_structure(self):
        tree = bytes(header_node(1, 1, 2) + node(-1, [b"one", b"two"]))
        detailed = receipt.btree_record_spans(tree, "fixture")
        self.assertEqual(receipt.btree_records(tree, "fixture"), [b"one", b"two"])
        first = detailed["records"][0]
        self.assertEqual((first.node_number, first.node_kind, first.record_index), (1, -1, 0))
        self.assertEqual(first.fork_logical_start, BS + 14)
        roles = {(x.node_number, x.role) for x in detailed["structural"]}
        for expected in ((0, "descriptor"), (0, "header-record"), (0, "offset-table"),
                         (1, "descriptor"), (1, "offset-table")):
            self.assertIn(expected, roles)
        for node_number in range(2):
            spans = [x for x in detailed["structural"] if x.node_number == node_number]
            self.assertEqual(sum(x.local_end - x.local_start for x in spans), BS)
            self.assertEqual([(x.local_start, x.local_end) for x in spans],
                             sorted((x.local_start, x.local_end) for x in spans))

    def test_all_allocated_index_map_and_unreachable_nodes_have_complete_coverage(self):
        tree = bytes(header_node(2, 2, 4) + node(0, [b"index"]) +
                     node(-1, [b"leaf"]) + node(0, [b"unreachable-index"]))
        detailed = receipt.btree_record_spans(tree, "fixture")
        self.assertEqual([x["kind"] for x in detailed["allocatedNodes"]], [1, 0, -1, 0])
        self.assertEqual([x.raw for x in detailed["records"]], [b"leaf"])
        for node_number in range(4):
            spans = [x for x in detailed["structural"] if x.node_number == node_number]
            self.assertEqual(sum(x.local_end - x.local_start for x in spans), BS)

    def test_btree_allocation_bitmap_authenticates_nodes_and_free_space(self):
        tree = bytearray(header_node(1, 1, 3, allocated={0, 1}) +
                         node(-1, [b"leaf"]) + bytes([0xa5]) * BS)
        detailed = receipt.btree_record_spans(bytes(tree), "fixture")
        self.assertEqual([x["nodeNumber"] for x in detailed["allocatedNodes"]], [0, 1])
        self.assertEqual([(x.node_number, x.role, x.raw) for x in detailed["freeNodes"]],
                         [(2, "unallocated-node", bytes([0xa5]) * BS)])

        cases = []
        cases.append((bytes(header_node(1, 1, 3, allocated={0, 2}, root=2) +
                            node(-1, [b"leaf"]) + node(0, [b"root"])),
                      "live leaf node is marked free"))
        cases.append((bytes(header_node(0, 0, 2) + node(5, [])),
                      "invalid fixture B-tree node kind"))
        cases.append((bytes(header_node(1, 1, 2, free_count=1) + node(-1, [b"leaf"])),
                      "freeNodes disagrees"))
        cases.append((bytes(header_node(1, 1, 2, map_bytes=b"\xc1") +
                            node(-1, [b"leaf"])), "tail bits"))
        for tree_bytes, message in cases:
            with self.subTest(message=message), self.assertRaisesRegex(receipt.ReceiptError, message):
                receipt.btree_record_spans(tree_bytes, "fixture")

    def test_btree_allocation_bitmap_two_map_node_continuation_and_ordering(self):
        total, first_map, second_map = 6000, 5998, 5999
        allocated = {0, 1, first_map, second_map}
        bitmap = bytearray((BS - 256) + 2 * (BS - 20))
        for number in allocated:
            bitmap[number // 8] |= 1 << (7 - number % 8)
        tree = bytearray(total * BS)
        tree[0:BS] = header_node(1, 1, total, allocated=allocated,
                                 map_bytes=bytes(bitmap[:BS - 256]), flink=first_map)
        tree[BS:2 * BS] = node(-1, [b"leaf"])
        tree[first_map * BS:(first_map + 1) * BS] = map_node(
            bytes(bitmap[BS - 256:BS - 256 + BS - 20]), flink=second_map)
        tree[second_map * BS:(second_map + 1) * BS] = map_node(
            bytes(bitmap[BS - 256 + BS - 20:]))
        detailed = receipt.btree_record_spans(bytes(tree), "fixture")
        self.assertEqual([x["nodeNumber"] for x in detailed["allocatedNodes"]],
                         [0, 1, first_map, second_map])

        variants = []
        broken = bytearray(tree)
        broken[first_map * BS:(first_map + 1) * BS] = map_node(
            bytes(bitmap[BS - 256:BS - 256 + BS - 20]), flink=second_map, blink=1)
        variants.append((broken, "invalid fixture B-tree map node"))
        premature = bytearray(tree); struct.pack_into(">I", premature, first_map * BS, 0)
        variants.append((premature, "truncated"))
        swapped = bytearray(tree); struct.pack_into(">I", swapped, 0, second_map)
        variants.append((swapped, "truncated"))
        map_free = bytearray(tree)
        bitmap_byte = first_map // 8
        continuation_offset = bitmap_byte - ((BS - 256) + (BS - 20))
        map_free[second_map * BS + 14 + continuation_offset] &= ~(1 << (7 - first_map % 8))
        variants.append((map_free, "map node is marked free"))
        trailing_total, trailing_map, extra_map = 2050, 2048, 2049
        trailing_bits = bytearray((BS - 256) + (BS - 20))
        for number in (0, 1, trailing_map, extra_map):
            trailing_bits[number // 8] |= 1 << (7 - number % 8)
        trailing = bytearray(trailing_total * BS)
        trailing[0:BS] = header_node(1, 1, trailing_total,
                                     allocated={0, 1, trailing_map, extra_map},
                                     map_bytes=bytes(trailing_bits[:BS - 256]),
                                     flink=trailing_map)
        trailing[BS:2 * BS] = node(-1, [b"leaf"])
        trailing[trailing_map * BS:(trailing_map + 1) * BS] = map_node(
            bytes(trailing_bits[BS - 256:]), flink=extra_map)
        trailing[extra_map * BS:(extra_map + 1) * BS] = map_node(b"")
        variants.append((trailing, "trailing"))
        for variant, message in variants:
            with self.subTest(message=message), self.assertRaisesRegex(receipt.ReceiptError, message):
                receipt.btree_record_spans(bytes(variant), "fixture")

    def test_header_extra_record_refuses(self):
        header = header_node()
        # Rebuild a formally valid header node with an unexpected fourth record.
        rec = bytearray(106); struct.pack_into(">H", rec, 18, BS); struct.pack_into(">I", rec, 22, 1)
        bad = bytes(node(1, [rec, bytes(32), b"\x80", b"extra"]))
        with self.assertRaisesRegex(receipt.ReceiptError, "exactly three"):
            receipt.btree_record_spans(bad, "fixture")

    def test_btree_root_topology_refuses_invalid_empty_and_nonempty_states(self):
        cases = (
            (bytes(header_node(1, 1, 2, root=1) + map_node(b"")), "root node kind"),
            (bytes(header_node(0, 0, 2, allocated={0}, root=1) + bytes(BS)),
             "root node is marked free"),
            (bytes(header_node(0, 0, 2, root=3) + node(-1, [b"leaf"])),
             "root node is marked free or outside"),
            (bytes(header_node(1, 1, 2, root=0) + node(-1, [b"leaf"])),
             "nonempty"),
            (bytes(header_node(0, 0, 2, root=1) + node(-1, [b"leaf"])),
             "nonempty"),
            (bytes(header_node(1, 2, 3, root=1) +
                   node(-1, [b"first"], flink=2) + node(-1, [b"last"], blink=1)),
             "leaf root disagrees"),
        )
        for tree, message in cases:
            with self.subTest(message=message), self.assertRaisesRegex(receipt.ReceiptError, message):
                receipt.btree_record_spans(tree, "fixture")
        empty = receipt.btree_record_spans(bytes(header_node()), "fixture")
        self.assertEqual(empty["records"], [])

    def test_full_catalog_inventory_folders_files_resource_forks_and_paths(self):
        data = image()
        vh = (BASE + 2) * BS
        fork(data, vh + 272, 4 * BS, 4, 5, 4)
        data[(BASE + 5) * BS:(BASE + 6) * BS] = header_node(2, 3, 4, root=1)
        data[(BASE + 6) * BS:(BASE + 7) * BS] = node(0, [b"index"])
        data[(BASE + 7) * BS:(BASE + 8) * BS] = node(-1, [
            catalog_folder_record(2, 1, "untitled"),
            catalog_folder_record(10, 2, "Folder"),
        ], flink=3)
        data[(BASE + 8) * BS:(BASE + 9) * BS] = node(-1, [
            catalog_record(100, 1024, 2, 20, "VM Storage", parent=10,
                           resource_size=512, resource_total=1, resource_start=30),
        ], blink=2)
        volume = self.volume(data)
        inventory = volume.catalog_inventory()
        self.assertEqual([(x["cnid"], x["type"], x["path"]) for x in inventory],
                         [(2, "folder", "/"), (10, "folder", "/Folder"),
                          (100, "file", "/Folder/VM Storage")])
        vm = inventory[2]
        self.assertEqual(vm["dataFork"]["extents"], [[20, 2]])
        self.assertEqual(vm["resourceFork"]["extents"], [[30, 1]])
        self.assertEqual(vm["recordSpan"].node_number, 3)

    def test_fragmented_catalog_maps_fork_logical_records_to_physical_spans(self):
        data = image()
        vh = (BASE + 2) * BS
        struct.pack_into(">QII", data, vh + 272, 2 * BS, 0, 2)
        struct.pack_into(">IIII", data, vh + 272 + 16, 5, 1, 10, 1)
        data[(BASE + 10) * BS:(BASE + 11) * BS] = data[(BASE + 6) * BS:(BASE + 7) * BS]
        data[(BASE + 6) * BS:(BASE + 7) * BS] = bytes(BS)
        volume = self.volume(data)
        inventory = volume.catalog_inventory()
        vm = next(x for x in inventory if x["cnid"] == 100)
        self.assertEqual(vm["recordSpan"].fork_logical_start, BS + vm["recordSpan"].local_start)
        self.assertEqual(vm["recordPhysicalSpans"], [{
            "start": (BASE + 10) * BS + vm["recordSpan"].local_start,
            "end": (BASE + 10) * BS + vm["recordSpan"].local_end,
        }])
        self.assertEqual(volume.fork_physical_spans(
            volume.catalog, BS - 10, BS + 10, "crossing fixture"), [{
                "start": (BASE + 5) * BS + BS - 10,
                "end": (BASE + 5) * BS + BS,
            }, {
                "start": (BASE + 10) * BS,
                "end": (BASE + 10) * BS + 10,
            }])
        with self.assertRaisesRegex(receipt.ReceiptError, "primary extents are incomplete"):
            volume.fork_physical_spans(receipt.Fork(BS, 2, [receipt.Extent(5, 1)]),
                                       0, BS, "partial fixture")
        with self.assertRaisesRegex(receipt.ReceiptError, "outside image"):
            volume.fork_physical_spans(receipt.Fork(BS, 1, [receipt.Extent(999, 1)]),
                                       0, BS, "range fixture")

    def test_catalog_root_parent_orphan_nonfolder_and_cycle_refuse(self):
        cases = []
        missing = image(); missing[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, [catalog_record()])
        cases.append((missing, "root"))
        bad_root = image(); bad_root[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, [
            catalog_folder_record(2, 0, "untitled"), catalog_record()])
        cases.append((bad_root, "root"))
        orphan = image(); orphan[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, [
            catalog_folder_record(2, 1, "untitled"), catalog_folder_record(10, 99, "Orphan")])
        cases.append((orphan, "parent CNID 99"))
        nonfolder = image(); nonfolder[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, [
            catalog_folder_record(2, 1, "untitled"), catalog_record(10, name_text="Parent"),
            catalog_folder_record(11, 10, "Child")])
        cases.append((nonfolder, "not a folder"))
        cycle = image(); cycle[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, [
            catalog_folder_record(2, 1, "untitled"), catalog_folder_record(10, 11, "A"),
            catalog_folder_record(11, 10, "B")])
        cases.append((cycle, "cycle"))
        for data, message in cases:
            with self.subTest(message=message), self.assertRaisesRegex(receipt.ReceiptError, message):
                self.volume(data).catalog_inventory()

    def test_catalog_inventory_refuses_duplicate_cnid_and_name(self):
        cases = (
            [catalog_folder_record(2, 1, "untitled"),
             catalog_folder_record(100, name_text="A"),
             catalog_folder_record(100, name_text="B")],
            [catalog_folder_record(2, 1, "untitled"),
             catalog_folder_record(100), catalog_folder_record(101)],
        )
        for records in cases:
            with self.subTest(records=len(records)):
                data = image()
                data[(BASE + 6) * BS:(BASE + 7) * BS] = node(-1, records)
                with self.assertRaisesRegex(receipt.ReceiptError, "duplicate catalog"):
                    self.volume(data).catalog_inventory()

    def test_catalog_named_compatibility_delegates_to_inventory(self):
        volume = self.volume(image())
        first = volume.catalog_inventory()
        first[0]["name"] = "caller mutation"
        self.assertEqual(volume.catalog_inventory()[0]["name"], "untitled")
        self.assertEqual(volume.catalog_named("VM Storage"), {
            "cnid": 100, "size": 512, "totalBlocks": 1, "extents": [[20, 1]],
            "extent_coverage": "full", "primary_extent_blocks": 1})
        self.assertIsNone(volume.catalog_named("Absent"))

    def test_changed_sector_bytes_exposes_exact_direction_and_masks(self):
        before, after = bytearray(2 * BS), bytearray(2 * BS)
        before[3:6] = b"\xff\x0f\xaa"
        after[3:6] = b"\x0f\x1f\xaa"
        source, clone = self.pair(before, after)
        left, right = receipt.Reader(source), receipt.Reader(clone)
        try:
            rows, counts = receipt.changed_sector_bytes(left, right, [(0, 2, "user_data")])
        finally:
            left.close(); right.close()
        self.assertEqual(counts, {"user_data": 1})
        self.assertEqual(rows[0]["changedOffsets"], [3, 4])
        self.assertEqual(rows[0]["changedRanges"], [[3, 5]])
        self.assertEqual((rows[0]["old"][3:5], rows[0]["new"][3:5]),
                         (b"\xff\x0f", b"\x0f\x1f"))
        left, right = receipt.Reader(source), receipt.Reader(clone)
        try:
            light, _ = receipt.changed_sectors(left, right, [(0, 2, "user_data")])
        finally:
            left.close(); right.close()
        self.assertEqual(light, [{"sector": x["sector"], "class": x["class"]} for x in rows])

    def test_sector_compare_refuses_unequal_partial_and_scales_cap(self):
        for left_data, right_data in ((bytes(BS), bytes(2 * BS)),
                                      (bytes(BS + 1), bytes(BS + 1))):
            source, clone = self.pair(left_data, right_data)
            left, right = receipt.Reader(source), receipt.Reader(clone)
            try:
                with self.assertRaisesRegex(receipt.ReceiptError, "equal whole-sector"):
                    receipt.changed_sector_bytes(left, right, [(0, 2, "user_data")])
            finally:
                left.close(); right.close()
        before, after = bytearray(64 * BS), bytearray(64 * BS)
        for sector in range(41):
            after[sector * BS] = 1
        source, clone = self.pair(before, after)
        left, right = receipt.Reader(source), receipt.Reader(clone)
        try:
            with self.assertRaisesRegex(receipt.ReceiptError, "configured cap 40"):
                receipt.changed_sector_bytes(left, right, [(0, 64, "user_data")], max_changed=40)
        finally:
            left.close(); right.close()

    def test_schema_v1_golden_unchanged_decode(self):
        source, clone = self.pair(image(), image())
        got = receipt.decode(source, clone)
        got["source"], got["clone"] = "<source>", "<clone>"
        canonical = json.dumps(got, sort_keys=True, separators=(",", ":")).encode()
        golden = (b'{"changedSectorCounts":{},"changedSectors":[],"clone":"<clone>",'
                  b'"controls":{"extentsOverflow":"unchanged",'
                  b'"fileMappingProbeCatalogRecord":{"bounded_to_primary_extents":false,'
                  b'"clone":null,"extent_interpretation":"all declared extents are represented '
                  b'by primary extents","mutation":"absent","source":null},'
                  b'"fileMappingProbePartition":{"partition_changed_sector_count":0,'
                  b'"partition_indexes":[5],"state":"present"},'
                  b'"interpretation":"user_data is region classification, not proof of file '
                  b'ownership; zero/unchanged controls do not establish absence of runtime '
                  b'behavior","userDataSectorCount":0},"mainVolume":{"hfsAnnexBytes":0,'
                  b'"index":4,"name":"untitled","rejectedCandidates":[{"index":5,'
                  b'"name":"FileMappingProbe","reason":"invalid HFS+ volume header"}]},'
                  b'"schema":"newsheep-hfs-disk-mutation-receipt-v1","source":"<source>",'
                  b'"vmStorage":{"bounded_to_primary_extents":false,"clone":{"cnid":100,'
                  b'"extent_coverage":"full","extents":[[20,1]],"primary_extent_blocks":1,'
                  b'"size":512,"totalBlocks":1},"extent_interpretation":"all declared '
                  b'extents are represented by primary extents","mutation":"unchanged",'
                  b'"source":{"cnid":100,"extent_coverage":"full","extents":[[20,1]],'
                  b'"primary_extent_blocks":1,"size":512,"totalBlocks":1}},'
                  b'"volumeCounterDelta":{"fileCount":0,"folderCount":0,"freeBlocks":0,'
                  b'"nextAllocation":0,"nextCatalogID":0,"writeCount":0}}')
        self.assertEqual(canonical, golden)

    def test_classifies_every_change_and_nonzero_controls(self):
        before, after = image(), image(size=1024, total=2, extent_start=21)
        after[1 * BS + 100] ^= 1
        after[8 * BS] ^= 1
        after[12 * BS] ^= 1
        after[(MAIN + 2) * BS + 200] ^= 1
        after[(BASE + 2) * BS + 32] ^= 1
        after[(BASE + 3) * BS] ^= 1
        after[(BASE + 4) * BS] ^= 1
        after[(BASE + 20) * BS] ^= 1
        after[PROBE * BS] ^= 1
        source, clone = self.pair(before, after)
        got = receipt.decode(source, clone, main_partition="untitled")
        self.assertGreater(len(got["changedSectors"]), 0)
        self.assertEqual(sum(got["changedSectorCounts"].values()), len(got["changedSectors"]))
        for label in ("APM", "driver", "patch", "wrapper MDB", "HFS+ VH",
                      "allocation bitmap", "extents overflow", "catalog", "user_data"):
            self.assertGreater(got["changedSectorCounts"][label], 0, label)
        self.assertGreater(got["controls"]["fileMappingProbePartition"]
                           ["partition_changed_sector_count"], 0)
        self.assertGreater(got["controls"]["userDataSectorCount"], 0)
        self.assertEqual(got["vmStorage"]["mutation"], "resized-and-relocated")

    def test_catalog_identity_change_is_not_called_recreate(self):
        source, clone = self.pair(image(), image(cnid=101))
        got = receipt.decode(source, clone)
        self.assertEqual(got["vmStorage"]["mutation"], "catalog_identity_changed")
        self.assertNotIn("recreat", json.dumps(got).lower())

    def test_probe_partition_absent_and_file_only_are_explicit(self):
        absent = image()
        absent[5 * BS + 16:5 * BS + 48] = b"NotTheProbe\0".ljust(32, b"\0")
        source, clone = self.pair(absent, absent)
        control = receipt.decode(source, clone)["controls"]
        self.assertEqual(control["fileMappingProbePartition"], {
            "state": "absent", "partition_indexes": [],
            "partition_changed_sector_count": None})
        self.assertEqual(control["fileMappingProbeCatalogRecord"]["mutation"], "absent")

        file_only = image(file_probe=True)
        file_only[5 * BS + 16:5 * BS + 48] = b"NotTheProbe\0".ljust(32, b"\0")
        source, clone = self.pair(file_only, file_only)
        control = receipt.decode(source, clone)["controls"]
        self.assertEqual(control["fileMappingProbePartition"]["state"], "absent")
        self.assertEqual(control["fileMappingProbeCatalogRecord"]["mutation"], "unchanged")
        self.assertIsNotNone(control["fileMappingProbeCatalogRecord"]["source"])

    def test_unpartitioned_and_alternate_metadata_sectors(self):
        before, after = image(), image()
        after[150 * BS] ^= 1
        after[(MAIN + 64 - 2) * BS + 200] ^= 1       # alternate wrapper MDB
        after[(BASE + 50 - 2) * BS + 200] ^= 1       # alternate HFS+ VH
        source, clone = self.pair(before, after)
        got = receipt.decode(source, clone)
        self.assertEqual(got["changedSectorCounts"]["unpartitioned"], 1)
        self.assertEqual(got["changedSectorCounts"]["wrapper MDB"], 1)
        self.assertEqual(got["changedSectorCounts"]["HFS+ VH"], 1)

    def test_total_blocks_cannot_overrun_embedded_extent(self):
        bad = image()
        struct.pack_into(">I", bad, (BASE + 2) * BS + 44, 51)
        source, clone = self.pair(bad, bad)
        with self.assertRaisesRegex(receipt.ReceiptError, "selected main volume rejected"):
            receipt.decode(source, clone, main_partition="untitled")

    def test_rejected_candidate_reason_is_in_receipt(self):
        source, clone = self.pair(image(), image())
        got = receipt.decode(source, clone)
        rejected = got["mainVolume"]["rejectedCandidates"]
        self.assertEqual([(x["index"], x["name"]) for x in rejected],
                         [(5, "FileMappingProbe")])
        self.assertTrue(rejected[0]["reason"])

    def test_partial_vm_extents_are_reported_not_rejected(self):
        partial = image(size=9 * BS, total=9, primary_count=1)
        source, clone = self.pair(partial, partial)
        vm = receipt.decode(source, clone)["vmStorage"]
        fact = vm["source"]
        self.assertEqual(fact["extent_coverage"], "partial")
        self.assertEqual(fact["primary_extent_blocks"], 1)
        self.assertTrue(vm["bounded_to_primary_extents"])
        before = image(size=9 * BS, total=9, primary_count=1, extent_start=20)
        after = image(size=9 * BS, total=9, primary_count=1, extent_start=21)
        source, clone = self.pair(before, after)
        vm = receipt.decode(source, clone)["vmStorage"]
        self.assertEqual(vm["mutation"], "primary-extents-relocated")
        self.assertIn("unseen", vm["extent_interpretation"])

    def test_exact_fill_and_spare_annex(self):
        source, clone = self.pair(image(), image())
        self.assertEqual(receipt.decode(source, clone)["mainVolume"]["hfsAnnexBytes"], 0)
        before, after = image(), image()
        for buf in (before, after):
            struct.pack_into(">I", buf, (BASE + 2) * BS + 44, 49)
        after[(BASE + 49) * BS] ^= 1
        source, clone = self.pair(before, after)
        got = receipt.decode(source, clone)
        self.assertEqual(got["mainVolume"]["hfsAnnexBytes"], BS)
        self.assertEqual(got["changedSectorCounts"]["hfs_annex"], 1)

    def test_unknown_partition_is_other_partition(self):
        before, after = image(), image()
        for buf in (before, after):
            buf[3 * BS + 16:3 * BS + 48] = b"Opaque\0".ljust(32, b"\0")
            buf[3 * BS + 48:3 * BS + 80] = b"Apple_Opaque\0".ljust(32, b"\0")
        after[12 * BS] ^= 1
        source, clone = self.pair(before, after)
        got = receipt.decode(source, clone)
        self.assertEqual(got["changedSectorCounts"], {"other_partition": 1})

    def test_auto_selection_refuses_two_valid_hfs_volumes(self):
        both = image()
        # Copy the complete wrapper volume into FileMappingProbe, making auto-selection ambiguous.
        both[PROBE * BS:(PROBE + 64) * BS] = both[MAIN * BS:(MAIN + 64) * BS]
        source, clone = self.pair(both, both)
        with self.assertRaisesRegex(receipt.ReceiptError, "ambiguous"):
            receipt.decode(source, clone)
        duplicate_name = image()
        duplicate_name[5 * BS + 16:5 * BS + 48] = b"untitled\0".ljust(32, b"\0")
        source, clone = self.pair(duplicate_name, duplicate_name)
        with self.assertRaisesRegex(receipt.ReceiptError, "ambiguous"):
            receipt.decode(source, clone, main_partition="untitled")

    def test_primary_extent_bound_refuses_catalog_continuation(self):
        bad = image()
        vh = (BASE + 2) * BS
        struct.pack_into(">I", bad, vh + 272 + 12, 3)
        source, clone = self.pair(bad, bad)
        with self.assertRaisesRegex(receipt.ReceiptError, "primary extents"):
            receipt.decode(source, clone, main_partition="untitled")

    def test_catalog_leaf_chain_skips_stale_node_and_rejects_cycle(self):
        good = image()
        vh = (BASE + 2) * BS
        fork(good, vh + 272, 3 * BS, 3, 5, 3)
        good[(BASE + 5) * BS:(BASE + 6) * BS] = header_node(2, 2, 3, allocated={0, 2})
        good[(BASE + 6) * BS:(BASE + 7) * BS] = bytes([0xa5]) * BS
        good[(BASE + 7) * BS:(BASE + 8) * BS] = node(
            -1, [catalog_folder_record(2, 1, "untitled"), catalog_record()], flink=0)
        source, clone = self.pair(good, good)
        self.assertEqual(receipt.decode(source, clone)["vmStorage"]["source"]["cnid"], 100)

        cycle = bytearray(good)
        struct.pack_into(">I", cycle, (BASE + 7) * BS, 2)
        source, clone = self.pair(cycle, cycle)
        with self.assertRaisesRegex(receipt.ReceiptError, "cycle"):
            receipt.decode(source, clone)

    def test_chunk_boundary_diff_and_interval_overlap(self):
        before = bytearray(2 * 1024 * 1024)
        after = bytearray(before)
        after[1024 * 1024 - BS] = 1
        after[1024 * 1024] = 1
        source, clone = self.pair(before, after)
        left, right = receipt.Reader(source), receipt.Reader(clone)
        try:
            changed, counts = receipt.changed_sectors(
                left, right, [(0, len(before) // BS, "unpartitioned")])
        finally:
            left.close(); right.close()
        self.assertEqual([x["sector"] for x in changed], [2047, 2048])
        self.assertEqual(counts, {"unpartitioned": 2})
        left, right = receipt.Reader(source), receipt.Reader(clone)
        try:
            with self.assertRaisesRegex(receipt.ReceiptError, "configured cap 1"):
                receipt.changed_sectors(left, right, [(0, len(before) // BS, "unpartitioned")],
                                        max_changed=1)
        finally:
            left.close(); right.close()
        with self.assertRaisesRegex(receipt.ReceiptError, "overlaps"):
            receipt._paint([(0, 10, "driver")], 2, 3, "catalog",
                           {"user_data"}, "catalog")

    def test_truncation_corruption_and_range_refuse(self):
        cases = []
        cases.append(image()[:-1])
        bad_sig = image(); struct.pack_into(">H", bad_sig, 0, 0); cases.append(bad_sig)
        bad_range = image(); struct.pack_into(">I", bad_range, 3 * BS + 8, 0xFFFFFFFF); cases.append(bad_range)
        bad_node = image(); struct.pack_into(">H", bad_node, (BASE + 5) * BS + 32, 123); cases.append(bad_node)
        cases.append(image(extent_start=99))
        bad_power = image(); struct.pack_into(">I", bad_power, (BASE + 2) * BS + 40, 1536); cases.append(bad_power)
        bad_kind = image(); struct.pack_into(">b", bad_kind, (BASE + 6) * BS + 8, 7); cases.append(bad_kind)
        overlap = image(); vh = (BASE + 2) * BS
        struct.pack_into(">QII", overlap, vh + 112, 2 * BS, 0, 2)
        struct.pack_into(">IIII", overlap, vh + 112 + 16, 3, 1, 3, 1)
        cases.append(overlap)
        for i, bad in enumerate(cases):
            with self.subTest(case=i):
                source, clone = self.pair(bad, bad)
                with self.assertRaises((receipt.ReceiptError, struct.error)):
                    receipt.decode(source, clone, main_partition="untitled")

    def test_checked_span_overflow_and_negative_refuse(self):
        for start, count in ((-1, 1), (1, -1), (receipt.MAX_U64, 2)):
            with self.subTest(start=start, count=count), self.assertRaises(receipt.ReceiptError):
                receipt.checked_span(start, count, receipt.MAX_U64, "test")

    def test_source_identity_subset_match_mismatch_and_ambiguity(self):
        source, clone = self.pair(image(), image())
        st = source.stat()
        record = self.root / "launch.json"
        record.write_text(json.dumps({"source": {"st_dev": st.st_dev, "st_ino": st.st_ino,
                                                   "st_size": st.st_size,
                                                   "st_mtime_ns": st.st_mtime_ns}}))
        receipt.decode(source, clone, record)
        record.write_text(json.dumps({"source": {"size": st.st_size + 1}}))
        with self.assertRaisesRegex(receipt.ReceiptError, "does not match"):
            receipt.decode(source, clone, record)
        record.write_text(json.dumps({"size": st.st_size, "source": {"size": st.st_size}}))
        with self.assertRaisesRegex(receipt.ReceiptError, "one complete"):
            receipt.decode(source, clone, record)
        record.write_text('{"source":{"mtime":0.5}}')
        with self.assertRaisesRegex(receipt.ReceiptError, "whole integer"):
            receipt.decode(source, clone, record)
        record.write_text(f"ata_clone_source_size={st.st_size}\n"
                          f"ata_clone_source_mtime={int(st.st_mtime)}\n"
                          f"ata_clone_source_file_id={st.st_dev}:{st.st_ino}\n")
        receipt.decode(source, clone, record)

    def test_retained_launch_empty_then_populated_identity_shape(self):
        source, clone = self.pair(image(), image())
        st = source.stat()
        canonical = (f"source:{source}:size={st.st_size}:mtime={int(st.st_mtime)}:"
                     f"file={st.st_dev}:{st.st_ino}")
        retained = (f"ata_clone_source={source}\n"
                    f"ata_clone_path={clone}\n"
                    f"ata_clone_source_size={st.st_size}\n"
                    f"ata_clone_source_mtime={int(st.st_mtime)}\n"
                    f"ata_clone_source_file_id={st.st_dev}:{st.st_ino}\n"
                    "ata_identity=\n"
                    "git_head=50713374e4f9c5ffe0098d8704d20f6c43a7f205\n"
                    f"ata_identity={canonical}\n")
        record = self.root / "launch"
        record.write_text(retained)
        receipt.decode(source, clone, record)

        record.write_text(retained + f"ata_identity={canonical}\n")
        with self.assertRaisesRegex(receipt.ReceiptError, "multiple populated"):
            receipt.decode(source, clone, record)
        record.write_text(retained + "ata_identity=conflicting\n")
        with self.assertRaisesRegex(receipt.ReceiptError, "multiple populated"):
            receipt.decode(source, clone, record)
        record.write_text(retained.replace(f"size={st.st_size}", f"size={st.st_size + 1}", 1))
        with self.assertRaisesRegex(receipt.ReceiptError, "conflicting.*aliases"):
            receipt.decode(source, clone, record)

        record.write_text("ata_clone_source_size=\nata_clone_source_mtime=\n"
                          "ata_clone_source_file_id=\nata_identity=\n")
        with self.assertRaisesRegex(receipt.ReceiptError, "lacks parseable"):
            receipt.decode(source, clone, record)

    def test_output_has_no_runtime_verdict_fields(self):
        source, clone = self.pair(image(), image())
        text = json.dumps(receipt.decode(source, clone)).lower()
        for forbidden in ("provider", "acceptance", "file-mapping", '"verdict"'):
            self.assertNotIn(forbidden, text)


if __name__ == "__main__":
    unittest.main()
