"""Offline unit tests for the #194 boot-volume validator (sse2e.bootvol).

WHY THIS EXISTS (the #194 need it serves):
    The #194 disk-load substrate must prove a candidate boot image is a valid, blessed,
    loadable NewWorld 9.x boot volume WITHOUT booting (the live mount is BLOCKED by #201).
    These tests exercise the whole reader path (block-0 signature -> MDB -> catalog B-tree
    -> record decode -> resource-fork 'vers') against a hand-built synthetic HFS image so
    they run offline with NO assets and NO emulator - safe in `make e2e-test` anywhere.

WHY THIS WAY (the design choice):
    The synthetic image is emitted as RAW per-spec bytes by a builder that shares no logic
    with the reader under test, so agreement is a genuine round-trip signal, not a shared
    bug. The measured real-asset audit (a separate, asset-gated test) cross-checks the reader
    against real Apple bytes when the images are present.

ALTERNATIVES CONSIDERED AND REJECTED:
    (a) Only test against the real .dsk assets - rejected: not offline-safe (assets are
        proprietary, absent in CI). (b) Only test individual field extractors on tiny buffers
        - kept as focused cases, but insufficient alone: they miss the B-tree walk + fork
        reconstruction the full reader depends on.

DEPENDENCIES + BLOCKERS: end-to-end "does it boot" is deferred (BLOCKED by #201); this is the
    isolated, unit-testable half. PR #211 (https://github.com/khawkins98/NewSheep/pull/211);
    issue #194.
"""

import os
import struct

import pytest

from sse2e import bootvol


# ---------------------------------------------------------------------------
# Synthetic minimal HFS-standard image builder (raw per-spec bytes).
# One volume, one blessed "System Folder" holding "System" + "Finder", the System file
# carrying a 'vers' id=1 resource. Single-node catalog B-tree, single catalog extent.
# ---------------------------------------------------------------------------
BLK = 512
NODE_SIZE = 4096          # B-tree node size (roomy: all catalog records fit one leaf node)
AL_BLK_SIZ = 4096         # 1 allocation block = 1 B-tree node, keeps the math trivial
AL_BL_ST = 8              # first allocation block starts at physical block 8

# allocation-block layout (relative to AL_BL_ST):
CAT_ABLK = 0              # catalog file: 2 allocation blocks (header node + leaf node)
CAT_ABLK_CNT = 2
SYS_RSRC_ABLK = 2         # System file resource fork: 1 allocation block (after catalog)

ROOT_CNID = 2
SYSFOLDER_CNID = 100
SYSTEM_CNID = 101
FINDER_CNID = 102
MACOSROM_CNID = 103


def _mac_str(s, size):
    b = s.encode("mac-roman")
    return bytes([len(b)]) + b + b"\0" * (size - 1 - len(b))


def _cat_key(parent, name):
    nm = name.encode("mac-roman")
    body = struct.pack(">B I B", 0, parent, len(nm)) + nm  # resrv,parentID,nameLen,name
    key_len = len(body)                                    # excludes the length byte
    return bytes([key_len]) + body


def _pad_even(b):
    return b if len(b) % 2 == 0 else b + b"\0"


def _folder_rec(parent, name, dirid):
    key = _pad_even(_cat_key(parent, name))
    # CdrDirRec: cdrType(1)=1, resrv(1), dirFlags(2), dirVal(2), dirDirID(4)@+6, ...
    data = struct.pack(">B B H H I", 1, 0, 0, 0, dirid) + b"\0" * 60
    return key + data


def _file_rec(parent, name, cnid, ftype, dlen, dext, rlen, rext):
    key = _pad_even(_cat_key(parent, name))
    # CdrFilRec (offsets from cdrType@0): flFlags@2, filTyp@3, filUsrWds@4(16), filFlNum@20,
    # filStBlk@24, filLgLen@26, filPyLen@30, filRStBlk@34, filRLgLen@36, filRPyLen@40,
    # dates@44..56, filFndrInfo@56(16), filClpSize@72, filExtRec@74(12), filRExtRec@86(12).
    data = bytearray(98 + 4)
    data[0] = 2                                   # cdrType = file
    struct.pack_into(">4s", data, 4, ftype)       # first 4 bytes of filUsrWds = fdType
    struct.pack_into(">I", data, 20, cnid)
    struct.pack_into(">I", data, 26, dlen)
    struct.pack_into(">I", data, 36, rlen)
    for j, (st, cnt) in enumerate(dext):
        struct.pack_into(">HH", data, 74 + j * 4, st, cnt)
    for j, (st, cnt) in enumerate(rext):
        struct.pack_into(">HH", data, 86 + j * 4, st, cnt)
    return key + bytes(data)


