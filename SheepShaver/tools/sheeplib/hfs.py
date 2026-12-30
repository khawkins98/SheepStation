"""Narrow, read-only classic-HFS catalog and fork reader for ``sheep``.

This is not a general filesystem implementation.  It reads the Master Directory
Block, walks the catalog and extents-overflow B-trees, locates files by their
catalog metadata, and streams one fork from its allocation-block extents.  The
source handle is only ever sought and read; a whole media partition is never
loaded into memory.

The parser originated in this repository's ``e2e/sse2e/bootvol.py`` structural
validator (#194).  Keeping the byte decoding here gives the validator and #388's
ROM extraction path one implementation instead of two subtly different HFS
walkers.

Format references: Inside Macintosh: Files, chapter 2 (MDB, catalog records,
extents overflow, and B*-trees).  All on-disk integers are big-endian.
"""

from __future__ import annotations

import stat
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path


MDB_SIG = 0x4244
HFSPLUS_SIGS = (0x482B, 0x4858)
MDB_OFFSET = 1024
HFS_BLOCK_SIZE = 512

DATA_FORK = 0x00
RESOURCE_FORK = 0xFF
EXTENTS_FILE_CNID = 3
CATALOG_FILE_CNID = 4


class HfsError(ValueError):
    """The volume is unsupported, malformed, or cannot satisfy the requested read."""


def _u16(buf: bytes, offset: int) -> int:
    try:
        return struct.unpack_from(">H", buf, offset)[0]
    except struct.error as exc:
        raise HfsError(f"short HFS structure at offset 0x{offset:x}") from exc


def _u32(buf: bytes, offset: int) -> int:
    try:
        return struct.unpack_from(">I", buf, offset)[0]
    except struct.error as exc:
        raise HfsError(f"short HFS structure at offset 0x{offset:x}") from exc


def _extent_record(buf: bytes, offset: int) -> list[tuple[int, int]]:
    """Decode an HFS ExtDataRec, dropping its unused zero-length entries."""
    return [(start, count) for start, count in
            ((_u16(buf, offset + i * 4), _u16(buf, offset + i * 4 + 2))
             for i in range(3)) if count]


@dataclass(frozen=True)
class ForkExtent:
    """One physical run contributing bytes to a logical file fork.

    ``image_offset`` is absolute within the supplied media file. ``length`` is
    the number of logical fork bytes in this run; the final run may therefore
    be shorter than its allocation. ``allocated_length`` records the physical
    allocation consumed on disk.
    """

    file_offset: int
    image_offset: int
    length: int
    allocated_length: int
    allocation_start: int
    allocation_blocks: int


# Clean-room localized Mac OS 9 folder metadata discovery and read-only ATI
# extension inspection (WB-6, WC-3a).
# Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
# (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
# GPL-2.0-or-later):
#   - product/InstallCore.swift (ClassicFolders 'zsys'/'MACS', 'itlc', 'fld#',
#     'nfd#' localized folder resolution; classicVersion 'vers' id=1 reading)
#   - product/SelfTest.swift (Japanese 'itlc' script 1 / 'fld#' / 'nfd#' contract)
# Implemented independently over SheepStation's read-only sheeplib/hfs.py and
# HFS+ readers with zero image mutation and zero proprietary binaries.

SCRIPT_CODECS: dict[int, str] = {
    0: "mac_roman",       # smRoman
    1: "shift_jis",       # smJapanese (MacJapanese)
    2: "big5",            # smTradChinese
    3: "cp949",           # smKorean
    4: "mac_arabic",      # smArabic
    6: "mac_greek",       # smGreek
    7: "mac_cyrillic",    # smCyrillic
    21: "mac_iceland",    # smIcelandic
    25: "gb18030",        # smSimpChinese (superset of GB2312/GBK)
    29: "mac_latin2",     # smCentralEuroRoman
    32: "mac_roman",      # smUninterp
}


def codec_for_script(script_code: int) -> str:
    """Return the Python codec name for a Mac OS Script Manager script code."""
    return SCRIPT_CODECS.get(script_code, "mac_roman")


def decode_hfs_name(raw_name: bytes, script_code: int = 0) -> str:
    """Decode raw HFS Pascal name bytes using the volume/System script code."""
    codec = codec_for_script(script_code)
    try:
        return raw_name.decode(codec, "replace")
    except LookupError:
        return raw_name.decode("mac_roman", "replace")


@dataclass
class FileRec:
    parent: int
    name: str
    cnid: int
    dlen: int
    rlen: int
    dext: list[tuple[int, int]] = field(default_factory=list)
    rext: list[tuple[int, int]] = field(default_factory=list)
    ftype: bytes = b""
    creator: bytes = b""
    fd_flags: int = 0
    raw_name: bytes = b""


@dataclass
class FolderRec:
    parent: int
    name: str
    dirid: int
    fd_flags: int = 0
    raw_name: bytes = b""


def decode_catalog_record(rec: bytes) -> FileRec | FolderRec | None:
    """Decode one HFS catalog leaf record."""
    if len(rec) < 8 or rec[0] == 0:
        return None
    key_len = rec[0]
    key_end = 1 + key_len
    if key_end > len(rec):
        raise HfsError("catalog key extends past its B-tree record")
    parent = _u32(rec, 2)
    name_len = rec[6]
    if 7 + name_len > key_end:
        raise HfsError("catalog name extends past its key")
    raw_name = rec[7:7 + name_len]
    name = raw_name.decode("mac-roman", "replace")

    # Record data begins after the key, rounded to an even byte boundary.
    dstart = key_end + (key_end & 1)
    if dstart >= len(rec):
        raise HfsError("catalog record has no data payload")
    rtype = rec[dstart]
    if rtype == 1:  # CdrDirRec: dirDirID @ +6, DInfo.frFlags @ +30
        if dstart + 10 > len(rec):
            raise HfsError("short HFS folder record")
        fd_flags = _u16(rec, dstart + 30) if dstart + 32 <= len(rec) else 0
        return FolderRec(
            parent=parent,
            name=name,
            dirid=_u32(rec, dstart + 6),
            fd_flags=fd_flags,
            raw_name=raw_name,
        )
    if rtype == 2:  # CdrFilRec, through filRExtRec @ +86
        if dstart + 98 > len(rec):
            raise HfsError("short HFS file record")
        return FileRec(
            parent=parent,
            name=name,
            cnid=_u32(rec, dstart + 20),
            dlen=_u32(rec, dstart + 26),
            rlen=_u32(rec, dstart + 36),
            dext=_extent_record(rec, dstart + 74),
            rext=_extent_record(rec, dstart + 86),
            ftype=rec[dstart + 4:dstart + 8],
            creator=rec[dstart + 8:dstart + 12],
            fd_flags=_u16(rec, dstart + 12),
            raw_name=raw_name,
        )
    # Thread records are not file/folder entries and are deliberately ignored.
    return None


