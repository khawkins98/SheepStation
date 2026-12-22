"""Offline tests for #388's narrow classic-HFS file/fork reader.

The fixtures are emitted from raw, synthetic format bytes and contain no Apple
content.  The ROM-named file is deliberately localized and fragmented across
four non-adjacent extents; the fourth extent is reachable only through the HFS
extents-overflow B-tree.
"""

import hashlib
import importlib.util
import io
import struct
import tempfile
import unittest
from pathlib import Path

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import hfs, preformat as pf


_ROM_TOOL_PATH = Path(__file__).resolve().parents[1] / "core" / "rom-from-media.py"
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


def _build_fld_hash(entries: list[tuple[bytes, bytes]]) -> bytes:
    buf = bytearray()
    for ftype, raw_name in entries:
        buf += struct.pack(">4sHH", ftype, 0, len(raw_name)) + raw_name
        if len(buf) & 1:
            buf.append(0)
    return bytes(buf)


def _build_nfd_hash(entries: list[tuple[bytes, bytes, bytes, bytes]]) -> bytes:
    buf = bytearray(struct.pack(">H", len(entries)))
    for ftype, loc, parent_type, raw_name in entries:
        buf += struct.pack(">I4sI4s4s4s4sIB", 0, ftype, 0, loc, parent_type, b"icon", ftype, 0, len(raw_name))
        buf += raw_name
        if len(buf) & 1:
            buf.append(0)
    return bytes(buf)


def _build_vers_bytes(major_bcd: int, minor_bug_bcd: int, short_ver: str, long_ver: str = "") -> bytes:
    sv = short_ver.encode("ascii")
    lv = long_ver.encode("ascii")
    return struct.pack(">BBBBHB", major_bcd, minor_bug_bcd, 0x80, 0, 0, len(sv)) + sv + bytes([len(lv)]) + lv


def _raw_key(parent: int, raw_name: bytes) -> bytes:
    body = struct.pack(">BIB", 0, parent, len(raw_name)) + raw_name
    return bytes([len(body)]) + body


def _raw_folder(parent: int, raw_name: bytes, cnid: int) -> bytes:
    data = struct.pack(">BBHHI", 1, 0, 0, 0, cnid) + b"\0" * 60
    return _even(_raw_key(parent, raw_name)) + data


def _raw_file(parent: int, raw_name: bytes, cnid: int, ftype: bytes, creator: bytes,
              rlen: int, rext: list[tuple[int, int]]) -> bytes:
    data = bytearray(102)
    data[0] = 2
    data[4:8] = ftype
    data[8:12] = creator
    struct.pack_into(">I", data, 20, cnid)
    struct.pack_into(">I", data, 36, rlen)
    for idx, (start, count) in enumerate(rext):
        struct.pack_into(">HH", data, 86 + idx * 4, start, count)
    return _even(_raw_key(parent, raw_name)) + bytes(data)