def _btree_node(records):
    """One leaf B-tree node (also serving as a single-node tree)."""
    nd = bytearray(NODE_SIZE)
    # NodeDescriptor: fLink@0=0, bLink@4=0, kind@8=-1 (leaf), height@9=1, numRecs@10
    struct.pack_into(">b", nd, 8, -1)
    nd[9] = 1
    struct.pack_into(">H", nd, 10, len(records))
    off = 14
    offsets = [off]
    for rec in records:
        nd[off:off + len(rec)] = rec
        off += len(rec)
        offsets.append(off)
    # record-offset array grows down from the end: offsets[0..n]
    for i, o in enumerate(offsets):
        struct.pack_into(">H", nd, NODE_SIZE - 2 * (i + 1), o)
    return bytes(nd)


def _btree_header_node(first_leaf, node_size=NODE_SIZE):
    nd = bytearray(NODE_SIZE)
    struct.pack_into(">b", nd, 8, 1)              # kind = header
    struct.pack_into(">H", nd, 10, 3)             # numRecords (header/map/... - we only read hdr)
    # BTHeaderRec @14: depth@0, root@2, leafRecords@6, firstLeaf@10, lastLeaf@14, nodeSize@18
    struct.pack_into(">H", nd, 14 + 0, 1)
    struct.pack_into(">I", nd, 14 + 2, first_leaf)
    struct.pack_into(">I", nd, 14 + 10, first_leaf)
    struct.pack_into(">I", nd, 14 + 14, first_leaf)
    struct.pack_into(">H", nd, 14 + 18, node_size)
    return bytes(nd)


def _vers_body(short, long):
    # version body: majorBCD, minorBCD, stage, prerel, region(2), Pascal short, Pascal long
    body = bytes([0x09, 0x21, 0x80, 0x00, 0x00, 0x00])
    body += bytes([len(short)]) + short.encode("mac-roman")
    body += bytes([len(long)]) + long.encode("mac-roman")
    return body


def _build_resource_fork(entries):
    """Emit a raw Mac resource fork from entries [(type4bytes, id, body_bytes), ...].

    General enough to carry BOTH the 'vers' (OS version) and a 'boot' (loadability) resource
    the mount-readiness checks read. Shares NO logic with sse2e.bootvol.iter_resources, so a
    round-trip through it is a genuine reader signal, not a shared bug. Layout per Inside
    Macintosh: More Macintosh Toolbox 1-121.
    """
    # Data area: each resource is a 4-byte length prefix + body. Record each resource's offset
    # (relative to the data area start) so the ref-list dataOffset can point at it.
    data = bytearray()
    doff = {}
    for typ, rid, body in entries:
        doff[(typ, rid)] = len(data)
        data += struct.pack(">I", len(body)) + body

    # Group ids by type, preserving first-seen type order.
    bytype = {}
    for typ, rid, _b in entries:
        bytype.setdefault(typ, []).append(rid)

    num_types = len(bytype)
    # ref lists start after the 2-byte typeCount + one 8-byte entry per type.
    ref_base = 2 + num_types * 8
    type_entries = bytearray()
    ref_area = bytearray()
    for typ, ids in bytype.items():
        type_entries += typ + struct.pack(">h", len(ids) - 1) + struct.pack(">H", ref_base + len(ref_area))
        for rid in ids:
            # ref: id(2), nameOff(2)=-1, attrs+dataOff(4), handle(4)
            ref_area += struct.pack(">h", rid) + struct.pack(">h", -1) + \
                struct.pack(">I", doff[(typ, rid)]) + struct.pack(">I", 0)
    type_list = struct.pack(">h", num_types - 1) + bytes(type_entries) + bytes(ref_area)

    # Map header: 16 reserved + nextHandle(4) + fileRef(2) + attrs(2) + typeListOff(2) + nameListOff(2)
    m = bytearray(28)
    struct.pack_into(">H", m, 24, 28)                 # typeListOff (right after this 28-byte header)
    struct.pack_into(">H", m, 26, 0)                  # nameListOff (unused)
    map_body = bytes(m) + type_list

    data_off = 256
    map_off = data_off + len(data)
    header = struct.pack(">IIII", data_off, map_off, len(data), len(map_body))
    fork = bytearray(header)
    fork += b"\0" * (data_off - 16)                   # pad header -> data area
    fork += bytes(data)
    fork += map_body
    return bytes(fork)


