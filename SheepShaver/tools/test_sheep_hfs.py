"""Offline tests for #388's narrow classic-HFS file/fork reader.

The fixtures are emitted from raw, synthetic format bytes and contain no Apple
content.  The ROM-named file is deliberately localized and fragmented across
four non-adjacent extents; the fourth extent is reachable only through the HFS
extents-overflow B-tree.
"""

import importlib.util
import io
import struct
import tempfile
import unittest
from pathlib import Path

from sheeplib import hfs


_ROM_TOOL_PATH = Path(__file__).with_name("rom-from-media.py")
_ROM_TOOL_SPEC = importlib.util.spec_from_file_location("rom_from_media", _ROM_TOOL_PATH)
rom_from_media = importlib.util.module_from_spec(_ROM_TOOL_SPEC)
_ROM_TOOL_SPEC.loader.exec_module(rom_from_media)


BLOCK = 512
ALLOCATION_SIZE = 512
ALLOCATION_START_BLOCK = 8
ALLOCATION_BLOCKS = 24

CATALOG_START = 0
EXTENTS_START = 2
DATA_RUNS = (5, 7, 9, 11)
RESOURCE_RUN = 13

ROOT_CNID = 2
SYSTEM_FOLDER_CNID = 100
ROM_CNID = 101

ROM_TYPE = b"tbxi"
ROM_CREATOR = b"chrp"
ROM_DATA = b"A" * 512 + b"B" * 512 + b"C" * 512 + b"fragment-tail"
ROM_RESOURCE = b"resource-fork-decoy"


def _catalog_key(parent, name):
    encoded = name.encode("mac-roman")
    body = struct.pack(">BIB", 0, parent, len(encoded)) + encoded
    return bytes([len(body)]) + body


def _even(blob):
    return blob if len(blob) % 2 == 0 else blob + b"\0"


def _folder_record(parent, name, cnid):
    data = struct.pack(">BBHHI", 1, 0, 0, 0, cnid) + b"\0" * 60
    return _even(_catalog_key(parent, name)) + data


def _file_record(parent, name, cnid, *, data_extents, resource_extents):
    data = bytearray(102)
    data[0] = 2
    data[4:8] = ROM_TYPE
    data[8:12] = ROM_CREATOR
    struct.pack_into(">I", data, 20, cnid)
    struct.pack_into(">I", data, 26, len(ROM_DATA))
    struct.pack_into(">I", data, 36, len(ROM_RESOURCE))
    for index, (start, count) in enumerate(data_extents):
        struct.pack_into(">HH", data, 74 + index * 4, start, count)
    for index, (start, count) in enumerate(resource_extents):
        struct.pack_into(">HH", data, 86 + index * 4, start, count)
    return _even(_catalog_key(parent, name)) + bytes(data)


def _leaf_node(records):
    node = bytearray(BLOCK)
    struct.pack_into(">b", node, 8, -1)
    node[9] = 1
    struct.pack_into(">H", node, 10, len(records))
    cursor = 14
    offsets = [cursor]
    for record in records:
        node[cursor:cursor + len(record)] = record
        cursor += len(record)
        offsets.append(cursor)
    if cursor > BLOCK - 2 * len(offsets):
        raise AssertionError("synthetic B-tree leaf overflow")
    for index, offset in enumerate(offsets):
        struct.pack_into(">H", node, BLOCK - 2 * (index + 1), offset)
    return bytes(node)


def _header_node(first_leaf=1, last_leaf=1):
    node = bytearray(BLOCK)
    struct.pack_into(">b", node, 8, 1)
    struct.pack_into(">H", node, 10, 3)
    # BTHeaderRec begins at byte 14 in an HFS header node.
    struct.pack_into(">H", node, 14, 1)                 # tree depth
    struct.pack_into(">I", node, 16, first_leaf)        # root node
    struct.pack_into(">I", node, 24, first_leaf)        # first leaf
    struct.pack_into(">I", node, 28, last_leaf)         # last leaf
    struct.pack_into(">H", node, 32, BLOCK)             # node size
    return bytes(node)


def _overflow_record(file_block=3):
    # ExtKey: keyLen=7, forkType, fileNum, file-allocation-block number.
    key = bytes([7, hfs.DATA_FORK]) + struct.pack(">IH", ROM_CNID, file_block)
    extents = struct.pack(">HHHHHH", DATA_RUNS[3], 1, 0, 0, 0, 0)
    return key + extents