class HfsVolume:
    """Read-only classic-HFS volume over a seekable binary file handle.

    ``base`` is the absolute byte offset of the HFS partition within the media.
    ``size`` is the optional partition length and enables strict range checks.
    """

    def __init__(self, fh, base: int = 0, size: int | None = None):
        self.fh = fh
        self.base = base
        self.size = size
        mdb = self._read_exact(MDB_OFFSET, HFS_BLOCK_SIZE)
        signature = _u16(mdb, 0)
        if signature in HFSPLUS_SIGS:
            raise HfsError("HFS+ / HFSX is not supported by the classic-HFS reader")
        if signature != MDB_SIG:
            raise HfsError(
                f"not an HFS 'BD' volume at base {base} (signature 0x{signature:04x})")

        self.mdb = mdb
        self.num_allocation_blocks = _u16(mdb, 18)
        self.al_blk_siz = _u32(mdb, 20)
        self.al_bl_st = _u16(mdb, 28)
        if self.al_blk_siz == 0 or self.al_blk_siz % HFS_BLOCK_SIZE:
            raise HfsError(
                f"invalid HFS allocation-block size {self.al_blk_siz} (must be a 512 multiple)")
        name_len = min(mdb[36], 27)
        self.raw_volname = mdb[37:37 + name_len]
        self.volname = self.raw_volname.decode("mac-roman", "replace")
        self.next_cnid = _u32(mdb, 30)
        self.file_count = _u32(mdb, 84)
        self.dir_count = _u32(mdb, 88)
        self.blessed = _u32(mdb, 92)

        # drXTFlSize/drXTExtRec and drCTFlSize/drCTExtRec.
        self.xt_fl_size = _u32(mdb, 130)
        self.xt_ext = _extent_record(mdb, 134)
        self.ct_fl_size = _u32(mdb, 146)
        self.ct_ext = _extent_record(mdb, 150)
        self._overflow: dict[tuple[int, int], list[tuple[int, list[tuple[int, int]]]]] | None = None
        self._catalog_cache: tuple[list[FileRec], list[FolderRec]] | None = None

    def _read_exact(self, relative_offset: int, length: int) -> bytes:
        if relative_offset < 0 or length < 0:
            raise HfsError("negative HFS read")
        if self.size is not None and relative_offset + length > self.size:
            raise HfsError(
                f"HFS read 0x{relative_offset:x}+0x{length:x} exceeds partition size 0x{self.size:x}")
        self.fh.seek(self.base + relative_offset)
        data = self.fh.read(length)
        if len(data) != length:
            raise HfsError(
                f"short HFS read at image offset 0x{self.base + relative_offset:x}: "
                f"wanted {length}, got {len(data)}")
        return data

    def _allocation_offset(self, block: int) -> int:
        return self.al_bl_st * HFS_BLOCK_SIZE + block * self.al_blk_siz

    def _validate_raw_extents(self, extents: list[tuple[int, int]], label: str) -> None:
        for start, count in extents:
            if count <= 0:
                raise HfsError(f"{label} contains a zero-length extent")
            if self.num_allocation_blocks and start + count > self.num_allocation_blocks:
                raise HfsError(
                    f"{label} extent {start}+{count} exceeds the volume's "
                    f"{self.num_allocation_blocks} allocation blocks")

    def _read_raw_extents(self, extents: list[tuple[int, int]], size: int) -> bytes:
        """Read full allocation runs, then trim to the logical fork size.

        Full-run reads keep the existing E2E transport model honest: every source read
        remains 512-byte aligned even when the logical file length is not.
        """
        self._validate_raw_extents(extents, "fork")
        remaining = size
        out = bytearray()
        for start, count in extents:
            if remaining <= 0:
                break
            allocated = count * self.al_blk_siz
            chunk = self._read_exact(self._allocation_offset(start), allocated)
            take = min(remaining, len(chunk))
            out += chunk[:take]
            remaining -= take
        if remaining:
            raise HfsError(f"fork extents are {remaining} bytes short of logical size {size}")
        return bytes(out)

    def _read_fork_range(self, extents: list[tuple[int, int]], fork_size: int,
                         offset: int, length: int) -> bytes:
        """Read a logical byte range without assembling the whole B-tree file."""
        if offset < 0 or length < 0 or offset + length > fork_size:
            raise HfsError(
                f"fork range 0x{offset:x}+0x{length:x} exceeds size 0x{fork_size:x}")
        self._validate_raw_extents(extents, "B-tree fork")
        wanted_start, wanted_end = offset, offset + length
        logical = 0
        out = bytearray()
        for start, count in extents:
            allocated = count * self.al_blk_siz
            run_start, run_end = logical, logical + allocated
            logical = run_end
            overlap_start = max(wanted_start, run_start)
            overlap_end = min(wanted_end, run_end)
            if overlap_start >= overlap_end:
                continue
            within = overlap_start - run_start
            out += self._read_exact(
                self._allocation_offset(start) + within, overlap_end - overlap_start)
            if len(out) == length:
                return bytes(out)
        raise HfsError("B-tree fork extents do not cover the requested range")

    def _btree_leaves(self, extents: list[tuple[int, int]], file_size: int):
        """Yield exact records from a B*-tree's linked leaf-node chain."""
        if file_size < HFS_BLOCK_SIZE:
            if file_size == 0:
                return
            raise HfsError("HFS B-tree is smaller than its header node")
        header_prefix = self._read_fork_range(extents, file_size, 0, HFS_BLOCK_SIZE)
        if len(header_prefix) < 34:
            raise HfsError("short HFS B-tree header")
        node_size = _u16(header_prefix, 14 + 18)
        first_leaf = _u32(header_prefix, 14 + 10)
        last_leaf = _u32(header_prefix, 14 + 14)
        if node_size < HFS_BLOCK_SIZE or node_size > 32768 or node_size & (node_size - 1):
            raise HfsError(f"unsafe HFS B-tree node size {node_size}")
        node_count = (file_size + node_size - 1) // node_size
        node = first_leaf
        seen: set[int] = set()
        while node:
            if node in seen:
                raise HfsError(f"cycle in HFS B-tree leaf chain at node {node}")
            if node >= node_count or node * node_size + node_size > file_size:
                raise HfsError(f"HFS B-tree leaf node {node} lies outside the file")
            seen.add(node)
            nd = self._read_fork_range(extents, file_size, node * node_size, node_size)
            flink = _u32(nd, 0)
            kind = struct.unpack_from(">b", nd, 8)[0]
            nrec = _u16(nd, 10)
            if kind != -1:
                raise HfsError(f"HFS B-tree leaf chain points to node kind {kind}")
            if nrec > (node_size - 14) // 2:
                raise HfsError(f"unsafe HFS B-tree record count {nrec}")
            offsets = [_u16(nd, node_size - 2 * (i + 1)) for i in range(nrec + 1)]
            if offsets != sorted(offsets) or offsets[0] < 14 or offsets[-1] > node_size - 2 * (nrec + 1):
                raise HfsError("invalid HFS B-tree record-offset table")
            for start, end in zip(offsets, offsets[1:]):
                if end <= start:
                    raise HfsError("empty or reversed HFS B-tree record")
                yield nd[start:end]
            if node == last_leaf:
                if flink:
                    raise HfsError("last HFS B-tree leaf has a non-zero forward link")
                return
            node = flink
        if first_leaf:
            raise HfsError("HFS B-tree leaf chain ended before its declared last leaf")

    def _load_extents_overflow(self) -> None:
        if self._overflow is not None:
            return
        self._overflow = {}
        if self.xt_fl_size == 0:
            return
        initial_capacity = sum(count for _start, count in self.xt_ext) * self.al_blk_siz
        if initial_capacity < self.xt_fl_size:
            # Extending the extents file through records stored in that same unread tail is a
            # separate bootstrap problem. Fail explicitly instead of silently missing records.
            raise HfsError(
                "extents-overflow file exceeds the extents recorded in the MDB; "
                "self-overflow bootstrap is unsupported")
        for rec in self._btree_leaves(self.xt_ext, self.xt_fl_size):
            if len(rec) < 20 or rec[0] != 7:
                continue
            fork_type = rec[1]
            file_cnid = _u32(rec, 2)
            file_block = _u16(rec, 6)
            exts = _extent_record(rec, 8)
            if exts:
                self._overflow.setdefault((fork_type, file_cnid), []).append((file_block, exts))

    def _complete_raw_extents(self, file_cnid: int, fork_type: int,
                              initial: list[tuple[int, int]], size: int) -> list[tuple[int, int]]:
        if size == 0:
            return []
        required = (size + self.al_blk_siz - 1) // self.al_blk_siz
        extents = list(initial)
        covered = sum(count for _start, count in extents)
        if covered < required:
            self._load_extents_overflow()
            records = sorted(self._overflow.get((fork_type, file_cnid), ()))
            for file_block, more in records:
                if covered >= required:
                    break
                if file_block != covered:
                    raise HfsError(
                        f"extent chain for CNID {file_cnid} fork 0x{fork_type:02x} "
                        f"jumps from file block {covered} to {file_block}")
                extents.extend(more)
                covered += sum(count for _start, count in more)
        if covered < required:
            raise HfsError(
                f"extent chain for CNID {file_cnid} covers {covered} allocation blocks; "
                f"{required} required")
        self._validate_raw_extents(extents, f"CNID {file_cnid} fork")
        return extents

    def _catalog_extents(self) -> list[tuple[int, int]]:
        return self._complete_raw_extents(
            CATALOG_FILE_CNID, DATA_FORK, self.ct_ext, self.ct_fl_size)

    def catalog_records(self) -> tuple[list[FileRec], list[FolderRec]]:
        if self._catalog_cache is None:
            files: list[FileRec] = []
            folders: list[FolderRec] = []
            extents = self._catalog_extents()
            for rec in self._btree_leaves(extents, self.ct_fl_size):
                decoded = decode_catalog_record(rec)
                if isinstance(decoded, FileRec):
                    files.append(decoded)
                elif isinstance(decoded, FolderRec):
                    folders.append(decoded)
            self._catalog_cache = (files, folders)
        # Return fresh lists so a caller cannot mutate the cache shared by later lookups.
        return list(self._catalog_cache[0]), list(self._catalog_cache[1])

    def path_of(self, record: FileRec | FolderRec, *, script_code: int = 0) -> tuple[str, ...]:
        """Return a volume-relative catalog path, excluding the root volume name."""
        _files, folders = self.catalog_records()
        by_id = {folder.dirid: folder for folder in folders}
        def _decode(entry: FileRec | FolderRec) -> str:
            if script_code and entry.raw_name:
                return decode_hfs_name(entry.raw_name, script_code)
            return entry.name
        names = [_decode(record)]
        parent = record.parent
        seen: set[int] = set()
        while parent not in (0, 1, 2):
            if parent in seen:
                raise HfsError(f"cycle in catalog parent chain at CNID {parent}")
            seen.add(parent)
            folder = by_id.get(parent)
            if folder is None:
                raise HfsError(f"catalog parent CNID {parent} does not resolve to a folder")
            names.append(_decode(folder))
            parent = folder.parent
        names.reverse()
        return tuple(names)

    def find_files(self, *, file_type: bytes | None = None,
                   creator: bytes | None = None) -> list[FileRec]:
        files, _folders = self.catalog_records()
        return [record for record in files
                if (file_type is None or record.ftype == file_type)
                and (creator is None or record.creator == creator)]

    def fork_extents(self, record: FileRec, *, resource: bool = False) -> list[ForkExtent]:
        """Return the complete, ordered physical extent list for one file fork."""
        fork_type = RESOURCE_FORK if resource else DATA_FORK
        size = record.rlen if resource else record.dlen
        initial = record.rext if resource else record.dext
        raw = self._complete_raw_extents(record.cnid, fork_type, initial, size)
        remaining = size
        file_offset = 0
        out: list[ForkExtent] = []
        for start, count in raw:
            if remaining <= 0:
                break
            allocated = count * self.al_blk_siz
            logical = min(remaining, allocated)
            out.append(ForkExtent(
                file_offset=file_offset,
                image_offset=self.base + self._allocation_offset(start),
                length=logical,
                allocated_length=allocated,
                allocation_start=start,
                allocation_blocks=count,
            ))
            file_offset += logical
            remaining -= logical
        return out

    def read_fork(self, record: FileRec, *, resource: bool = False) -> bytes:
        """Read one fork, following catalog and extents-overflow records."""
        size = record.rlen if resource else record.dlen
        raw = self._complete_raw_extents(
            record.cnid,
            RESOURCE_FORK if resource else DATA_FORK,
            record.rext if resource else record.dext,
            size,
        )
        return self._read_raw_extents(raw, size)

    def iter_fork_chunks(self, record: FileRec, *, resource: bool = False,
                         chunk_size: int = 1 << 20):
        """Yield logical fork bytes without assembling the fork or partition in memory."""
        if chunk_size <= 0:
            raise HfsError("fork chunk size must be positive")
        for extent in self.fork_extents(record, resource=resource):
            remaining = extent.length
            offset = extent.image_offset - self.base
            while remaining:
                length = min(remaining, chunk_size)
                yield self._read_exact(offset, length)
                offset += length
                remaining -= length

    def copy_fork(self, record: FileRec, destination, *, resource: bool = False,
                  chunk_size: int = 1 << 20) -> int:
        """Stream one fork into a writable binary handle; return bytes written."""
        written = 0
        for chunk in self.iter_fork_chunks(
                record, resource=resource, chunk_size=chunk_size):
            destination.write(chunk)
            written += len(chunk)
        return written


