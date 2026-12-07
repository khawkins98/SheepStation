#!/usr/bin/env python3
"""Standalone HFS Standard (not HFS+) structural consistency checker.

Parses the raw bytes of a bare HFS volume image (or a partition inside one via
--offset) and reports structural violations that a directory listing would not
reveal: cross-linked allocation blocks, bitmap desynchronisation, B-tree
damage, catalog ordering breaks, orphaned threads, valence drift, and so on.

No privileges, no loopback mount, no fsck_hfs, no machfs.

Usage:
    python hfs_verify.py IMAGE [--offset N] [--json] [--baseline-quirks]

Exit codes:
    0  clean
    1  violations found
    2  could not parse the image at all ("cannot measure", not "clean")
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from dataclasses import dataclass, field

# ---------------------------------------------------------------------------
# constants
# ---------------------------------------------------------------------------

MDB_SIG = 0x4244            # 'BD'
HFSP_EMBED_SIG = 0x482B     # 'H+'  (embedded HFS+ wrapper)
HFSP_SIG = 0x482B

ND_INDEX = 0x00
ND_HEADER = 0x01
ND_MAP = 0x02
ND_LEAF = 0xFF

CDR_DIR = 1
CDR_FIL = 2
CDR_THD = 3
CDR_FTH = 4

ROOT_PAR_ID = 1             # kHFSRootParentID
ROOT_DIR_ID = 2             # kHFSRootFolderID
EXTENTS_CNID = 3
CATALOG_CNID = 4
BADBLOCK_CNID = 5
FIRST_USER_CNID = 16

FORK_DATA = 0x00
FORK_RSRC = 0xFF

# fixed on-disk record sizes for HFS Standard
LEN_DIR_REC = 70
LEN_FIL_REC = 102
LEN_THD_REC = 46

FILE_THREAD_MASK = 0x02     # filFlags bit 1: a file thread record exists

MAX_DETAIL = 40             # cap per-code detail lines


# ---------------------------------------------------------------------------
# report
# ---------------------------------------------------------------------------

@dataclass
class Report:
    ok: bool = False
    violations: list = field(default_factory=list)
    warnings: list = field(default_factory=list)
    unreadable: bool = False
    stats: dict = field(default_factory=dict)

    def to_json(self):
        return {
            "ok": self.ok,
            "unreadable": self.unreadable,
            "violations": self.violations,
            "warnings": self.warnings,
            "stats": self.stats,
        }


class Unreadable(Exception):
    """The image cannot be parsed far enough to check anything."""


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def _pstr(buf, off, cap):
    """Read a Pascal string of at most `cap` payload bytes."""
    if off >= len(buf):
        return b""
    n = buf[off]
    n = min(n, cap, max(0, len(buf) - off - 1))
    return buf[off + 1:off + 1 + n]


# HFS RelString collation.  Case-insensitive over Mac Roman.  We implement the
# ASCII half exactly (that is unambiguous); names containing any byte >= 0x80
# are excluded from strict ordering and counted, rather than risking a false
# CAT_ORDER violation from a guessed high-byte collation table.
def _ascii_fold(name: bytes):
    out = bytearray(name)
    for i, c in enumerate(out):
        if 0x61 <= c <= 0x7A:
            out[i] = c - 0x20
    return bytes(out)


def _is_ascii(name: bytes):
    return all(c < 0x80 for c in name)


def _cat_key_cmp(a, b):
    """Compare (parentID, name) catalog keys.  Returns -1/0/1, or None if the
    comparison would require high-byte Mac Roman collation."""
    if a[0] != b[0]:
        return -1 if a[0] < b[0] else 1
    na, nb = a[1], b[1]
    if not (_is_ascii(na) and _is_ascii(nb)):
        return None
    fa, fb = _ascii_fold(na), _ascii_fold(nb)
    if fa == fb:
        return 0
    return -1 if fa < fb else 1


# ---------------------------------------------------------------------------
# volume
# ---------------------------------------------------------------------------

class Volume:
    def __init__(self, path, offset=0):
        self.path = path
        self.offset = offset
        self.fh = open(path, "rb")
        self.fh.seek(0, 2)
        self.filesize = self.fh.tell()
        if offset >= self.filesize:
            raise Unreadable("--offset %d is beyond end of file (%d bytes)"
                             % (offset, self.filesize))
        self.vol_len = self.filesize - offset

    def read(self, abs_off, length):
        if abs_off < 0 or length < 0:
            return b""
        self.fh.seek(abs_off)
        return self.fh.read(length)

    def vread(self, vol_off, length):
        """Read `length` bytes at a volume-relative offset."""
        return self.read(self.offset + vol_off, length)

    # -- MDB -------------------------------------------------------------
    def parse_mdb(self, vol_off):
        raw = self.vread(vol_off, 162)
        if len(raw) < 162:
            return None, raw
        u16 = lambda o: struct.unpack_from(">H", raw, o)[0]
        u32 = lambda o: struct.unpack_from(">I", raw, o)[0]
        m = {
            "drSigWord": u16(0),
            "drCrDate": u32(2),
            "drLsMod": u32(6),
            "drAtrb": u16(10),
            "drNmFls": u16(12),
            "drVBMSt": u16(14),
            "drAllocPtr": u16(16),
            "drNmAlBlks": u16(18),
            "drAlBlkSiz": u32(20),
            "drClpSiz": u32(24),
            "drAlBlSt": u16(28),
            "drNxtCNID": u32(30),
            "drFreeBks": u16(34),
            "drVN": _pstr(raw, 36, 27).decode("mac-roman", "replace"),
            "drVolBkUp": u32(64),
            "drVSeqNum": u16(68),
            "drWrCnt": u32(70),
            "drXTClpSiz": u32(74),
            "drCTClpSiz": u32(78),
            "drNmRtDirs": u16(82),
            "drFilCnt": u32(84),
            "drDirCnt": u32(88),
            "drEmbedSigWord": u16(124),
            "drXTFlSize": u32(130),
            "drXTExtRec": struct.unpack_from(">6H", raw, 134),
            "drCTFlSize": u32(146),
            "drCTExtRec": struct.unpack_from(">6H", raw, 150),
        }
        return m, raw


# ---------------------------------------------------------------------------
# fork abstraction: a list of (startBlock, blockCount) extents
# ---------------------------------------------------------------------------

class Fork:
    def __init__(self, vol, mdb, extents, phys_size):
        self.vol = vol
        self.al_st = mdb["drAlBlSt"]
        self.al_sz = mdb["drAlBlkSiz"]
        self.extents = [(s, c) for (s, c) in extents if c]
        self.phys_size = phys_size

    def total_blocks(self):
        return sum(c for _, c in self.extents)

    def blk_vol_off(self, ablk):
        return self.al_st * 512 + ablk * self.al_sz

    def read(self, pos, length):
        """Read from the fork's logical byte space."""
        out = bytearray()
        remaining = length
        cursor = 0
        for start, count in self.extents:
            ext_len = count * self.al_sz
            if remaining <= 0:
                break
            if pos < cursor + ext_len:
                skip = max(0, pos - cursor)
                take = min(ext_len - skip, remaining)
                out += self.vol.vread(self.blk_vol_off(start) + skip, take)
                remaining -= take
                pos += take
            cursor += ext_len
        return bytes(out)