def synthetic_japanese_hfs(*, ati_placement: str = "disabled") -> bytes:
    """Build a synthetic Shift-JIS (script 1) HFS image with 'zsys'/'MACS', 'itlc', 'fld#'/'nfd#'."""
    jp_sys = "システムフォルダ".encode("shift_jis")
    jp_ext = "機能拡張".encode("shift_jis")
    jp_dis = "機能拡張（使用停止）".encode("shift_jis")
    jp_util = "ユーティリティ".encode("shift_jis")
    jp_ati = "ATI 拡張".encode("shift_jis")

    itlc0 = struct.pack(">H", 1) + bytes(46)
    fld0 = _build_fld_hash([(b"extn", jp_ext)])
    nfd0 = _build_nfd_hash([
        (b"macs", b"spcf", b"blsf", jp_sys),
        (b"extn", b"relf", b"macs", jp_ext),
        (b"extD", b"relf", b"macs", jp_dis),
        (b"\x9fti\xc4", b"relf", b"root", jp_util),
    ])
    sys_rsrc = pf.build_resource_fork([
        ("itlc", 0, itlc0),
        ("fld#", 0, fld0),
        ("nfd#", 0, nfd0),
    ])
    ati_rsrc = pf.build_resource_fork([
        ("vers", 1, _build_vers_bytes(0x05, 0x65, "5.6.5", "5.6.5 synthetic")),
    ])

    ab = 512
    al_bl_st = 8
    cat_blocks = 4
    cursor = cat_blocks
    sys_cnt = (len(sys_rsrc) + ab - 1) // ab
    sys_start = cursor
    cursor += sys_cnt
    ati_cnt = (len(ati_rsrc) + ab - 1) // ab
    ati_start = cursor
    cursor += ati_cnt

    recs = [
        _raw_folder(1, b"JapaneseCD", ROOT_CNID),
        _raw_folder(ROOT_CNID, jp_sys, 10),
        _raw_folder(ROOT_CNID, jp_util, 11),
        _raw_folder(10, jp_ext, 12),
        _raw_folder(10, jp_dis, 13),
        _raw_file(10, b"System", 20, b"zsys", b"MACS", len(sys_rsrc), [(sys_start, sys_cnt)]),
    ]
    if ati_placement == "enabled":
        recs.append(_raw_file(12, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), [(ati_start, ati_cnt)]))
    elif ati_placement == "disabled":
        recs.append(_raw_file(13, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), [(ati_start, ati_cnt)]))

    node = 1024
    leaf = bytearray(node)
    struct.pack_into(">b", leaf, 8, -1)
    leaf[9] = 1
    struct.pack_into(">H", leaf, 10, len(recs))
    offs, at = [14], 14
    for r in recs:
        leaf[at:at + len(r)] = r
        at += len(r)
        offs.append(at)
    assert at <= node - 2 * len(offs)
    for i, v in enumerate(offs):
        struct.pack_into(">H", leaf, node - 2 * (i + 1), v)
    hdr = bytearray(node)
    struct.pack_into(">b", hdr, 8, 1)
    struct.pack_into(">HIIIIH", hdr, 14, 1, 1, len(recs), 1, 1, node)
    catalog = bytes(hdr) + bytes(leaf)

    total_blks = al_bl_st + cursor + 2
    img = bytearray(total_blks * ab)
    mdb = bytearray(ab)
    struct.pack_into(">H", mdb, 0, hfs.MDB_SIG)
    struct.pack_into(">H", mdb, 14, 3)
    struct.pack_into(">HI", mdb, 18, cursor + 2, ab)
    struct.pack_into(">H", mdb, 28, al_bl_st)
    struct.pack_into(">I", mdb, 30, 100)
    mdb[36] = 10
    mdb[37:47] = b"JapaneseCD"
    struct.pack_into(">I", mdb, 92, 10)
    struct.pack_into(">I", mdb, 146, len(catalog))
    struct.pack_into(">HH", mdb, 150, 0, cat_blocks)
    img[hfs.MDB_OFFSET:hfs.MDB_OFFSET + ab] = mdb
    # Set allocation bitmap bits for catalog + forks so validate_image_bounds passes.
    for blk in range(cursor):
        img[3 * ab + (blk >> 3)] |= 0x80 >> (blk & 7)
    base = al_bl_st * ab
    img[base:base + len(catalog)] = catalog
    img[base + sys_start * ab:base + sys_start * ab + len(sys_rsrc)] = sys_rsrc
    if ati_placement in ("enabled", "disabled"):
        img[base + ati_start * ab:base + ati_start * ab + len(ati_rsrc)] = ati_rsrc
    return bytes(img)