# Clean-room storage preflight media bounds check (WA-4).
# Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
# (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
# product/InstallCore.swift, GPL-2.0-or-later):
#   - APM / HFS+ / bare-HFS volume bitmap extent check against logical st_size.
# Implemented independently against SheepStation's sheeplib/hfs.py and preflight.py.


def _validate_volume_bounds(fp, start: int, st_size: int, *,
                            allow_embed: bool, require_sig: bool) -> tuple[bool, str]:
    if start < 0 or start + 1536 > st_size:
        return False, f"volume header at 0x{start + 1024:x} extends past EOF ({st_size})"
    fp.seek(start + MDB_OFFSET)
    hdr = fp.read(HFS_BLOCK_SIZE)
    if len(hdr) < HFS_BLOCK_SIZE:
        return False, "short volume header read"
    sig = _u16(hdr, 0)
    if sig in HFSPLUS_SIGS:
        block_size = _u32(hdr, 40)
        total_blocks = _u32(hdr, 44)
        if block_size == 0 or block_size % HFS_BLOCK_SIZE != 0:
            return False, f"invalid HFS+ blockSize {block_size}"
        needed = start + total_blocks * block_size
        if needed > st_size:
            return False, f"HFS+ extent {needed} exceeds file size {st_size}"
        return True, "HFS+ volume bounds ok"
    if sig == MDB_SIG:
        dr_vbm_st = _u16(hdr, 14)
        dr_nm_al_blks = _u16(hdr, 18)
        dr_al_blk_siz = _u32(hdr, 20)
        dr_al_bl_st = _u16(hdr, 28)
        dr_embed_sig = _u16(hdr, 124)
        dr_embed_start = _u16(hdr, 126)
        if dr_al_blk_siz == 0 or dr_al_blk_siz % HFS_BLOCK_SIZE != 0:
            return False, f"invalid HFS drAlBlkSiz {dr_al_blk_siz}"
        al_start = start + dr_al_bl_st * HFS_BLOCK_SIZE
        if al_start > st_size:
            return False, f"HFS allocation start 0x{al_start:x} exceeds file size {st_size}"
        if dr_embed_sig in HFSPLUS_SIGS:
            if not allow_embed:
                return False, "nested HFS wrapper-in-wrapper is invalid"
            embed_off = al_start + dr_embed_start * dr_al_blk_siz
            if embed_off + 1536 > st_size:
                return False, f"embedded HFS+ header at 0x{embed_off + 1024:x} exceeds file size {st_size}"
            fp.seek(embed_off + MDB_OFFSET)
            ehdr = fp.read(HFS_BLOCK_SIZE)
            if len(ehdr) < HFS_BLOCK_SIZE:
                return False, "short embedded HFS+ header read"
            if _u16(ehdr, 0) == MDB_SIG:
                return False, "nested HFS wrapper-in-wrapper is invalid"
            return _validate_volume_bounds(fp, embed_off, st_size, allow_embed=False, require_sig=True)
        if dr_embed_sig == MDB_SIG:
            return False, "nested HFS wrapper-in-wrapper is invalid"
        vbm_off = start + dr_vbm_st * HFS_BLOCK_SIZE
        vbm_bytes = (dr_nm_al_blks + 7) // 8
        if vbm_off + vbm_bytes > st_size:
            return False, f"HFS volume bitmap 0x{vbm_off:x}+{vbm_bytes} exceeds file size {st_size}"
        fp.seek(vbm_off)
        vbm = fp.read(vbm_bytes)
        if len(vbm) != vbm_bytes:
            return False, "truncated HFS volume bitmap"
        used_blocks = 0
        for bit in range(dr_nm_al_blks - 1, -1, -1):
            if vbm[bit >> 3] & (0x80 >> (bit & 7)):
                used_blocks = bit + 1
                break
        needed = al_start + used_blocks * dr_al_blk_siz
        if needed > st_size:
            return False, f"HFS allocated extent {needed} exceeds file size {st_size}"
        return True, "HFS volume bounds ok"
    if require_sig:
        return False, f"unexpected volume signature 0x{sig:04x}"
    return True, "non-HFS image"