# ---------------------------------------------------------------------------
# B-tree
# ---------------------------------------------------------------------------

class BTreeError(Exception):
    pass


class BTree:
    """Minimal HFS B*-tree reader.  Walks the leaf chain only (that is what a
    structural check needs) plus the header node."""

    def __init__(self, name, fork, viol):
        self.name = name
        self.fork = fork
        self.viol = viol
        self.node_size = 512
        self.header = None
        self.leaf_nodes = []
        self.records = []          # list of (key_bytes, data_bytes, node_idx)
        self.node_count_avail = fork.total_blocks() * fork.al_sz // 512

    def _v(self, code, msg):
        self.viol(code, "%s B-tree: %s" % (self.name, msg))

    def read_node(self, idx, size=None):
        size = size or self.node_size
        return self.fork.read(idx * size, size)

    def parse_header(self):
        first = self.read_node(0, 512)
        if len(first) < 512:
            raise BTreeError("cannot read node 0 (%d bytes)" % len(first))
        kind = first[8]
        if kind != ND_HEADER:
            self._v("BTREE_NODE",
                    "node 0 kind=0x%02x, expected 0x01 (header node)" % kind)
            raise BTreeError("node 0 is not a header node")
        nrec = struct.unpack_from(">H", first, 10)[0]
        if nrec < 1:
            raise BTreeError("header node has %d records" % nrec)
        off0 = struct.unpack_from(">H", first, 512 - 2)[0]
        if off0 + 30 > 512:
            raise BTreeError("header record offset %d out of bounds" % off0)
        (depth, root, leafrecs, firstleaf, lastleaf, nodesize,
         maxkeylen, totalnodes, freenodes) = struct.unpack_from(
            ">HIIIIHHII", first, off0)
        if nodesize == 0 or nodesize % 512 or nodesize > 32768:
            self._v("BTREE_NODE", "implausible nodeSize %d" % nodesize)
            raise BTreeError("bad nodeSize %d" % nodesize)
        self.node_size = nodesize
        self.header = {
            "treeDepth": depth, "rootNode": root, "leafRecords": leafrecs,
            "firstLeafNode": firstleaf, "lastLeafNode": lastleaf,
            "nodeSize": nodesize, "maxKeyLength": maxkeylen,
            "totalNodes": totalnodes, "freeNodes": freenodes,
        }
        self.node_count_avail = (self.fork.total_blocks() * self.fork.al_sz) // nodesize
        if totalnodes > self.node_count_avail:
            self._v("BTREE_NODE",
                    "header totalNodes=%d exceeds nodes available in fork (%d)"
                    % (totalnodes, self.node_count_avail))
        return self.header

    def parse_node_records(self, idx, key_is_extent=False):
        """Return (kind, fLink, [(key,data)]) for a node, validating offsets."""
        ns = self.node_size
        node = self.read_node(idx)
        if len(node) < ns:
            self._v("BTREE_NODE", "node %d truncated (%d of %d bytes)"
                    % (idx, len(node), ns))
            raise BTreeError("truncated node %d" % idx)
        flink, blink = struct.unpack_from(">II", node, 0)
        kind = node[8]
        height = node[9]
        nrec = struct.unpack_from(">H", node, 10)[0]

        max_recs = (ns - 14) // 2
        if nrec > max_recs:
            self._v("BTREE_NODE", "node %d numRecords=%d exceeds capacity %d"
                    % (idx, nrec, max_recs))
            raise BTreeError("bad numRecords in node %d" % idx)

        offs = []
        for i in range(nrec + 1):
            o = struct.unpack_from(">H", node, ns - 2 * (i + 1))[0]
            offs.append(o)

        # offsets are stored back-to-front, so the list we built must be
        # monotonically INCREASING; equivalently the raw array read
        # front-to-back is monotonically decreasing.
        bad = False
        for i in range(len(offs)):
            if offs[i] < 14 or offs[i] > ns - 2 * (nrec + 1):
                self._v("BTREE_NODE",
                        "node %d record offset[%d]=%d out of bounds (14..%d)"
                        % (idx, i, offs[i], ns - 2 * (nrec + 1)))
                bad = True
                break
            if i and offs[i] < offs[i - 1]:
                self._v("BTREE_NODE",
                        "node %d record offsets not monotonic: [%d]=%d < [%d]=%d"
                        % (idx, i, offs[i], i - 1, offs[i - 1]))
                bad = True
                break
        if bad:
            raise BTreeError("bad record offsets in node %d" % idx)

        recs = []
        for i in range(nrec):
            rec = node[offs[i]:offs[i + 1]]
            if not rec:
                self._v("BTREE_NODE", "node %d record %d is empty" % (idx, i))
                continue
            klen = rec[0]
            if key_is_extent:
                # extents keys are fixed length 7
                if klen != 7:
                    self._v("BTREE_NODE",
                            "node %d record %d extents keyLength=%d, expected 7"
                            % (idx, i, klen))
                    continue
            else:
                # catalog key: keyLength covers reserved+parentID+pascal name
                if klen < 6 or klen > 37 or 1 + klen > len(rec):
                    self._v("BTREE_NODE",
                            "node %d record %d catalog keyLength=%d insane "
                            "(rec len %d)" % (idx, i, klen, len(rec)))
                    continue
                namelen = rec[6] if len(rec) > 6 else 0
                if 6 + namelen > 1 + klen:
                    self._v("BTREE_NODE",
                            "node %d record %d name length %d overruns key "
                            "(keyLength=%d)" % (idx, i, namelen, klen))
                    continue
            doff = (1 + klen + 1) & ~1
            recs.append((rec[:1 + klen], rec[doff:], doff))
        return kind, flink, height, recs

    def walk_leaves(self, key_is_extent=False):
        hdr = self.header
        start = hdr["firstLeafNode"]
        if hdr["leafRecords"] == 0 and start == 0:
            self.leaf_nodes = []
            self.records = []
            return
        seen = set()
        idx = start
        total_nodes_cap = max(hdr["totalNodes"], self.node_count_avail) + 2
        while idx != 0:
            if idx in seen:
                self._v("BTREE_NODE", "leaf chain loops back to node %d" % idx)
                break
            if idx >= self.node_count_avail:
                self._v("BTREE_NODE",
                        "leaf chain reaches node %d, beyond the %d nodes in the fork"
                        % (idx, self.node_count_avail))
                break
            seen.add(idx)
            if len(seen) > total_nodes_cap:
                self._v("BTREE_NODE", "leaf chain longer than the whole tree")
                break
            try:
                kind, flink, height, recs = self.parse_node_records(
                    idx, key_is_extent)
            except BTreeError as e:
                self._v("BTREE_NODE", "leaf walk aborted: %s" % e)
                break
            if kind != ND_LEAF:
                self._v("BTREE_NODE",
                        "node %d in the leaf chain has kind=0x%02x, expected 0xFF"
                        % (idx, kind))
                break
            self.leaf_nodes.append(idx)
            for key, data, doff in recs:
                self.records.append((key, data, idx))
            idx = flink
        if self.leaf_nodes and self.leaf_nodes[-1] != hdr["lastLeafNode"]:
            self._v("BTREE_NODE",
                    "leaf chain ends at node %d but header lastLeafNode=%d"
                    % (self.leaf_nodes[-1], hdr["lastLeafNode"]))