def _system_resource_fork(short, long, with_boot=True):
    """The synthetic System file's rsrc fork: a 'vers' id=1 and (optionally) a 'boot' id=1."""
    entries = [(b"vers", 1, _vers_body(short, long))]
    if with_boot:
        entries.append((b"boot", 1, b"\x00" * 8))     # boot-code blob; presence is what matters
    return _build_resource_fork(entries)


def build_synthetic_hfs(volname="Synth 9x", system_short="9.2.1", finder_short="9.2",
                        blessed=True, with_macos_rom=True,
                        with_boot_block=True, with_boot_resource=True):
    """Emit a raw bare-HFS image with a blessed System Folder + System/Finder/(Mac OS ROM).

    with_boot_block / with_boot_resource toggle the two mount-readiness structures so tests can
    build negatives (a volume that has a 9.x System but is NOT ROM-mount-ready).
    """
    rsrc = _system_resource_fork(system_short, system_short + ", synthetic",
                                 with_boot=with_boot_resource)
    finder_rsrc_short = finder_short

    # Catalog leaf records must be in key order (parentID, then name) for a real B-tree,
    # but our single-node reader walks them linearly, so order only needs to be self-consistent.
    recs = [
        _folder_rec(1, volname, ROOT_CNID),
        _folder_rec(ROOT_CNID, "System Folder", SYSFOLDER_CNID),
        _file_rec(SYSFOLDER_CNID, "System", SYSTEM_CNID, b"zsys",
                  0, [(0, 0)] * 3, len(rsrc), [(SYS_RSRC_ABLK, 1), (0, 0), (0, 0)]),
        _file_rec(SYSFOLDER_CNID, "Finder", FINDER_CNID, b"FNDR",
                  0, [(0, 0)] * 3, 0, [(0, 0)] * 3),
    ]
    if with_macos_rom:
        recs.append(_file_rec(SYSFOLDER_CNID, "Mac OS ROM", MACOSROM_CNID, b"tbxi",
                              0, [(0, 0)] * 3, 0, [(0, 0)] * 3))

    catalog = _btree_header_node(first_leaf=1) + _btree_node(recs)

    # image must cover through the resource-fork allocation block
    img = bytearray(AL_BL_ST * BLK + (SYS_RSRC_ABLK + 2) * AL_BLK_SIZ)
    if with_boot_block:
        # block 0: a real BootBlkHdr (Inside Macintosh: Files 2-59). bbID 'LK', bbEntry a 68k
        # BRA.W (0x6000xxxx) so has_boot_code is true, bbVersion, then the Str15 file names.
        struct.pack_into(">H", img, 0, bootvol.HFS_BOOTBLK_SIG)  # bbID @0
        struct.pack_into(">I", img, 2, 0x60000086)              # bbEntry @2 (BRA.W into boot code)
        struct.pack_into(">H", img, 6, 0x4418)                  # bbVersion @6
        img[10:10 + 16] = _mac_str("System", 16)               # bbSysName @10 (Str15)
        img[26:26 + 16] = _mac_str("Finder", 16)               # bbShellName @26 (Str15)
    else:
        # No boot block: leave blocks 0-1 zeroed. The MDB still sits at block 2, so the volume
        # parses as HFS but is NOT bootable by the ROM (block0 sig != 'LK').
        pass

    # MDB @ block 2 (byte 1024)
    mdb = bytearray(BLK)
    struct.pack_into(">H", mdb, 0, bootvol.MDB_SIG)     # drSigWord 'BD'
    struct.pack_into(">I", mdb, 20, AL_BLK_SIZ)         # drAlBlkSiz
    struct.pack_into(">H", mdb, 28, AL_BL_ST)           # drAlBlSt
    struct.pack_into(">I", mdb, 30, 200)                # drNxtCNID
    mdb[36:36 + 28] = _mac_str(volname, 28)             # drVN (Str27)
    struct.pack_into(">I", mdb, 84, 4)                  # drFilCnt
    struct.pack_into(">I", mdb, 88, 2)                  # drDirCnt
    struct.pack_into(">I", mdb, 92, SYSFOLDER_CNID if blessed else 0)  # drFndrInfo[0]
    struct.pack_into(">I", mdb, 146, len(catalog))      # drCTFlSize
    struct.pack_into(">HH", mdb, 150, CAT_ABLK, CAT_ABLK_CNT)  # drCTExtRec[0]
    img[1024:1024 + BLK] = mdb

    # catalog file @ allocation block CAT_ABLK
    cat_off = AL_BL_ST * BLK + CAT_ABLK * AL_BLK_SIZ
    img[cat_off:cat_off + len(catalog)] = catalog
    # System resource fork @ allocation block SYS_RSRC_ABLK
    rf_off = AL_BL_ST * BLK + SYS_RSRC_ABLK * AL_BLK_SIZ
    img[rf_off:rf_off + len(rsrc)] = rsrc
    return bytes(img)