def validate_image_bounds(path: Path | str) -> tuple[bool, str]:
    """Verify APM/HFS+/bare-HFS volume extents fit inside logical st_size."""
    p = Path(path)
    try:
        st = p.stat()
    except OSError as exc:
        return False, f"cannot stat media: {exc}"
    if not stat.S_ISREG(st.st_mode):
        return False, f"media is not a regular file: {p}"
    st_size = st.st_size
    try:
        with p.open("rb") as fp:
            if st_size >= HFS_BLOCK_SIZE:
                fp.seek(st_size - HFS_BLOCK_SIZE)
                if fp.read(4) == b"koly":
                    return True, "UDIF dmg"
            if st_size < 1536:
                return False, f"image truncated ({st_size} bytes; need at least 1536)"
            fp.seek(0)
            sig0 = fp.read(2)
            if sig0 == b"ER":
                fp.seek(HFS_BLOCK_SIZE)
                entry1 = fp.read(HFS_BLOCK_SIZE)
                if len(entry1) < HFS_BLOCK_SIZE or entry1[:2] != b"PM":
                    return False, "invalid APM entry 1"
                map_count = _u32(entry1, 4)
                if map_count == 0 or map_count > 256:
                    return False, f"invalid APM pmMapBlkCnt {map_count}"
                for idx in range(1, min(map_count, 63) + 1):
                    entry_off = idx * HFS_BLOCK_SIZE
                    if entry_off + HFS_BLOCK_SIZE > st_size:
                        return False, f"truncated APM entry {idx}"
                    fp.seek(entry_off)
                    entry = fp.read(HFS_BLOCK_SIZE)
                    if len(entry) < HFS_BLOCK_SIZE or entry[:2] != b"PM":
                        return False, f"invalid APM entry {idx}"
                    ptype = entry[48:80].split(b"\x00", 1)[0].decode("ascii", "replace")
                    if ptype in ("Apple_HFS", "Apple_HFSX"):
                        part_start_blk = _u32(entry, 8)
                        part_blk_cnt = _u32(entry, 12)
                        start = part_start_blk * HFS_BLOCK_SIZE
                        part_bytes = part_blk_cnt * HFS_BLOCK_SIZE
                        if part_blk_cnt == 0 or start + part_bytes > st_size:
                            return False, (
                                f"APM {ptype} partition {idx} extent {start + part_bytes} "
                                f"exceeds file size {st_size}"
                            )
                        ok, detail = _validate_volume_bounds(
                            fp, start, st_size, allow_embed=True, require_sig=True
                        )
                        if not ok:
                            return False, f"APM partition {idx}: {detail}"
                return True, "APM bounds ok"
            return _validate_volume_bounds(fp, 0, st_size, allow_embed=True, require_sig=False)
    except OSError as exc:
        return False, f"cannot read media: {exc}"