# ---------------------------------------------------------------------------
# the checker
# ---------------------------------------------------------------------------

class Checker:
    def __init__(self, path, offset=0, baseline_quirks=False,
                 altmdb_geometry_only=False):
        self.path = path
        self.offset = offset
        self.baseline_quirks = baseline_quirks
        self.altmdb_geometry_only = altmdb_geometry_only
        self.report = Report()
        self._counts = {}

    # violation plumbing --------------------------------------------------
    def v(self, code, detail):
        n = self._counts.get(code, 0)
        self._counts[code] = n + 1
        if n < MAX_DETAIL:
            self.report.violations.append("%s: %s" % (code, detail))
        elif n == MAX_DETAIL:
            self.report.violations.append(
                "%s: ... further occurrences suppressed" % code)

    def w(self, code, detail):
        self.report.warnings.append("%s: %s" % (code, detail))

    # ---------------------------------------------------------------------
    def run(self):
        r = self.report
        try:
            self._run()
        except Unreadable as e:
            r.unreadable = True
            r.ok = False
            r.violations.insert(0, "UNREADABLE: %s" % e)
            return r
        except Exception as e:                      # parser blew up
            r.unreadable = True
            r.ok = False
            r.violations.insert(
                0, "UNREADABLE: parser exception: %s: %s"
                   % (type(e).__name__, e))
            return r
        r.stats["violation_counts"] = dict(sorted(self._counts.items()))
        r.ok = (not r.violations) and not r.unreadable
        return r

    # ---------------------------------------------------------------------
    def _run(self):
        st = self.report.stats
        vol = Volume(self.path, self.offset)
        self.vol = vol
        st["image_size"] = vol.filesize
        st["offset"] = self.offset
        st["volume_length"] = vol.vol_len

        # --- check 1: MDB_SIG -------------------------------------------
        mdb, raw = vol.parse_mdb(1024)
        if mdb is None:
            raise Unreadable("image too small to contain an MDB at offset+1024")
        if mdb["drSigWord"] != MDB_SIG:
            raise Unreadable(
                "MDB_SIG: signature at offset+1024 is 0x%04X, expected 0x4244 "
                "('BD').  Not a bare HFS volume at this offset."
                % mdb["drSigWord"])
        if mdb["drEmbedSigWord"] == HFSP_EMBED_SIG:
            raise Unreadable(
                "MDB_SIG: this is an HFS wrapper around an embedded HFS+ "
                "volume (drEmbedSigWord=0x482B); this tool checks HFS Standard "
                "only")
        self.mdb = mdb
        st["volume_name"] = mdb["drVN"]
        st["alloc_block_size"] = mdb["drAlBlkSiz"]
        st["total_alloc_blocks"] = mdb["drNmAlBlks"]
        st["drFreeBks"] = mdb["drFreeBks"]
        st["drNxtCNID"] = mdb["drNxtCNID"]
        st["drFilCnt"] = mdb["drFilCnt"]
        st["drDirCnt"] = mdb["drDirCnt"]

        # --- check 2: MDB_GEOM ------------------------------------------
        self.check_geom()

        nblk = mdb["drNmAlBlks"]
        absz = mdb["drAlBlkSiz"]

        # --- check 3: ALTMDB --------------------------------------------
        self.check_altmdb()

        # --- ownership map ----------------------------------------------
        # owner[b] = list of owner descriptions
        self.owner = [None] * nblk
        self.owner_extra = {}

        # extents overflow file
        xt_fork = Fork(vol, mdb, list(zip(mdb["drXTExtRec"][0::2],
                                          mdb["drXTExtRec"][1::2])),
                       mdb["drXTFlSize"])
        self.claim_fork(xt_fork, "extents-overflow B-tree file", None)
        self.check_forksize("extents-overflow file", mdb["drXTFlSize"],
                            mdb["drXTFlSize"], xt_fork)

        # parse extents overflow tree
        self.xt_overflow = {}    # (cnid, forkType) -> list of (fabn, extents)
        self.xt = None
        try:
            self.xt = BTree("extents", xt_fork, self.v)
            self.xt.parse_header()
            self.xt.walk_leaves(key_is_extent=True)
            self.parse_extents_records()
            st["extents_leaf_records"] = len(self.xt.records)
            st["extents_header_leafRecords"] = self.xt.header["leafRecords"]
            if len(self.xt.records) != self.xt.header["leafRecords"]:
                self.v("BTREE_COUNT",
                       "extents B-tree: walked %d leaf records, header says %d"
                       % (len(self.xt.records), self.xt.header["leafRecords"]))
            if len(self.xt.leaf_nodes) and self.xt.header["totalNodes"]:
                pass
        except BTreeError as e:
            self.v("BTREE_NODE", "extents B-tree unusable: %s" % e)

        # catalog file (may itself have overflow extents)
        cat_ext = list(zip(mdb["drCTExtRec"][0::2], mdb["drCTExtRec"][1::2]))
        cat_ext += self.overflow_extents(CATALOG_CNID, FORK_DATA, cat_ext)
        cat_fork = Fork(vol, mdb, cat_ext, mdb["drCTFlSize"])
        self.claim_fork(cat_fork, "catalog B-tree file", None)
        self.check_forksize("catalog file", mdb["drCTFlSize"],
                            mdb["drCTFlSize"], cat_fork)

        # also claim the extents file's own overflow (rare but legal)
        xt_more = self.overflow_extents(EXTENTS_CNID, FORK_DATA,
                                        list(zip(mdb["drXTExtRec"][0::2],
                                                 mdb["drXTExtRec"][1::2])))
        if xt_more:
            self.claim_extents(xt_more, "extents-overflow B-tree file (overflow)")

        # --- catalog walk ------------------------------------------------
        self.cat = BTree("catalog", cat_fork, self.v)
        try:
            self.cat.parse_header()
            self.cat.walk_leaves(key_is_extent=False)
        except BTreeError as e:
            raise Unreadable("catalog B-tree unusable: %s" % e)

        st["catalog_nodeSize"] = self.cat.header["nodeSize"]
        st["catalog_leaf_nodes_walked"] = len(self.cat.leaf_nodes)
        st["catalog_leaf_records_walked"] = len(self.cat.records)
        st["catalog_header_leafRecords"] = self.cat.header["leafRecords"]
        if len(self.cat.records) != self.cat.header["leafRecords"]:
            self.v("BTREE_COUNT",
                   "catalog B-tree: walked %d leaf records, header says %d"
                   % (len(self.cat.records), self.cat.header["leafRecords"]))

        self.check_cat_order()
        self.parse_catalog()
        self.check_threads()
        self.check_parents()
        self.check_valence()
        self.check_nextcnid()

        # --- bitmap ------------------------------------------------------
        self.check_bitmap()

        st["files"] = len(self.files)
        st["dirs"] = len(self.dirs)
        used = sum(1 for o in self.owner if o is not None)
        st["alloc_blocks_claimed"] = used
        st["alloc_blocks_unclaimed"] = nblk - used

    # ---------------------------------------------------------------------
    def check_geom(self):
        m = self.mdb
        vol = self.vol
        absz = m["drAlBlkSiz"]
        if absz == 0 or absz % 512:
            raise Unreadable(
                "MDB_GEOM: drAlBlkSiz=%d is not a non-zero multiple of 512"
                % absz)
        if m["drNmAlBlks"] == 0:
            raise Unreadable("MDB_GEOM: drNmAlBlks=0")
        if m["drVBMSt"] < 3:
            self.v("MDB_GEOM", "drVBMSt=%d overlaps the boot blocks/MDB "
                               "(must be >= 3)" % m["drVBMSt"])
        bitmap_bytes = (m["drNmAlBlks"] + 7) // 8
        bitmap_end_512 = m["drVBMSt"] + (bitmap_bytes + 511) // 512
        if m["drAlBlSt"] < bitmap_end_512:
            self.v("MDB_GEOM",
                   "drAlBlSt=%d starts before the volume bitmap ends "
                   "(bitmap occupies 512-blocks %d..%d)"
                   % (m["drAlBlSt"], m["drVBMSt"], bitmap_end_512 - 1))
        last_byte = m["drAlBlSt"] * 512 + m["drNmAlBlks"] * absz
        self.report.stats["alloc_area_end"] = last_byte
        if last_byte > vol.vol_len:
            self.v("MDB_GEOM",
                   "last allocation block ends at volume byte %d but the "
                   "volume is only %d bytes (image %d, offset %d) -- %d bytes "
                   "short"
                   % (last_byte, vol.vol_len, vol.filesize, self.offset,
                      last_byte - vol.vol_len))
        if m["drFreeBks"] > m["drNmAlBlks"]:
            self.v("MDB_GEOM", "drFreeBks=%d exceeds drNmAlBlks=%d"
                   % (m["drFreeBks"], m["drNmAlBlks"]))

    # ---------------------------------------------------------------------
    def check_altmdb(self):
        vol = self.vol
        m = self.mdb
        # alternate MDB sits in the second-to-last 512-byte block of the volume
        cands = []
        vb = vol.vol_len // 512
        if vb >= 2:
            cands.append((vb - 2) * 512)
        # a volume may be shorter than the file; also try the end of the
        # allocation area as reported by the MDB
        alt2 = m["drAlBlSt"] * 512 + m["drNmAlBlks"] * m["drAlBlkSiz"]
        for extra in (alt2, alt2 - 512, alt2 + 512):
            if extra >= 0 and extra not in cands:
                cands.append(extra)

        found = None
        for c in cands:
            amdb, _ = vol.parse_mdb(c)
            if amdb and amdb["drSigWord"] == MDB_SIG:
                found = (c, amdb)
                break
        if not found:
            self.v("ALTMDB",
                   "no alternate MDB with signature 0x4244 found at any of the "
                   "expected locations (volume offsets %s)"
                   % ", ".join(str(c) for c in cands))
            return
        pos, amdb = found
        self.report.stats["altmdb_offset"] = pos
        # Geometry fields: a mismatch here is unambiguous structural damage.
        geom = ("drNmAlBlks", "drAlBlkSiz", "drAlBlSt", "drCTFlSize",
                "drXTFlSize")
        # Volatile bookkeeping: real Mac OS does NOT rewrite the alternate MDB
        # on every allocation, so on a genuinely healthy guest-written volume
        # these routinely hold the values frozen at format time.  Still
        # reported by default (the spec asks for them), suppressible with
        # --altmdb-geometry-only.
        volatile = ("drNxtCNID", "drFreeBks")
        for f in geom:
            if amdb[f] != m[f]:
                self.v("ALTMDB",
                       "%s mismatch: primary=%d alternate=%d (alt MDB at "
                       "volume offset %d)" % (f, m[f], amdb[f], pos))
        for f in volatile:
            if amdb[f] != m[f]:
                msg = ("%s mismatch: primary=%d alternate=%d (alt MDB at "
                       "volume offset %d) [volatile bookkeeping field -- "
                       "commonly stale on healthy volumes]"
                       % (f, m[f], amdb[f], pos))
                if self.altmdb_geometry_only:
                    self.w("ALTMDB", msg)
                else:
                    self.v("ALTMDB", msg)

    # ---------------------------------------------------------------------
    # ownership
    # ---------------------------------------------------------------------
    def claim_extents(self, extents, owner_desc):
        nblk = self.mdb["drNmAlBlks"]
        for start, count in extents:
            if count == 0:
                continue
            if start >= nblk or start + count > nblk:
                self.v("EXTENT_RANGE",
                       "%s extent (start=%d, count=%d) runs past the end of "
                       "the volume (drNmAlBlks=%d)"
                       % (owner_desc, start, count, nblk))
                count = max(0, min(count, nblk - start))
                if count <= 0:
                    continue
            for b in range(start, start + count):
                prev = self.owner[b]
                if prev is None:
                    self.owner[b] = owner_desc
                else:
                    self.v("CROSSLINK",
                           "alloc block %d claimed by both %s and %s"
                           % (b, prev, owner_desc))

    def claim_fork(self, fork, owner_desc, _unused):
        self.claim_extents(fork.extents, owner_desc)

    def overflow_extents(self, cnid, forktype, base_extents):
        """Extents from the extents-overflow B-tree for this fork, ordered by
        their first-allocation-block-number key."""
        recs = self.xt_overflow.get((cnid, forktype))
        if not recs:
            return []
        out = []
        for fabn, exts in sorted(recs):
            out.extend([(s, c) for (s, c) in exts if c])
        return out

    def parse_extents_records(self):
        for key, data, node in self.xt.records:
            if len(key) < 8:
                continue
            forktype = key[1]
            cnid = struct.unpack_from(">I", key, 2)[0]
            fabn = struct.unpack_from(">H", key, 6)[0]
            if len(data) < 12:
                self.v("BTREE_NODE",
                       "extents B-tree: record for CNID %d fork 0x%02x has "
                       "%d data bytes, expected 12" % (cnid, forktype, len(data)))
                continue
            e = struct.unpack_from(">6H", data, 0)
            exts = [(e[0], e[1]), (e[2], e[3]), (e[4], e[5])]
            self.xt_overflow.setdefault((cnid, forktype), []).append((fabn, exts))

    # ---------------------------------------------------------------------
    def check_forksize(self, desc, logical, physical, fork):
        absz = self.mdb["drAlBlkSiz"]
        nb = fork.total_blocks()
        expect = nb * absz
        if logical > physical:
            self.v("FORKSIZE",
                   "%s: logical EOF %d exceeds physical EOF %d"
                   % (desc, logical, physical))
        if physical != expect:
            self.v("FORKSIZE",
                   "%s: physical EOF %d != %d blocks x %d bytes = %d"
                   % (desc, physical, nb, absz, expect))

    # ---------------------------------------------------------------------
    def check_cat_order(self):
        st = self.report.stats
        skipped = 0
        prev = None
        prev_node = None
        for key, data, node in self.cat.records:
            if len(key) < 7:
                continue
            par = struct.unpack_from(">I", key, 2)[0]
            name = _pstr(key, 6, 31)
            cur = (par, name)
            if prev is not None:
                c = _cat_key_cmp(prev, cur)
                if c is None:
                    skipped += 1
                elif c == 0:
                    self.v("CAT_ORDER",
                           "duplicate catalog key (parent=%d, name=%r) in node %d"
                           % (par, name.decode("mac-roman", "replace"), node))
                elif c > 0:
                    self.v("CAT_ORDER",
                           "keys out of order: (parent=%d, name=%r) in node %s "
                           "precedes (parent=%d, name=%r) in node %d"
                           % (prev[0], prev[1].decode("mac-roman", "replace"),
                              prev_node, par,
                              name.decode("mac-roman", "replace"), node))
            prev = cur
            prev_node = node
        st["CAT_ORDER_SKIPPED"] = skipped

    # ---------------------------------------------------------------------
    def parse_catalog(self):
        m = self.mdb
        self.dirs = {}     # dirID -> dict(name, parent, valence, key)
        self.files = {}    # fileID -> dict(...)
        self.dir_threads = {}   # dirID -> (parent, name)
        self.file_threads = {}  # fileID -> (parent, name)
        self.children = {}      # parentID -> count
        self.all_cnids = set()
        self.records_by_key = []
        st = self.report.stats
        bad_type = 0

        for key, data, node in self.cat.records:
            if len(key) < 7 or len(data) < 1:
                continue
            par = struct.unpack_from(">I", key, 2)[0]
            name = _pstr(key, 6, 31)
            rtype = data[0]

            if rtype == CDR_DIR:
                if len(data) < LEN_DIR_REC:
                    self.v("REC_LEN",
                           "directory record %r (parent %d) is %d bytes, "
                           "expected %d" % (name.decode("mac-roman", "replace"),
                                            par, len(data), LEN_DIR_REC))
                    continue
                flags, valence, dirid = struct.unpack_from(">HHI", data, 2)
                self.dirs[dirid] = {
                    "name": name, "parent": par, "valence": valence,
                    "node": node,
                }
                self.all_cnids.add(dirid)
                self.children[par] = self.children.get(par, 0) + 1

            elif rtype == CDR_FIL:
                if len(data) < LEN_FIL_REC:
                    self.v("REC_LEN",
                           "file record %r (parent %d) is %d bytes, expected %d"
                           % (name.decode("mac-roman", "replace"), par,
                              len(data), LEN_FIL_REC))
                    continue
                flags = data[1]
                fid = struct.unpack_from(">I", data, 20)[0]
                dlog = struct.unpack_from(">I", data, 26)[0]
                dphy = struct.unpack_from(">I", data, 30)[0]
                rlog = struct.unpack_from(">I", data, 36)[0]
                rphy = struct.unpack_from(">I", data, 40)[0]
                dext = struct.unpack_from(">6H", data, 74)
                rext = struct.unpack_from(">6H", data, 86)
                self.files[fid] = {
                    "name": name, "parent": par, "flags": flags, "node": node,
                }
                self.all_cnids.add(fid)
                self.children[par] = self.children.get(par, 0) + 1

                nm = name.decode("mac-roman", "replace")
                for label, ftype, log, phy, base in (
                        ("data", FORK_DATA, dlog, dphy,
                         list(zip(dext[0::2], dext[1::2]))),
                        ("rsrc", FORK_RSRC, rlog, rphy,
                         list(zip(rext[0::2], rext[1::2])))):
                    exts = [(s, c) for (s, c) in base if c]
                    exts += self.overflow_extents(fid, ftype, exts)
                    if exts:
                        self.claim_extents(
                            exts, "'%s' %s fork" % (nm, label))
                    nb = sum(c for _, c in exts)
                    absz = m["drAlBlkSiz"]
                    if log > phy:
                        self.v("FORKSIZE",
                               "'%s' %s fork: logical EOF %d exceeds physical "
                               "EOF %d" % (nm, label, log, phy))
                    if phy != nb * absz:
                        self.v("FORKSIZE",
                               "'%s' %s fork: physical EOF %d != %d extent "
                               "blocks x %d = %d"
                               % (nm, label, phy, nb, absz, nb * absz))

            elif rtype == CDR_THD:
                tpar = struct.unpack_from(">I", data, 10)[0] if len(data) >= 14 else 0
                tname = _pstr(data, 14, 31)
                self.dir_threads[par] = (tpar, tname, node, len(data))
                if len(data) != LEN_THD_REC:
                    self._thread_len(par, "directory", len(data), data)

            elif rtype == CDR_FTH:
                tpar = struct.unpack_from(">I", data, 10)[0] if len(data) >= 14 else 0
                tname = _pstr(data, 14, 31)
                self.file_threads[par] = (tpar, tname, node, len(data))
                if len(data) != LEN_THD_REC:
                    self._thread_len(par, "file", len(data), data)
            else:
                bad_type += 1
                self.v("REC_TYPE",
                       "unknown catalog record type %d for key (parent=%d, "
                       "name=%r) in node %d"
                       % (rtype, par, name.decode("mac-roman", "replace"), node))
        st["unknown_record_types"] = bad_type
        st["dir_threads"] = len(self.dir_threads)
        st["file_threads"] = len(self.file_threads)

    def _thread_len(self, cnid, kind, n, data):
        msg = ("%s thread record for CNID %d is %d bytes, expected %d "
               "(HFS thdCName is a fixed 32-byte Pascal string); bytes=%s"
               % (kind, cnid, n, LEN_THD_REC, data[:min(n, 48)].hex()))
        if self.baseline_quirks:
            self.w("THREAD_LEN", msg + "  [downgraded by --baseline-quirks]")
        else:
            self.v("THREAD_LEN", msg)

    # ---------------------------------------------------------------------
    def check_threads(self):
        for dirid, d in sorted(self.dirs.items()):
            nm = d["name"].decode("mac-roman", "replace")
            t = self.dir_threads.get(dirid)
            if t is None:
                self.v("THREAD",
                       "directory '%s' (CNID %d) has no thread record keyed "
                       "(%d, empty name)" % (nm, dirid, dirid))
                continue
            tpar, tname, node, _n = t
            if tpar != d["parent"]:
                self.v("THREAD",
                       "directory '%s' (CNID %d): thread parentID=%d but the "
                       "directory's own key says parent=%d"
                       % (nm, dirid, tpar, d["parent"]))
            if tname != d["name"]:
                self.v("THREAD",
                       "directory '%s' (CNID %d): thread nodeName=%r does not "
                       "match the directory's key name"
                       % (nm, dirid, tname.decode("mac-roman", "replace")))

        for fid, f in sorted(self.files.items()):
            nm = f["name"].decode("mac-roman", "replace")
            has_flag = bool(f["flags"] & FILE_THREAD_MASK)
            t = self.file_threads.get(fid)
            if has_flag and t is None:
                self.v("THREAD",
                       "file '%s' (CNID %d) has filFlags fileThread bit set "
                       "but no type-4 thread record keyed (%d, empty name)"
                       % (nm, fid, fid))
                continue
            if t is None:
                continue
            tpar, tname, node, _n = t
            if tpar != f["parent"]:
                self.v("THREAD",
                       "file '%s' (CNID %d): thread parentID=%d but the file's "
                       "own key says parent=%d" % (nm, fid, tpar, f["parent"]))
            if tname != f["name"]:
                self.v("THREAD",
                       "file '%s' (CNID %d): thread nodeName=%r does not match "
                       "the file's key name"
                       % (nm, fid, tname.decode("mac-roman", "replace")))

        # threads pointing at nothing
        for cnid, (tpar, tname, node, _n) in sorted(self.dir_threads.items()):
            if cnid not in self.dirs:
                self.v("THREAD",
                       "orphan directory thread for CNID %d (name %r): no "
                       "directory record with that dirID"
                       % (cnid, tname.decode("mac-roman", "replace")))
        for cnid, (tpar, tname, node, _n) in sorted(self.file_threads.items()):
            if cnid not in self.files:
                self.v("THREAD",
                       "orphan file thread for CNID %d (name %r): no file "
                       "record with that fileID"
                       % (cnid, tname.decode("mac-roman", "replace")))

    # ---------------------------------------------------------------------
    def check_parents(self):
        for dirid, d in sorted(self.dirs.items()):
            p = d["parent"]
            if p == ROOT_PAR_ID:
                if dirid != ROOT_DIR_ID:
                    self.v("PARENT",
                           "directory '%s' (CNID %d) claims parent %d "
                           "(kHFSRootParentID) but is not the root directory "
                           "(CNID 2)"
                           % (d["name"].decode("mac-roman", "replace"),
                              dirid, p))
                continue
            if p not in self.dirs:
                self.v("PARENT",
                       "directory '%s' (CNID %d) has parent CNID %d, which is "
                       "not a directory on this volume"
                       % (d["name"].decode("mac-roman", "replace"), dirid, p))
        for fid, f in sorted(self.files.items()):
            p = f["parent"]
            if p not in self.dirs:
                self.v("PARENT",
                       "file '%s' (CNID %d) has parent CNID %d, which is not a "
                       "directory on this volume"
                       % (f["name"].decode("mac-roman", "replace"), fid, p))

    # ---------------------------------------------------------------------
    def check_valence(self):
        for dirid, d in sorted(self.dirs.items()):
            actual = self.children.get(dirid, 0)
            if d["valence"] != actual:
                self.v("VALENCE",
                       "directory '%s' (CNID %d): valence=%d but %d catalog "
                       "records name it as parent"
                       % (d["name"].decode("mac-roman", "replace"), dirid,
                          d["valence"], actual))
        m = self.mdb
        nfiles = len(self.files)
        # drDirCnt counts directories EXCLUDING the root directory
        ndirs = len(self.dirs) - (1 if ROOT_DIR_ID in self.dirs else 0)
        if m["drFilCnt"] != nfiles:
            self.v("VALENCE",
                   "MDB drFilCnt=%d but %d file records were walked"
                   % (m["drFilCnt"], nfiles))
        if m["drDirCnt"] != ndirs:
            self.v("VALENCE",
                   "MDB drDirCnt=%d but %d directory records (excluding the "
                   "root) were walked" % (m["drDirCnt"], ndirs))

    # ---------------------------------------------------------------------
    def check_nextcnid(self):
        m = self.mdb
        if not self.all_cnids:
            return
        hi = max(self.all_cnids)
        self.report.stats["highest_cnid"] = hi
        if m["drNxtCNID"] <= hi:
            self.v("NEXTCNID",
                   "drNxtCNID=%d is not greater than the highest CNID in use "
                   "(%d)" % (m["drNxtCNID"], hi))

    # ---------------------------------------------------------------------
    def check_bitmap(self):
        m = self.mdb
        nblk = m["drNmAlBlks"]
        need = (nblk + 7) // 8
        bm = self.vol.vread(m["drVBMSt"] * 512, need)
        if len(bm) < need:
            self.v("BITMAP_SHORT",
                   "volume bitmap is truncated: need %d bytes at volume offset "
                   "%d, got %d" % (need, m["drVBMSt"] * 512, len(bm)))
            bm = bm + b"\0" * (need - len(bm))

        used_bits = 0
        missing = 0
        orphan = 0
        orphan_list = []
        for b in range(nblk):
            bit = (bm[b >> 3] >> (7 - (b & 7))) & 1
            if bit:
                used_bits += 1
            claimed = self.owner[b] is not None
            if claimed and not bit:
                missing += 1
                self.v("BITMAP_MISSING",
                       "alloc block %d is claimed by %s but marked FREE in the "
                       "volume bitmap" % (b, self.owner[b]))
            elif bit and not claimed:
                orphan += 1
                if len(orphan_list) < MAX_DETAIL:
                    orphan_list.append(b)

        st = self.report.stats
        st["bitmap_used_bits"] = used_bits
        st["bitmap_free_bits"] = nblk - used_bits
        st["bitmap_missing"] = missing
        st["bitmap_orphan"] = orphan

        if orphan:
            self.v("BITMAP_ORPHAN",
                   "%d allocation block(s) are marked USED in the bitmap but "
                   "claimed by no fork (leaked space); first offenders: %s%s"
                   % (orphan, orphan_list,
                      " ..." if orphan > len(orphan_list) else ""))

        free = nblk - used_bits
        if m["drFreeBks"] != free:
            self.v("FREEBKS",
                   "drFreeBks=%d but the bitmap has %d zero bits within the "
                   "first %d bits" % (m["drFreeBks"], free, nblk))