def synthetic_hfs(*, localized_folder="Systemordner", overflow_file_block=3,
                  include_rom=True, extra_candidate=False):
    catalog_records = [
        _folder_record(1, "Synthetic", ROOT_CNID),
        _folder_record(ROOT_CNID, localized_folder, SYSTEM_FOLDER_CNID),
    ]
    if include_rom:
        catalog_records.append(_file_record(
            SYSTEM_FOLDER_CNID,
            "Mac OS ROM",
            ROM_CNID,
            data_extents=[(block, 1) for block in DATA_RUNS[:3]],
            resource_extents=[(RESOURCE_RUN, 1)],
        ))
    if extra_candidate:
        catalog_records.append(_file_record(
            ROOT_CNID,
            "Other Boot ROM",
            ROM_CNID + 1,
            data_extents=[(block, 1) for block in DATA_RUNS[:3]],
            resource_extents=[(RESOURCE_RUN, 1)],
        ))
    catalog = _header_node() + _leaf_node(catalog_records)
    extents_tree = _header_node() + _leaf_node([_overflow_record(overflow_file_block)])

    image = bytearray((ALLOCATION_START_BLOCK + ALLOCATION_BLOCKS) * BLOCK)
    struct.pack_into(">H", image, 0, 0x4C4B)            # boot-block 'LK' for media.inspect

    mdb = bytearray(BLOCK)
    struct.pack_into(">H", mdb, 0, hfs.MDB_SIG)
    struct.pack_into(">H", mdb, 18, ALLOCATION_BLOCKS)
    struct.pack_into(">I", mdb, 20, ALLOCATION_SIZE)
    struct.pack_into(">H", mdb, 28, ALLOCATION_START_BLOCK)
    struct.pack_into(">I", mdb, 30, 200)
    volume_name = b"Synthetic"
    mdb[36] = len(volume_name)
    mdb[37:37 + len(volume_name)] = volume_name
    struct.pack_into(">I", mdb, 84, 1 if include_rom else 0)
    struct.pack_into(">I", mdb, 88, 2)
    struct.pack_into(">I", mdb, 92, SYSTEM_FOLDER_CNID)
    struct.pack_into(">I", mdb, 130, len(extents_tree))
    struct.pack_into(">HH", mdb, 134, EXTENTS_START, 2)
    struct.pack_into(">I", mdb, 146, len(catalog))
    struct.pack_into(">HH", mdb, 150, CATALOG_START, 2)
    image[hfs.MDB_OFFSET:hfs.MDB_OFFSET + BLOCK] = mdb

    allocation_base = ALLOCATION_START_BLOCK * BLOCK
    image[allocation_base + CATALOG_START * BLOCK:
          allocation_base + CATALOG_START * BLOCK + len(catalog)] = catalog
    image[allocation_base + EXTENTS_START * BLOCK:
          allocation_base + EXTENTS_START * BLOCK + len(extents_tree)] = extents_tree

    for index, block in enumerate(DATA_RUNS):
        chunk = ROM_DATA[index * BLOCK:(index + 1) * BLOCK]
        start = allocation_base + block * BLOCK
        image[start:start + len(chunk)] = chunk
    resource_start = allocation_base + RESOURCE_RUN * BLOCK
    image[resource_start:resource_start + len(ROM_RESOURCE)] = ROM_RESOURCE
    return bytes(image)


class HfsCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def volume(self, payload=None):
        path = self.root / "fixture.hfs"
        path.write_bytes(payload if payload is not None else synthetic_hfs())
        handle = path.open("rb")
        self.addCleanup(handle.close)
        return hfs.HfsVolume(handle, size=path.stat().st_size)

    def test_localized_catalog_lookup_uses_type_and_creator(self):
        volume = self.volume()
        matches = volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)
        self.assertEqual(len(matches), 1)
        self.assertEqual(volume.path_of(matches[0]), ("Systemordner", "Mac OS ROM"))

    def test_fragmented_data_fork_uses_overflow_extent(self):
        volume = self.volume()
        record = volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)[0]
        extents = volume.fork_extents(record)
        self.assertEqual(len(extents), 4)
        self.assertEqual([item.allocation_start for item in extents], list(DATA_RUNS))
        self.assertEqual([item.file_offset for item in extents], [0, 512, 1024, 1536])
        self.assertEqual(extents[-1].length, len(b"fragment-tail"))
        self.assertEqual(volume.read_fork(record), ROM_DATA)

    def test_data_and_resource_forks_are_not_confused(self):
        volume = self.volume()
        record = volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)[0]
        self.assertEqual(volume.read_fork(record), ROM_DATA)
        self.assertEqual(volume.read_fork(record, resource=True), ROM_RESOURCE)
        self.assertEqual(len(volume.fork_extents(record, resource=True)), 1)

    def test_fork_can_stream_in_bounded_chunks(self):
        volume = self.volume()
        record = volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)[0]
        chunks = list(volume.iter_fork_chunks(record, chunk_size=127))
        self.assertEqual(b"".join(chunks), ROM_DATA)
        self.assertLessEqual(max(map(len, chunks)), 127)
        destination = io.BytesIO()
        self.assertEqual(volume.copy_fork(record, destination, chunk_size=113), len(ROM_DATA))
        self.assertEqual(destination.getvalue(), ROM_DATA)

    def test_missing_rom_metadata_is_an_empty_result(self):
        volume = self.volume(synthetic_hfs(include_rom=False))
        self.assertEqual(volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR), [])

    def test_discontinuous_overflow_file_block_is_rejected(self):
        volume = self.volume(synthetic_hfs(overflow_file_block=4))
        record = volume.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)[0]
        with self.assertRaisesRegex(hfs.HfsError, "jumps from file block 3 to 4"):
            volume.read_fork(record)

    def test_rom_extractor_reports_real_extent_list_without_machfs(self):
        path = self.root / "localized-fragmented.hfs"
        path.write_bytes(synthetic_hfs())
        payload, report = rom_from_media.extract(str(path))
        self.assertEqual(payload, ROM_DATA)
        self.assertEqual(report["found_by"], "type/creator")
        self.assertEqual(report["rom_path"], "Systemordner:Mac OS ROM")
        self.assertEqual(report["extent_count"], 4)
        self.assertEqual(report["rsrc_len"], len(ROM_RESOURCE))
        self.assertIsNone(report["contiguous_at"])

    def test_multiple_candidates_use_conventional_path_only_as_tiebreak(self):
        path = self.root / "two-roms.hfs"
        path.write_bytes(synthetic_hfs(localized_folder="System Folder", extra_candidate=True))
        payload, report = rom_from_media.extract(str(path))
        self.assertEqual(payload, ROM_DATA)
        self.assertEqual(report["rom_path"], "System Folder:Mac OS ROM")
        self.assertIn("conventional path", report["found_by"])

    def test_multiple_nonconventional_candidates_are_rejected(self):
        path = self.root / "ambiguous.hfs"
        path.write_bytes(synthetic_hfs(extra_candidate=True))
        with self.assertRaisesRegex(rom_from_media.RomFromMediaError, "Refusing to guess"):
            rom_from_media.extract(str(path))

    def test_bare_and_wrapped_hfsplus_are_named_before_media_inspection(self):
        bare = bytearray(4096)
        bare[hfs.MDB_OFFSET:hfs.MDB_OFFSET + 2] = b"H+"
        bare_path = self.root / "bare-hfsplus.img"
        bare_path.write_bytes(bare)
        with self.assertRaisesRegex(rom_from_media.RomFromMediaError, r"HFS\+/HFSX"):
            rom_from_media.extract(str(bare_path))

        wrapped = bytearray(4096)
        wrapped[hfs.MDB_OFFSET:hfs.MDB_OFFSET + 2] = b"BD"
        wrapped[hfs.MDB_OFFSET + rom_from_media.MDB_EMBED_SIG:
                hfs.MDB_OFFSET + rom_from_media.MDB_EMBED_SIG + 2] = b"H+"
        wrapped_path = self.root / "wrapped-hfsplus.img"
        wrapped_path.write_bytes(wrapped)
        with self.assertRaisesRegex(rom_from_media.RomFromMediaError, r"HFS-WRAPPED HFS\+"):
            rom_from_media.extract(str(wrapped_path))


if __name__ == "__main__":
    unittest.main()