# ---------------------------------------------------------------------------
# Resource Manager fork + System localization metadata ('itlc'/'fld#'/'nfd#'/'vers')


def parse_resource_fork(fork: bytes) -> dict[tuple[str, int], tuple[int, bytes]]:
    """(type, id) -> (attributes, body) for a Resource Manager fork. Bounds-checked, read-only."""
    def u(fmt: str, off: int, buf: bytes = fork):
        if off < 0:
            raise HfsError(f"negative resource fork offset {off}")
        try:
            return struct.unpack_from(fmt, buf, off)
        except struct.error as exc:
            raise HfsError(f"truncated resource fork at offset {off}") from exc

    if len(fork) < 16:
        raise HfsError("resource fork is empty or truncated")
    data_off, map_off, data_len, map_len = u(">IIII", 0)
    if data_off + data_len > len(fork) or map_off + map_len > len(fork) or map_len < 30:
        raise HfsError("resource fork header points outside the fork")
    rmap = fork[map_off:map_off + map_len]
    type_list_off, _name_list_off = u(">HH", 24, rmap)
    if type_list_off + 2 > len(rmap):
        raise HfsError("resource map type list extends past map")
    (n_types,) = u(">H", type_list_off, rmap)
    out: dict[tuple[str, int], tuple[int, bytes]] = {}
    for i in range((n_types + 1) & 0xFFFF):
        rtype, count, ref_off = u(">4sHH", type_list_off + 2 + 8 * i, rmap)
        for j in range(count + 1):
            rid, _name, attr_off = u(">hhI", type_list_off + ref_off + 12 * j, rmap)
            body_at = data_off + (attr_off & 0xFFFFFF)
            (length,) = u(">I", body_at)
            if body_at + 4 + length > data_off + data_len:
                raise HfsError(f"resource {rtype!r} {rid} runs past the data area")
            out[(rtype.decode("mac_roman"), rid)] = (
                attr_off >> 24,
                fork[body_at + 4:body_at + 4 + length],
            )
    return out


def parse_itlc_script(data: bytes) -> int:
    """Return itlcSystem script code from a System 'itlc' id=0 resource."""
    if len(data) < 2:
        raise HfsError("truncated 'itlc' resource")
    return _u16(data, 0)


def parse_fld_hash(data: bytes) -> dict[bytes, bytes]:
    """Decode System 'fld#' resource entries into {4-byte OSType: raw_name_bytes}."""
    out: dict[bytes, bytes] = {}
    off = 0
    while off + 8 <= len(data):
        ftype = data[off:off + 4]
        _ver, nlen = struct.unpack_from(">HH", data, off + 4)
        if off + 8 + nlen > len(data):
            raise HfsError("truncated 'fld#' entry")
        out.setdefault(ftype, data[off + 8:off + 8 + nlen])
        off += 8 + nlen
        if off & 1:
            off += 1
    return out


@dataclass(frozen=True)
class NfdEntry:
    folder_type: bytes
    location: bytes
    parent_type: bytes
    raw_name: bytes


def parse_nfd_hash(data: bytes) -> list[NfdEntry]:
    """Decode System 'nfd#' id=0 folder-table entries (count + 33-byte-header Pascal items)."""
    if len(data) < 2:
        raise HfsError("truncated 'nfd#' resource")
    count = _u16(data, 0)
    off = 2
    entries: list[NfdEntry] = []
    for _ in range(count):
        if off + 33 > len(data):
            raise HfsError("truncated 'nfd#' entry header")
        ftype = data[off + 4:off + 8]
        loc = data[off + 12:off + 16]
        parent_type = data[off + 16:off + 20]
        nlen = data[off + 32]
        if off + 33 + nlen > len(data):
            raise HfsError("truncated 'nfd#' entry name")
        raw_name = data[off + 33:off + 33 + nlen]
        entries.append(NfdEntry(
            folder_type=ftype,
            location=loc,
            parent_type=parent_type,
            raw_name=raw_name,
        ))
        off += 33 + nlen
        if off & 1:
            off += 1
    return entries