# ---------------------------------------------------------------------------
# public API
# ---------------------------------------------------------------------------

def verify(path, offset=0, baseline_quirks=False,
           altmdb_geometry_only=False) -> Report:
    return Checker(path, offset, baseline_quirks, altmdb_geometry_only).run()


def find_hfs_partition(path):
    """Return a list of (start_byte, block_count_bytes, name, type) for
    Apple_HFS partitions found in an Apple Partition Map, or []."""
    out = []
    try:
        fh = open(path, "rb")
    except OSError:
        return out
    with fh:
        head = fh.read(512 * 64)
    for b in range(1, len(head) // 512):
        o = b * 512
        if struct.unpack_from(">H", head, o)[0] != 0x504D:
            continue
        start, cnt = struct.unpack_from(">II", head, o + 8)
        name = head[o + 16:o + 48].split(b"\0")[0].decode("ascii", "replace")
        typ = head[o + 48:o + 80].split(b"\0")[0].decode("ascii", "replace")
        if "Apple_HFS" in typ:
            out.append((start * 512, cnt * 512, name, typ))
    return out


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(
        description="HFS Standard structural consistency checker")
    ap.add_argument("image")
    ap.add_argument("--offset", type=int, default=0,
                    help="byte offset of the volume start (partition offset)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--baseline-quirks", action="store_true",
                    help="downgrade THREAD_LEN (short thread records, a known "
                         "machfs writer quirk) from a violation to a warning")
    ap.add_argument("--altmdb-geometry-only", action="store_true",
                    help="downgrade alternate-MDB drNxtCNID/drFreeBks "
                         "mismatches to warnings; real Mac OS leaves these "
                         "stale in the alternate MDB on healthy volumes")
    ap.add_argument("--auto-offset", action="store_true",
                    help="if no MDB at --offset, scan an Apple Partition Map "
                         "for an Apple_HFS partition and use it")
    args = ap.parse_args(argv)

    offset = args.offset
    rep = verify(args.image, offset, args.baseline_quirks,
                 args.altmdb_geometry_only)

    if rep.unreadable and args.auto_offset and offset == 0:
        parts = find_hfs_partition(args.image)
        for (start, _n, name, typ) in parts:
            trial = verify(args.image, start, args.baseline_quirks,
                           args.altmdb_geometry_only)
            if not trial.unreadable:
                rep = trial
                offset = start
                rep.stats["auto_offset_partition"] = name
                break

    if args.json:
        d = rep.to_json()
        d["stats"]["offset"] = offset
        print(json.dumps(d, indent=2, default=str))
    else:
        print("=" * 72)
        print("HFS verify: %s (offset %d)" % (args.image, offset))
        print("=" * 72)
        if rep.unreadable:
            print("RESULT: UNREADABLE -- could not parse; this is NOT a clean "
                  "result")
        elif rep.ok:
            print("RESULT: CLEAN -- no structural violations found")
        else:
            print("RESULT: %d VIOLATION LINE(S)" % len(rep.violations))
        print()
        if rep.stats:
            print("-- stats " + "-" * 62)
            for k, v in rep.stats.items():
                print("  %-32s %s" % (k, v))
            print()
        if rep.warnings:
            print("-- warnings (%d) " % len(rep.warnings) + "-" * 50)
            for wl in rep.warnings[:MAX_DETAIL]:
                print("  " + wl)
            if len(rep.warnings) > MAX_DETAIL:
                print("  ... and %d more" % (len(rep.warnings) - MAX_DETAIL))
            print()
        if rep.violations:
            print("-- violations " + "-" * 57)
            for vl in rep.violations:
                print("  " + vl)
            print()

    if rep.unreadable:
        return 2
    return 0 if rep.ok else 1


if __name__ == "__main__":
    sys.exit(main())