# ---------------------------------------------------------------------------
# Focused unit cases (no image)
# ---------------------------------------------------------------------------
def test_identify_block0_signatures():
    assert bootvol.identify_block0(struct.pack(">H", 0x4C4B) + b"\0" * 510) == "bare-hfs"
    assert bootvol.identify_block0(struct.pack(">H", 0x4552) + b"\0" * 510) == "apm"
    assert bootvol.identify_block0(struct.pack(">H", 0x4244) + b"\0" * 510) == "bare-hfs"
    assert bootvol.identify_block0(b"\0" * 512) == "unknown"


def test_decode_folder_record():
    rec = _folder_rec(2, "System Folder", 100)
    fr = bootvol.decode_catalog_record(rec)
    assert isinstance(fr, bootvol.FolderRec)
    assert fr.parent == 2 and fr.name == "System Folder" and fr.dirid == 100


def test_decode_file_record():
    rec = _file_rec(100, "System", 101, b"zsys", 0, [(0, 0)] * 3, 1234, [(1, 1), (0, 0), (0, 0)])
    fr = bootvol.decode_catalog_record(rec)
    assert isinstance(fr, bootvol.FileRec)
    assert fr.parent == 100 and fr.name == "System" and fr.cnid == 101
    assert fr.rlen == 1234 and fr.rext[0] == (1, 1) and fr.ftype == b"zsys"


def test_parse_vers_resource():
    rf = _system_resource_fork("9.2.1", "9.2.1, synthetic", with_boot=False)
    v = bootvol.parse_vers_resource(rf)
    assert v == (1, "9.2.1", "9.2.1, synthetic")


def test_iter_resources_finds_both_types():
    # The generic resource walker must see 'vers' and 'boot' in a multi-type fork.
    rf = _system_resource_fork("9.2.1", "9.2.1, synthetic", with_boot=True)
    types = {typ for typ, _rid, _body in bootvol.iter_resources(rf)}
    assert b"vers" in types and b"boot" in types
    ids = sorted(rid for typ, rid, _b in bootvol.iter_resources(rf) if typ == b"boot")
    assert ids == [1]


def test_parse_boot_block_valid():
    # A 'LK' boot block with a BRA.W entry and named System/Finder files.
    blk = bytearray(512)
    struct.pack_into(">H", blk, 0, bootvol.HFS_BOOTBLK_SIG)
    struct.pack_into(">I", blk, 2, 0x60000086)
    struct.pack_into(">H", blk, 6, 0x4418)
    blk[10:26] = _mac_str("System", 16)
    blk[26:42] = _mac_str("Finder", 16)
    bb = bootvol.parse_boot_block(bytes(blk))
    assert bb.valid and bb.has_boot_code
    assert bb.entry == 0x60000086 and bb.version == 0x4418
    assert bb.system_name == "System" and bb.finder_name == "Finder"


def test_parse_boot_block_not_lk():
    bb = bootvol.parse_boot_block(b"\0" * 512)
    assert not bb.valid and not bb.has_boot_code


def test_parse_boot_block_lk_but_no_boot_code():
    # 'LK' signature present but bbEntry == 0 => no runnable boot code (not bootable).
    blk = bytearray(512)
    struct.pack_into(">H", blk, 0, bootvol.HFS_BOOTBLK_SIG)
    bb = bootvol.parse_boot_block(bytes(blk))
    assert bb.valid and not bb.has_boot_code


# ---------------------------------------------------------------------------
# Full-reader round-trip on the synthetic image (offline, no assets)
# ---------------------------------------------------------------------------
def _write(tmp_path, name, data):
    p = tmp_path / name
    p.write_bytes(data)
    return str(p)