@dataclass(frozen=True)
class VersInfo:
    major: int
    minor: int
    bug: int
    stage: int
    non_rel_rev: int
    country_code: int
    short_version: str
    long_version: str


def _bcd_byte(val: int) -> int:
    hi, lo = (val >> 4) & 0xF, val & 0xF
    if hi <= 9 and lo <= 9:
        return hi * 10 + lo
    return val


def parse_vers_resource(data: bytes, *, script_code: int = 0) -> VersInfo:
    """Decode a classic Mac OS 'vers' resource (VersRec)."""
    if len(data) < 7:
        raise HfsError("truncated 'vers' resource")
    major = _bcd_byte(data[0])
    minor = (data[1] >> 4) & 0xF
    bug = data[1] & 0xF
    stage = data[2]
    non_rel_rev = data[3]
    country_code = _u16(data, 4)
    short_len = data[6]
    if 7 + short_len > len(data):
        raise HfsError("truncated 'vers' short version string")
    short_version = decode_hfs_name(data[7:7 + short_len], script_code)
    long_version = ""
    long_off = 7 + short_len
    if long_off < len(data):
        long_len = data[long_off]
        if long_off + 1 + long_len <= len(data):
            long_version = decode_hfs_name(
                data[long_off + 1:long_off + 1 + long_len], script_code
            )
    return VersInfo(
        major=major,
        minor=minor,
        bug=bug,
        stage=stage,
        non_rel_rev=non_rel_rev,
        country_code=country_code,
        short_version=short_version,
        long_version=long_version,
    )


@dataclass(frozen=True)
class ClassicFolderMap:
    script_code: int
    system_file: FileRec
    system_folder_cnid: int
    folder_names_raw: dict[bytes, bytes]
    folder_names: dict[bytes, str]
    nfd_entries: tuple[NfdEntry, ...]
    system_folder: FolderRec | None = None
    extensions_folder: FolderRec | None = None
    extensions_disabled_folder: FolderRec | None = None
    control_panels_folder: FolderRec | None = None
    preferences_folder: FolderRec | None = None
    utilities_folder: FolderRec | None = None


def _select_system_file(vol: HfsVolume) -> FileRec | None:
    candidates = vol.find_files(file_type=b"zsys", creator=b"MACS")
    if not candidates:
        return None
    if vol.blessed:
        blessed = [f for f in candidates if f.parent == vol.blessed]
        if len(blessed) == 1:
            return blessed[0]
        if len(blessed) > 1:
            raise HfsError("multiple 'zsys'/'MACS' System files in blessed System Folder")
    if len(candidates) == 1:
        return candidates[0]
    raise HfsError(f"ambiguous 'zsys'/'MACS' System files ({len(candidates)} found)")


def discover_classic_folders(vol: HfsVolume) -> ClassicFolderMap | None:
    """Resolve localized Mac OS 9 system/special folders via 'zsys'/'MACS' + 'itlc'/'fld#'/'nfd#'."""
    sys_file = _select_system_file(vol)
    if sys_file is None:
        return None
    _files, folders = vol.catalog_records()
    by_id = {f.dirid: f for f in folders}
    sys_folder_cnid = sys_file.parent
    sys_folder = by_id.get(sys_folder_cnid)

    script_code = 0
    raw_map: dict[bytes, bytes] = {}
    nfd_entries: list[NfdEntry] = []
    if sys_file.rlen > 0:
        rf = parse_resource_fork(vol.read_fork(sys_file, resource=True))
        if ("itlc", 0) in rf:
            script_code = parse_itlc_script(rf[("itlc", 0)][1])
        if ("nfd#", 0) in rf:
            nfd_entries = parse_nfd_hash(rf[("nfd#", 0)][1])
            for ent in nfd_entries:
                if ent.raw_name:
                    raw_map.setdefault(ent.folder_type, ent.raw_name)
        if ("fld#", 0) in rf:
            for ftype, raw_name in parse_fld_hash(rf[("fld#", 0)][1]).items():
                if raw_name:
                    raw_map.setdefault(ftype, raw_name)

    decoded_map = {
        ftype: decode_hfs_name(raw, script_code)
        for ftype, raw in raw_map.items()
    }

    def _find_child(parent_cnid: int, ftypes: tuple[bytes, ...]) -> FolderRec | None:
        children = [f for f in folders if f.parent == parent_cnid]
        for ft in ftypes:
            raw_target = raw_map.get(ft)
            if not raw_target:
                continue
            for ch in children:
                if ch.raw_name == raw_target:
                    return ch
            str_target = decoded_map.get(ft, "").lower()
            for ch in children:
                if decode_hfs_name(ch.raw_name, script_code).lower() == str_target:
                    return ch
        return None

    def _find_utilities() -> FolderRec | None:
        # 'nfd#' declares Utilities as 'uti\xc4' (under 'apps') or '\x9fti\xc4' (under 'root'),
        # and localized/synthetic trees may also use 'util' under root or System Folder.
        util_types = (b"\x9fti\xc4", b"uti\xc4", b"util")
        apps_folder = _find_child(2, (b"apps",))
        search_parents = [2]
        if apps_folder is not None:
            search_parents.append(apps_folder.dirid)
        search_parents.append(sys_folder_cnid)
        for pid in search_parents:
            found = _find_child(pid, util_types)
            if found is not None:
                return found
        # Fallback: match any folder on the volume whose raw name matches a declared Utilities type
        for ft in util_types:
            raw_target = raw_map.get(ft)
            if not raw_target:
                continue
            for f in folders:
                if f.raw_name == raw_target:
                    return f
        return None

    return ClassicFolderMap(
        script_code=script_code,
        system_file=sys_file,
        system_folder_cnid=sys_folder_cnid,
        folder_names_raw=raw_map,
        folder_names=decoded_map,
        nfd_entries=tuple(nfd_entries),
        system_folder=sys_folder,
        extensions_folder=_find_child(sys_folder_cnid, (b"extn",)),
        extensions_disabled_folder=_find_child(sys_folder_cnid, (b"extD",)),
        control_panels_folder=_find_child(sys_folder_cnid, (b"ctrl",)),
        preferences_folder=_find_child(sys_folder_cnid, (b"pref",)),
        utilities_folder=_find_utilities(),
    )


# ---------------------------------------------------------------------------
# WC-3a: Read-only host ATI 'vers' 1 + localized Extensions (Disabled) check