def synthetic_japanese_hfsplus_wrapped(*, ati_placement: str = "disabled") -> bytes:
    """Build a synthetic HFS-wrapped HFS+ image with UTF-16BE Japanese folders and ATI 'vers' 1."""
    jp_sys = "システムフォルダ"
    jp_ext = "機能拡張"
    jp_dis = "機能拡張（使用停止）"
    jp_ati = "ATI Graphics Accelerator"
    itlc0 = struct.pack(">H", 1) + bytes(46)
    nfd0 = _build_nfd_hash([
        (b"macs", b"spcf", b"blsf", jp_sys.encode("shift_jis")),
        (b"extn", b"relf", b"macs", jp_ext.encode("shift_jis")),
        (b"extD", b"relf", b"macs", jp_dis.encode("shift_jis")),
    ])
    sys_rsrc = pf.build_resource_fork([("itlc", 0, itlc0), ("nfd#", 0, nfd0)])
    ati_rsrc = pf.build_resource_fork([
        ("vers", 1, _build_vers_bytes(0x05, 0x58, "5.5.8")),
    ])

    blk_sz = 4096
    # Blocks inside embedded HFS+: 0=header, 1=alloc bitmap, 2=extents, 3=catalog, 4=sys rsrc, 5=ati rsrc
    total_hfsplus_blks = 8
    hfsplus = bytearray(total_hfsplus_blks * blk_sz)

    def _plus_key(parent: int, uname: str) -> bytes:
        u = uname.encode("utf-16-be")
        return struct.pack(">HIH", 6 + len(u), parent, len(uname)) + u

    def _plus_folder(parent: int, uname: str, cnid: int) -> bytes:
        rec = bytearray(88)
        struct.pack_into(">HHII", rec, 0, 1, 0, 0, cnid)
        return _plus_key(parent, uname) + bytes(rec)

    def _plus_file(parent: int, uname: str, cnid: int, ftype: bytes, creator: bytes,
                   rlen: int, rstart: int, rblks: int) -> bytes:
        rec = bytearray(248)
        struct.pack_into(">HHII", rec, 0, 2, 0, 0, cnid)
        rec[48:52] = ftype
        rec[52:56] = creator
        if rlen:
            struct.pack_into(">QII", rec, 168, rlen, rblks, rblks)
            struct.pack_into(">II", rec, 168 + 16, rstart, rblks)
        return _plus_key(parent, uname) + bytes(rec)

    sys_blks = (len(sys_rsrc) + blk_sz - 1) // blk_sz
    ati_blks = (len(ati_rsrc) + blk_sz - 1) // blk_sz
    cat_recs = [
        _plus_folder(1, "MacHD", 2),
        _plus_folder(2, jp_sys, 10),
        _plus_folder(10, jp_ext, 12),
        _plus_folder(10, jp_dis, 13),
        _plus_file(10, "System", 20, b"zsys", b"MACS", len(sys_rsrc), 4, sys_blks),
    ]
    if ati_placement == "enabled":
        cat_recs.append(_plus_file(12, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), 5, ati_blks))
    elif ati_placement == "disabled":
        cat_recs.append(_plus_file(13, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), 5, ati_blks))

    node = 4096
    cat_recs = [
        _plus_folder(1, "MacHD", 2),
        _plus_folder(2, jp_sys, 10),
        _plus_folder(10, jp_ext, 12),
        _plus_folder(10, jp_dis, 13),
        _plus_file(10, "System", 20, b"zsys", b"MACS", len(sys_rsrc), 5, sys_blks),
    ]
    if ati_placement == "enabled":
        cat_recs.append(_plus_file(12, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), 6, ati_blks))
    elif ati_placement == "disabled":
        cat_recs.append(_plus_file(13, jp_ati, 21, b"INIT", b"ATI ", len(ati_rsrc), 6, ati_blks))
    cat_hdr = pf._btree_header(node, 2, 516, len(cat_recs), blk_sz)
    cat_leaf = bytearray(node)
    struct.pack_into(">b", cat_leaf, 8, -1)
    cat_leaf[9] = 1
    struct.pack_into(">H", cat_leaf, 10, len(cat_recs))
    offs, at = [14], 14
    for r in cat_recs:
        cat_leaf[at:at + len(r)] = r
        at += len(r)
        offs.append(at)
    for i, v in enumerate(offs):
        struct.pack_into(">H", cat_leaf, node - 2 * (i + 1), v)
    hfsplus[3 * blk_sz:4 * blk_sz] = cat_hdr
    hfsplus[4 * blk_sz:5 * blk_sz] = cat_leaf
    hfsplus[5 * blk_sz:5 * blk_sz + len(sys_rsrc)] = sys_rsrc
    if ati_placement in ("enabled", "disabled"):
        hfsplus[6 * blk_sz:6 * blk_sz + len(ati_rsrc)] = ati_rsrc

    vh = bytearray(512)
    struct.pack_into(">HH", vh, 0, 0x482B, 4)
    struct.pack_into(">II", vh, 40, blk_sz, total_hfsplus_blks)
    struct.pack_into(">I", vh, 80, 10)  # finderInfo[0] = blessed System Folder
    struct.pack_into(">QII", vh, 112, blk_sz, 1, 1)
    struct.pack_into(">II", vh, 112 + 16, 1, 1)
    struct.pack_into(">QII", vh, 192, blk_sz, 1, 1)
    struct.pack_into(">II", vh, 192 + 16, 2, 1)
    struct.pack_into(">QII", vh, 272, 2 * blk_sz, 2, 2)
    struct.pack_into(">II", vh, 272 + 16, 3, 2)
    hfsplus[1024:1024 + 512] = vh

    # Minimal HFS wrapper around hfsplus starting at sector 8 (block 0 of 4096-byte wrapper alloc blocks)
    wrap_blks = total_hfsplus_blks
    wrap = bytearray((8 + wrap_blks * (blk_sz // 512)) * 512)
    mdb = bytearray(512)
    struct.pack_into(">H", mdb, 0, hfs.MDB_SIG)
    struct.pack_into(">H", mdb, 14, 3)
    struct.pack_into(">HI", mdb, 18, wrap_blks, blk_sz)
    struct.pack_into(">H", mdb, 28, 8)
    struct.pack_into(">HHH", mdb, 124, 0x482B, 0, wrap_blks)
    wrap[1024:1024 + 512] = mdb
    wrap[8 * 512:8 * 512 + len(hfsplus)] = hfsplus
    return bytes(wrap)


class LocalizedAndAtiDiagnosticCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def test_raw_name_and_script_decoding_keep_mac_roman_default(self):
        jp_bytes = "システムフォルダ".encode("shift_jis")
        img = synthetic_japanese_hfs()
        with io.BytesIO(img) as fh:
            vol = hfs.HfsVolume(fh, size=len(img))
            _files, folders = vol.catalog_records()
            sys_folder = next(f for f in folders if f.dirid == 10)
            self.assertEqual(sys_folder.raw_name, jp_bytes)
            self.assertEqual(sys_folder.name, jp_bytes.decode("mac-roman", "replace"))
            self.assertEqual(hfs.decode_hfs_name(sys_folder.raw_name, 1), "システムフォルダ")
            self.assertEqual(vol.path_of(sys_folder, script_code=1), ("システムフォルダ",))

    def test_japanese_classic_folders_and_ati_disabled_detection(self):
        p = self.root / "jp-disabled.hfs"
        payload = synthetic_japanese_hfs(ati_placement="disabled")
        p.write_bytes(payload)
        digest_before = hashlib.sha256(p.read_bytes()).hexdigest()

        with p.open("rb") as fh:
            vol = hfs.HfsVolume(fh, size=len(payload))
            cmap = hfs.discover_classic_folders(vol)
            self.assertIsNotNone(cmap)
            self.assertEqual(cmap.script_code, 1)
            self.assertEqual(cmap.folder_names[b"extD"], "機能拡張（使用停止）")
            self.assertEqual(cmap.folder_names[b"\x9fti\xc4"], "ユーティリティ")
            self.assertEqual(cmap.utilities_folder.dirid, 11)
            self.assertEqual(cmap.extensions_folder.dirid, 12)
            self.assertEqual(cmap.extensions_disabled_folder.dirid, 13)

        status = hfs.check_ati_extension_status(p)
        self.assertEqual(status.status, "disabled")
        self.assertEqual(status.version, "5.6.5")
        self.assertEqual(status.script_code, 1)
        self.assertIn("機能拡張（使用停止）", status.location)
        self.assertEqual(hashlib.sha256(p.read_bytes()).hexdigest(), digest_before)

    def test_japanese_ati_enabled_missing_and_hfsplus_wrapped(self):
        p_ok = self.root / "jp-ok.hfs"
        p_ok.write_bytes(synthetic_japanese_hfs(ati_placement="enabled"))
        res_ok = hfs.check_ati_extension_status(p_ok)
        self.assertEqual(res_ok.status, "ok")
        self.assertEqual(res_ok.version, "5.6.5")

        p_miss = self.root / "jp-missing.hfs"
        p_miss.write_bytes(synthetic_japanese_hfs(ati_placement="none"))
        res_miss = hfs.check_ati_extension_status(p_miss)
        self.assertEqual(res_miss.status, "missing")
        self.assertIn("機能拡張", res_miss.location)

        p_plus = self.root / "jp-wrapped.dsk"
        p_plus.write_bytes(synthetic_japanese_hfsplus_wrapped(ati_placement="disabled"))
        digest_before = hashlib.sha256(p_plus.read_bytes()).hexdigest()
        res_plus = hfs.check_ati_extension_status(p_plus)
        self.assertEqual(res_plus.status, "disabled")
        self.assertEqual(res_plus.version, "5.5.8")
        self.assertEqual(res_plus.script_code, 1)
        self.assertIn("機能拡張（使用停止）", res_plus.location)
        self.assertEqual(hashlib.sha256(p_plus.read_bytes()).hexdigest(), digest_before)

        blank = self.root / "blank.dsk"
        blank.write_bytes(bytes(4096))
        self.assertEqual(hfs.check_ati_extension_status(blank).status, "not_system_disk")


if __name__ == "__main__":
    unittest.main()