def test_synthetic_newworld_9x_boot_volume(tmp_path):
    img = _write(tmp_path, "synth9.dsk",
                 build_synthetic_hfs("Synth 9x", "9.2.1", "9.2", blessed=True, with_macos_rom=True))
    v = bootvol.classify_boot_volume(img)
    assert v.is_hfs and v.image_type == "bare-hfs"
    assert v.volume_name == "Synth 9x"
    assert v.blessed_cnid == SYSFOLDER_CNID
    assert v.system_folder_name == "System Folder"
    assert v.has_system_file and v.has_finder_file and v.has_macos_rom
    assert v.system_version == "9.2.1"
    assert v.is_bootable_hfs
    assert v.is_newworld_9x            # the #194 prerequisite verdict
    # Fuller ROM-mount-readiness (the three StartBoot structures):
    assert v.boot_block.valid and v.boot_block.system_name == "System"
    assert v.has_valid_boot_block                       # step 1: boot blocks
    assert v.blessed_folder_resolves                    # step 2: blessed folder -> System
    assert v.boot_resource_ids == (1,) and v.has_boot_resource   # step 3: loadable 'boot'
    assert v.is_rom_mount_ready


def test_synthetic_unblessed_is_not_bootable(tmp_path):
    img = _write(tmp_path, "unblessed.dsk",
                 build_synthetic_hfs(blessed=False))
    v = bootvol.classify_boot_volume(img)
    assert v.blessed_cnid == 0
    assert not v.is_bootable_hfs and not v.is_newworld_9x


def test_synthetic_no_boot_block_is_not_mount_ready(tmp_path):
    # A blessed 9.x NewWorld System but blocks 0-1 carry no 'LK' boot block: is_newworld_9x
    # still holds (catalog is fine) yet the ROM can't boot it -> NOT rom-mount-ready (step 1).
    img = _write(tmp_path, "noboot.dsk",
                 build_synthetic_hfs(with_boot_block=False))
    v = bootvol.classify_boot_volume(img)
    assert v.is_hfs and v.is_newworld_9x
    assert not v.has_valid_boot_block
    assert not v.is_rom_mount_ready


def test_synthetic_no_boot_resource_is_not_mount_ready(tmp_path):
    # Valid boot block + blessed 9.x System, but the System file has no 'boot' resource:
    # is_newworld_9x holds yet StartBoot's next read (the 'boot' resource) is absent (step 3).
    img = _write(tmp_path, "norsrc.dsk",
                 build_synthetic_hfs(with_boot_resource=False))
    v = bootvol.classify_boot_volume(img)
    assert v.is_newworld_9x and v.has_valid_boot_block and v.blessed_folder_resolves
    assert v.boot_resource_ids == () and not v.has_boot_resource
    assert not v.is_rom_mount_ready


def test_synthetic_unblessed_folder_does_not_resolve(tmp_path):
    # No blessed CNID => the blessed folder can't resolve (step 2), so not mount-ready.
    img = _write(tmp_path, "unbl2.dsk", build_synthetic_hfs(blessed=False))
    v = bootvol.classify_boot_volume(img)
    assert not v.blessed_folder_resolves
    assert not v.is_rom_mount_ready


def test_synthetic_oldworld_9x_without_macos_rom(tmp_path):
    # 9.x System but no NewWorld "Mac OS ROM" file => bootable HFS but NOT a NewWorld boot.
    img = _write(tmp_path, "ow9.dsk",
                 build_synthetic_hfs("OW 9", "9.0", "9.0", blessed=True, with_macos_rom=False))
    v = bootvol.classify_boot_volume(img)
    assert v.is_bootable_hfs
    assert not v.has_macos_rom
    assert not v.is_newworld_9x


# ---------------------------------------------------------------------------
# Asset-gated cross-check against real Apple bytes (skipped when absent)
# ---------------------------------------------------------------------------
_REAL = "/Users/Shared/macemu/macos922.dsk"


@pytest.mark.skipif(not os.path.exists(_REAL), reason="real 9.2.2 asset not present")
def test_real_macos922_is_newworld_9x():
    v = bootvol.classify_boot_volume(_REAL)
    assert v.is_hfs and v.has_system_file and v.has_macos_rom
    assert (v.system_version or "").startswith("9.2")
    assert v.is_newworld_9x


@pytest.mark.skipif(not os.path.exists(_REAL), reason="real 9.2.2 asset not present")
def test_real_macos922_is_rom_mount_ready():
    # Cross-check the fuller mount-readiness model against real Apple bytes: macos922.dsk has
    # a valid 'LK' boot block (bbEntry 0x60000086), its blessed folder resolves to the System,
    # and the System file carries 'boot' resources (measured IDs 1,2,3,+).
    v = bootvol.classify_boot_volume(_REAL)
    assert v.has_valid_boot_block
    assert v.boot_block.system_name == "System" and v.boot_block.finder_name == "Finder"
    assert v.blessed_folder_resolves
    assert set([1, 2, 3]).issubset(set(v.boot_resource_ids))
    assert v.is_rom_mount_ready