ATI_ACCEL_TYPE = b"INIT"
ATI_ACCEL_CREATOR = b"ATI "
ATI_ACCEL_FALLBACK_NAME = "ATI Graphics Accelerator"


@dataclass(frozen=True)
class AtiExtensionStatus:
    status: str        # "ok" | "disabled" | "missing" | "not_system_disk" | "unreadable"
    version: str | None = None
    vers: VersInfo | None = None
    location: str | None = None
    script_code: int = 0
    detail: str = ""


def _match_ati_accel_hfs(files: list[FileRec], folder_cnid: int) -> FileRec | None:
    in_folder = [f for f in files if f.parent == folder_cnid]
    for f in in_folder:
        if f.ftype == ATI_ACCEL_TYPE and f.creator == ATI_ACCEL_CREATOR:
            return f
    for f in in_folder:
        if f.ftype in (b"", b"\x00\x00\x00\x00") and f.name == ATI_ACCEL_FALLBACK_NAME:
            return f
    return None


def _check_ati_classic_hfs(vol: HfsVolume) -> AtiExtensionStatus | None:
    cmap = discover_classic_folders(vol)
    if cmap is None:
        return None
    if cmap.extensions_folder is None and cmap.extensions_disabled_folder is None:
        return None
    files, _ = vol.catalog_records()

    def _read_vers(rec: FileRec) -> VersInfo | None:
        if rec.rlen <= 0:
            return None
        try:
            rf = parse_resource_fork(vol.read_fork(rec, resource=True))
        except HfsError:
            return None
        if ("vers", 1) not in rf:
            return None
        try:
            return parse_vers_resource(rf[("vers", 1)][1], script_code=cmap.script_code)
        except HfsError:
            return None

    if cmap.extensions_folder is not None:
        rec = _match_ati_accel_hfs(files, cmap.extensions_folder.dirid)
        if rec is not None:
            vers = _read_vers(rec)
            loc = "/".join(vol.path_of(rec, script_code=cmap.script_code))
            ver_str = vers.short_version if vers else None
            return AtiExtensionStatus(
                status="ok",
                version=ver_str,
                vers=vers,
                location=loc,
                script_code=cmap.script_code,
                detail=f"ATI Graphics Accelerator {ver_str or '(no vers 1)'} active at {loc}",
            )

    if cmap.extensions_disabled_folder is not None:
        rec = _match_ati_accel_hfs(files, cmap.extensions_disabled_folder.dirid)
        if rec is not None:
            vers = _read_vers(rec)
            loc = "/".join(vol.path_of(rec, script_code=cmap.script_code))
            ver_str = vers.short_version if vers else None
            return AtiExtensionStatus(
                status="disabled",
                version=ver_str,
                vers=vers,
                location=loc,
                script_code=cmap.script_code,
                detail=f"ATI Graphics Accelerator {ver_str or '(no vers 1)'} disabled at {loc}",
            )

    ext_loc = (
        "/".join(vol.path_of(cmap.extensions_folder, script_code=cmap.script_code))
        if cmap.extensions_folder is not None
        else "/".join(vol.path_of(cmap.system_folder, script_code=cmap.script_code))
        if cmap.system_folder is not None
        else cmap.folder_names.get(b"extn") or "extn"
    )
    return AtiExtensionStatus(
        status="missing",
        location=ext_loc,
        script_code=cmap.script_code,
        detail=f"ATI Graphics Accelerator not found in {ext_loc}",
    )


def _load_diagnostics_module(name: str):
    existing = sys.modules.get(name)
    if existing is not None:
        return existing
    import importlib.util
    mod_path = Path(__file__).resolve().parent.parent / "diagnostics" / f"{name}.py"
    spec = importlib.util.spec_from_file_location(name, mod_path)
    if spec is None or spec.loader is None:
        raise ImportError(f"cannot load {mod_path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _check_ati_hfsplus(path: Path, part_start_blk: int, part_blk_cnt: int) -> AtiExtensionStatus | None:
    plus = _load_diagnostics_module("ns_hfs_disk_receipt")
    from . import hfsplus_rom

    reader = plus.Reader(path)
    try:
        vol = hfsplus_rom.RomVolume(reader, part_start_blk, part_blk_cnt)
        vh = reader.read(vol.base + 1024, 512, "HFS+ volume header")
        blessed_cnid = plus.be32(vh, 80)
        inv = vol.catalog_inventory()

        def _finder_tc(item: dict) -> tuple[bytes, bytes]:
            raw = item["recordSpan"].raw
            key_len = plus.be16(raw, 0)
            val_at = 2 + key_len + (key_len & 1)
            return raw[val_at + 48:val_at + 52], raw[val_at + 52:val_at + 56]

        sys_candidates = [
            it for it in inv
            if it["type"] == "file" and _finder_tc(it) == (b"zsys", b"MACS")
        ]
        if not sys_candidates:
            return None
        sys_item = None
        if blessed_cnid:
            blessed_sys = [it for it in sys_candidates if it["parentCNID"] == blessed_cnid]
            if len(blessed_sys) == 1:
                sys_item = blessed_sys[0]
        if sys_item is None:
            if len(sys_candidates) != 1:
                return None
            sys_item = sys_candidates[0]

        sys_folder_cnid = sys_item["parentCNID"]

        def _read_item_rsrc(item: dict) -> bytes:
            rf_meta = item.get("resourceFork")
            if not rf_meta or not rf_meta["size"]:
                return b""
            fork = plus.Fork(
                rf_meta["size"],
                rf_meta["totalBlocks"],
                [plus.Extent(s, c) for s, c in rf_meta["extents"]],
            )
            resolved = vol.resolve_fork(fork, item["cnid"], RESOURCE_FORK)
            return vol.read_fork(resolved, f"{item['name']} resource fork")

        script_code = 0
        raw_map: dict[bytes, bytes] = {}
        sys_rsrc = _read_item_rsrc(sys_item)
        if sys_rsrc:
            rf = parse_resource_fork(sys_rsrc)
            if ("itlc", 0) in rf:
                script_code = parse_itlc_script(rf[("itlc", 0)][1])
            if ("nfd#", 0) in rf:
                for ent in parse_nfd_hash(rf[("nfd#", 0)][1]):
                    if ent.raw_name:
                        raw_map.setdefault(ent.folder_type, ent.raw_name)
            if ("fld#", 0) in rf:
                for ftype, raw_name in parse_fld_hash(rf[("fld#", 0)][1]).items():
                    if raw_name:
                        raw_map.setdefault(ftype, raw_name)

        decoded_map = {
            ftype: decode_hfs_name(raw, script_code)
            for ftype, raw in raw_map.items()
        }

        sys_children = [
            it for it in inv if it["type"] == "folder" and it["parentCNID"] == sys_folder_cnid
        ]

        def _find_hfsplus_folder(ftype: bytes) -> dict | None:
            target = decoded_map.get(ftype)
            if not target:
                return None
            for ch in sys_children:
                if ch["name"] == target:
                    return ch
            low = target.lower()
            for ch in sys_children:
                if ch["name"].lower() == low:
                    return ch
            return None

        ext_folder = _find_hfsplus_folder(b"extn")
        ext_dis_folder = _find_hfsplus_folder(b"extD")
        if ext_folder is None and ext_dis_folder is None:
            return None

        def _find_ati_in(folder_item: dict) -> dict | None:
            children = [
                it for it in inv
                if it["type"] == "file" and it["parentCNID"] == folder_item["cnid"]
            ]
            for it in children:
                if _finder_tc(it) == (ATI_ACCEL_TYPE, ATI_ACCEL_CREATOR):
                    return it
            for it in children:
                ft, cr = _finder_tc(it)
                if ft in (b"", b"\x00\x00\x00\x00") and it["name"] == ATI_ACCEL_FALLBACK_NAME:
                    return it
            return None

        def _read_ati_vers(item: dict) -> VersInfo | None:
            raw_rsrc = _read_item_rsrc(item)
            if not raw_rsrc:
                return None
            try:
                rf = parse_resource_fork(raw_rsrc)
            except HfsError:
                return None
            if ("vers", 1) not in rf:
                return None
            try:
                return parse_vers_resource(rf[("vers", 1)][1], script_code=script_code)
            except HfsError:
                return None

        if ext_folder is not None:
            ati_item = _find_ati_in(ext_folder)
            if ati_item is not None:
                vers = _read_ati_vers(ati_item)
                loc = ati_item["path"].lstrip("/")
                ver_str = vers.short_version if vers else None
                return AtiExtensionStatus(
                    status="ok",
                    version=ver_str,
                    vers=vers,
                    location=loc,
                    script_code=script_code,
                    detail=f"ATI Graphics Accelerator {ver_str or '(no vers 1)'} active at {loc}",
                )

        if ext_dis_folder is not None:
            ati_item = _find_ati_in(ext_dis_folder)
            if ati_item is not None:
                vers = _read_ati_vers(ati_item)
                loc = ati_item["path"].lstrip("/")
                ver_str = vers.short_version if vers else None
                return AtiExtensionStatus(
                    status="disabled",
                    version=ver_str,
                    vers=vers,
                    location=loc,
                    script_code=script_code,
                    detail=f"ATI Graphics Accelerator {ver_str or '(no vers 1)'} disabled at {loc}",
                )

        sys_folder_item = next(
            (it for it in inv if it["type"] == "folder" and it["cnid"] == sys_folder_cnid),
            None,
        )
        ext_loc = (
            ext_folder["path"].lstrip("/")
            if ext_folder is not None
            else (
                f"{sys_folder_item['path'].lstrip('/')}/{decoded_map[b'extn']}"
                if sys_folder_item is not None and b"extn" in decoded_map
                else decoded_map.get(b"extn") or "extn"
            )
        )
        return AtiExtensionStatus(
            status="missing",
            location=ext_loc,
            script_code=script_code,
            detail=f"ATI Graphics Accelerator not found in {ext_loc}",
        )
    except (plus.ReceiptError, HfsError, OSError):
        return None
    finally:
        reader.close()


def check_ati_extension_status(path: Path | str) -> AtiExtensionStatus:
    """Read-only host check for ATI Graphics Accelerator ('vers' 1) in Extensions vs Disabled."""
    p = Path(path)
    ok, detail = validate_image_bounds(p)
    if not ok:
        return AtiExtensionStatus(status="unreadable", detail=detail)
    if detail == "UDIF dmg":
        return AtiExtensionStatus(status="not_system_disk", detail="UDIF dmg")

    try:
        st_size = p.stat().st_size
        with p.open("rb") as fp:
            if st_size < 1536:
                return AtiExtensionStatus(status="not_system_disk", detail="too small for HFS volume")
            fp.seek(0)
            sig0 = fp.read(2)
            partitions: list[tuple[int, int]] = []
            if sig0 == b"ER":
                fp.seek(HFS_BLOCK_SIZE)
                entry1 = fp.read(HFS_BLOCK_SIZE)
                map_count = _u32(entry1, 4)
                for idx in range(1, min(map_count, 63) + 1):
                    fp.seek(idx * HFS_BLOCK_SIZE)
                    entry = fp.read(HFS_BLOCK_SIZE)
                    ptype = entry[48:80].split(b"\x00", 1)[0].decode("ascii", "replace")
                    if ptype in ("Apple_HFS", "Apple_HFSX"):
                        partitions.append((_u32(entry, 8), _u32(entry, 12)))
            else:
                partitions.append((0, st_size // HFS_BLOCK_SIZE))

            for part_start_blk, part_blk_cnt in partitions:
                start = part_start_blk * HFS_BLOCK_SIZE
                part_size = part_blk_cnt * HFS_BLOCK_SIZE
                fp.seek(start + MDB_OFFSET)
                hdr = fp.read(HFS_BLOCK_SIZE)
                if len(hdr) < HFS_BLOCK_SIZE:
                    continue
                sig = _u16(hdr, 0)
                if sig in HFSPLUS_SIGS or (sig == MDB_SIG and _u16(hdr, 124) in HFSPLUS_SIGS):
                    res = _check_ati_hfsplus(p, part_start_blk, part_blk_cnt)
                    if res is not None:
                        return res
                elif sig == MDB_SIG:
                    try:
                        vol = HfsVolume(fp, base=start, size=part_size)
                        res = _check_ati_classic_hfs(vol)
                        if res is not None:
                            return res
                    except HfsError:
                        continue
            return AtiExtensionStatus(status="not_system_disk", detail="no OS 9 system volume found")
    except OSError as exc:
        return AtiExtensionStatus(status="unreadable", detail=str(exc))
