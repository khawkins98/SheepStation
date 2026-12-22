"""Build a pre-formatted Mac OS 9.2.2 system disk from the user's own installer ISO (#2640).

A blank system disk gets no Initialize prompt from Mac OS 9.2.2: the user must find Drive Setup
on the CD and initialize the `<not initialized>` drive by hand (#2647). This module writes the disk that Drive Setup 2.0.7
would have written instead, so the installer sees a ready volume and the installed disk boots.

Policy (#2527): this file contains NO Apple bytes, and neither do its tests. Every Apple-authored
byte in the output is read at run time from the user's universal 9.2.2 installer, through the
same read-only classic-HFS reader (``hfs.HfsVolume``) that ROM extraction uses:

  Drive Setup resource fork (ISO ``:Utilities:Drive Setup``)
      ptDR 129 (ATAPatchChainDriver)  -> partition 2, Apple_Driver_ATA (DDM type 0x0701)
      MDVR 200 (ATADriver)            -> partition 3, Apple_Driver_ATA (DDM type 0xF8FF);
                                         header byte 24 = 0x44, the value Drive Setup stamps
      pDES 1001/1000, ptch 1025/1024  -> partition 5, Apple_Patches (table written here)
  System resource fork (``:System Folder:System``)
      boot 1                          -> HFS wrapper boot blocks
      boot 22460, KCHR 0, itlb 0, itlc 0, vers 1 -> the wrapper's System file resource fork
  Mac OS ROM resource fork (``:System Folder:Mac OS ROM``)
      vers 2                          -> the wrapper's System file resource fork

Only their SHA-256 digests and sizes are stored here (``PINNED``). An ISO whose resources do not
match is refused with the failing resource named: the layout below was measured for these exact
drivers, and an unmeasured driver set must not be written to a user's disk silently.

Everything else is our code: the driver descriptor map, the partition map, the patch table, the
HFS wrapper (MDB, B-trees, catalog) and its geometry. The embedded HFS+ volume is made by macOS's
own ``newfs_hfs`` (a system built-in; no Homebrew), then normalised to what Mac OS 9 writes.

Evidence: prototype and its byte comparison against a Drive Setup disk, plus an install and an
ISO-free boot (n=1, 4 GiB), in /Users/Shared/macemu/dumps/pf-from-iso-20261026/ (#2640).

Not established here: whether every size this module accepts installs and boots (the boot was
measured at 4 GiB; the geometry rule fits Drive Setup's 2 GiB and 4 GiB wrappers byte for byte,
other sizes are extrapolated), and Drive Setup's exact slack bytes after each driver (Drive Setup
leaves uninitialised buffer there; we write zeros and compute pmBootCksum over what we wrote).
"""
from __future__ import annotations

import hashlib
import os
import re
import struct
import subprocess
import sys
import unicodedata
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

_CORE_DIR = str(Path(__file__).resolve().parents[1] / "core")
if _CORE_DIR not in sys.path:
    sys.path.insert(0, _CORE_DIR)

import apm
from . import hfs

BS = 512

# Every value below that describes Drive Setup's layout was MEASURED on Drive Setup 2.0.7 disks
# (the #2640 CTRL disk at 4 GiB; Drive Setup-initialised 2 GiB disks in /Users/Shared/macemu),
# not copied from Apple code.
PART_START = 1216            # partition 6 (Apple_HFS) first sector, both sizes
EXTRA_SECTORS = 17           # trailing Apple_Free "Extra"
WR_ALBLST = 24               # wrapper drAlBlSt (sectors)
EMBED_START = 5              # wrapper allocation block where the embedded HFS+ starts
SYSTEM_BLOCK = 4             # wrapper allocation block holding the System resource fork
# Largest wrapper allocation-block count Drive Setup's choice is consistent with. Its 2 GiB
# wrapper uses 65,516 blocks of 32 KiB; at 4 GiB a 64 KiB block would give 65,526 blocks, yet it
# chose 68 KiB (61,671 blocks). Any limit in 65,516..65,525 reproduces both; the exact constant
# Drive Setup uses is SUSPECTED, which only matters for sizes where the two would differ.
MAX_WRAPPER_BLOCKS = 65516
WRAPPER_BLOCK_UNIT = 4096    # wrapper block sizes are multiples of the HFS+ block size (both measured)

MIN_BYTES = 2 * 1024 ** 3
MAX_BYTES = 32 * 1024 ** 3
SIZE_GRANULE = 1024 ** 2

MAX_FORK_BYTES = 64 * 1024 * 1024
VOLUME_NAME = "Macintosh HD"
VOLUME_NAME_MAX = 27         # HFS MDB drVN / HFS+ wrapper name limit, in Mac Roman bytes


def volume_name_for(mac_name: str | None) -> str:
    """The Mac OS volume name for a Mac the user called ``mac_name`` (#2653).

    Classic HFS stores the name as at most 27 Mac Roman bytes and uses ``:`` as its path
    separator; a name breaking either rule makes an unreadable or unaddressable volume. ``/`` is
    legal in HFS but is the separator newfs_hfs and the host see, so it is treated like ``:``.
    Rules, in order: a separator between words (``Test: Mac``) is dropped, a bare one
    (``10:30``) becomes ``-``; control characters become spaces; a character Mac Roman cannot
    encode is replaced by the encodable letters of its compatibility decomposition (``ź`` -> ``z``;
    ``Ł``, CJK and emoji have none and are dropped); whitespace collapses; the result is cut to
    27 bytes (Mac Roman is one byte per character) and trimmed. An empty result -- or no name --
    is ``Macintosh HD``, the pre-#2653 name. Two Macs may get the same volume name; each disk
    is its own device, so that is harmless.
    """
    mac_name = _separators_to_dash(mac_name or "", ":/")
    out = []
    for ch in unicodedata.normalize("NFC", mac_name):
        if unicodedata.category(ch)[0] == "C" or ch.isspace():
            out.append(" ")
        elif _mac_roman(ch):
            out.append(ch)
        else:
            out.extend(c for c in unicodedata.normalize("NFKD", ch)
                       if unicodedata.category(c)[0] not in "CM" and _mac_roman(c))
    name = " ".join("".join(out).split())[:VOLUME_NAME_MAX].strip()
    return name or VOLUME_NAME


def _separators_to_dash(name: str, separators: str) -> str:
    """Drop a separator that has whitespace beside it; turn a bare one into ``-``.

    Same rule as SheepStation's ``system_disk_file_name_for`` (vm.rs), so "Ken's Test: Mac 9"
    names both the volume and the file "Ken's Test Mac 9" rather than "Ken's Test- Mac 9".
    """
    pattern = "[" + re.escape(separators) + "]"
    name = re.sub(r"\s+" + pattern + r"\s*|" + pattern + r"\s+", " ", name)
    return re.sub(pattern, "-", name)


def _mac_roman(ch: str) -> bool:
    try:
        ch.encode("mac_roman")
    except UnicodeEncodeError:
        return False
    return True

# (source file, resource type, resource id) -> (size, sha256) on the universal Mac OS 9.2.2 ISO
# (607,023,104 bytes, md5 2cfb856b1678336493301bec0a0ecdfa). Digests only; never the bytes.
PINNED: dict[tuple[str, str, int], tuple[int, str]] = {
    ("drive-setup", "ptDR", 129): (10490, "f73de774c3d6a3f095f82bfb73b425c860ad598ff201ce1eb188dbce8446a8aa"),
    ("drive-setup", "MDVR", 200): (17052, "f0155183c595a231ad71cb1297e7d5b491ea4ae1e0db4ab4c10438b33ffcf581"),
    ("drive-setup", "pDES", 1001): (82, "40bdd0702806329d5730c517ac693db03b6c07b083de19b25144bb6b08442503"),
    ("drive-setup", "pDES", 1000): (82, "b3bfae3cf6b2ccf1a7edf9233f30b55a938a50b1cc74413b321f490800e2626f"),
    ("drive-setup", "ptch", 1025): (5946, "29679ba76351efef28d1108cd52437db354a9993af2b1219862b2af5aa9d3ccf"),
    ("drive-setup", "ptch", 1024): (4258, "8b21371bd5b9a9218a72d7346b5e58f70906ea5740ae291c97ec3d560a49dc1f"),
    ("system", "boot", 1): (1024, "6d03359c5438ac9306c619938704755c073a7bf0c2195716a74d48ac3ddb57ad"),
    ("system", "vers", 1): (60, "29d70e28d67cce51eac9347c63e6dd0c7ff2d2e433bd7317181d75290a293d22"),
    ("system", "itlc", 0): (48, "94ae00fbdde8a341f18ac9fa4e08a6b64a081a97b73893f5bc3f249184273db0"),
    ("system", "itlb", 0): (50, "e076c676e5dd9d648005f7212bf3db44e01354cf4e92a566dcaddc789d81ce14"),
    ("system", "KCHR", 0): (1422, "751132a9384b15dfc22a2303168247cd9517af6d66b8884358c4644aff09965a"),
    ("system", "boot", 22460): (16568, "1356803dd91e0035e2ef1157ba7134057ffe50174db3151fb0e2d4b8b748bcb2"),
    ("rom", "vers", 2): (34, "1cb0f1198f488dc05daef5de726359710331d7ad23a8664afccb38973ba63d78"),
}
# Clean-room localized Mac OS 9 CD metadata discovery (WB-6).
# Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
# (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
# GPL-2.0-or-later):
#   - product/InstallCore.swift (ClassicFolders 'zsys'/'MACS', 'itlc', 'fld#',
#     'nfd#' localized folder resolution instead of English path literals)
#   - product/SelfTest.swift (Japanese 'itlc' script 1 / 'fld#' / 'nfd#' contract)
# Implemented independently while preserving #2640 PINNED SHA-256 verification.

# Fallback English catalog paths retained only for legacy synthetic test fixtures
# whose file type/creator fields are zeroed. Real/localized CDs resolve via Finder metadata.
SOURCES = {
    ("Utilities", "Drive Setup"): "drive-setup",
    ("System Folder", "System"): "system",
    ("System Folder", "Mac OS ROM"): "rom",
}
SOURCE_LABEL = {"drive-setup": "Drive Setup", "system": "System", "rom": "Mac OS ROM"}
REQUIRED_PIECE_KEYS = tuple(PINNED.keys())


class PreformatError(RuntimeError):
    """The disk cannot be pre-formatted; the caller falls back to a blank disk."""


# ---------------------------------------------------------------- resource forks (our code)
def parse_resource_fork(fork: bytes) -> dict[tuple[str, int], tuple[int, bytes]]:
    """(type, id) -> (attributes, body) for a Resource Manager fork. Bounds-checked, read-only."""
    try:
        return hfs.parse_resource_fork(fork)
    except hfs.HfsError as exc:
        raise PreformatError(str(exc)) from exc


# Attributes Mac OS gave the wrapper System fork's resources (measured on the #2640 CTRL disk).
STUB_ATTRS = {("vers", 1): 0xE0, ("vers", 2): 0x20, ("itlc", 0): 0x60, ("itlb", 0): 0x60,
              ("KCHR", 0): 0x60, ("boot", 2): 0x50, ("free", 0): 0x00}


def build_resource_fork(items: list[tuple[str, int, bytes]]) -> bytes:
    """Resource fork in the Resource Manager's layout: 256-byte header, data, then map.

    Types keep their first-seen order; names are omitted and the in-memory handle fields are 0.
    That is the shape the prototype wrote and the installer accepted (#2640 arm I1).
    """
    data = bytearray()
    offsets = []
    for _t, _i, body in items:
        offsets.append(len(data))
        data += struct.pack(">I", len(body)) + body
    types: list[str] = []
    for t, _i, _b in items:
        if t not in types:
            types.append(t)
    per_type = {t: [k for k, it in enumerate(items) if it[0] == t] for t in types}
    type_list = bytearray(struct.pack(">H", len(types) - 1))
    ref_at = 2 + 8 * len(types)
    for t in types:
        type_list += struct.pack(">4sHH", t.encode("mac_roman"), len(per_type[t]) - 1, ref_at)
        ref_at += 12 * len(per_type[t])
    refs = bytearray()
    for t in types:
        for k in per_type[t]:
            _, rid, _ = items[k]
            refs += struct.pack(">hhI", rid, -1, (STUB_ATTRS.get((t, rid), 0) << 24) | offsets[k]) + bytes(4)
    type_list_off = 28
    name_list_off = type_list_off + len(type_list) + len(refs)
    rmap = bytearray(16 + 4 + 2) + struct.pack(">HHH", 0, type_list_off, name_list_off) + type_list + refs
    header = struct.pack(">IIII", 256, 256 + len(data), len(data), len(rmap))
    rmap[:16] = header
    return header + bytes(240) + bytes(data) + bytes(rmap)


# ---------------------------------------------------------------- reading the user's ISO
@dataclass(frozen=True)
class IsoPieces:
    patch_chain: bytes
    ata_driver: bytes
    patch_descriptors: tuple[bytes, bytes]      # pDES 1001 (mesh), 1000 (ruby)
    patches: tuple[bytes, bytes]                # ptch 1025, 1024
    boot_blocks: bytes
    system_fork: bytes


def _validate_structural_piece(source: str, rtype: str, rid: int, body: bytes) -> None:
    """Validate explicit structural signatures for localized non-pinned installer resources."""
    label = f"{SOURCE_LABEL[source]} '{rtype}' {rid}"
    if (source, rtype, rid) == ("system", "boot", 1):
        if len(body) != 1024 or body[:2] != b"LK":
            raise PreformatError(f"{label} failed 'LK' 1024-byte boot-block signature")
    elif (source, rtype, rid) == ("system", "boot", 22460):
        if not 0 < len(body) <= 32768:
            raise PreformatError(f"{label} has invalid boot-code size ({len(body)})")
    elif (source, rtype, rid) == ("system", "itlc", 0):
        if len(body) < 48:
            raise PreformatError(f"{label} is shorter than 48 bytes ({len(body)})")
    elif (source, rtype, rid) == ("system", "itlb", 0):
        if len(body) < 50:
            raise PreformatError(f"{label} is shorter than 50 bytes ({len(body)})")
    elif (source, rtype, rid) == ("system", "KCHR", 0):
        if len(body) < 260:
            raise PreformatError(f"{label} is shorter than 260 bytes ({len(body)})")
    elif rtype == "vers":
        try:
            hfs.parse_vers_resource(body)
        except hfs.HfsError as exc:
            raise PreformatError(f"{label} is malformed: {exc}") from exc
    elif (source, rtype, rid) == ("drive-setup", "ptDR", 129):
        if not (28 <= len(body) <= 21 * BS and body[:2] == b"\x60\x00"):
            raise PreformatError(f"{label} failed 68k driver signature/size check")
    elif (source, rtype, rid) == ("drive-setup", "MDVR", 200):
        if not (28 <= len(body) <= 34 * BS and body[:2] == b"\x60\x00"):
            raise PreformatError(f"{label} failed 68k driver signature/size check")
    elif (source, rtype, rid) == ("drive-setup", "pDES", 1000):
        if len(body) != 82 or body[:4] != b"ruby":
            raise PreformatError(f"{label} failed 'ruby' 82-byte descriptor signature")
    elif (source, rtype, rid) == ("drive-setup", "pDES", 1001):
        if len(body) != 82 or body[:4] != b"mesh":
            raise PreformatError(f"{label} failed 'mesh' 82-byte descriptor signature")
    elif source == "drive-setup" and rtype == "ptch":
        if len(body) < 12 or body[6:10] != b"ptch":
            raise PreformatError(f"{label} failed 'ptch' header signature")


def _discover_iso_sources(volume: hfs.HfsVolume) -> tuple[dict[str, hfs.FileRec], dict[str, dict]]:
    """Locate System, Mac OS ROM, and Drive Setup via Finder/'fld#'/'nfd#' metadata."""
    files, _ = volume.catalog_records()
    selected: dict[str, hfs.FileRec] = {}
    forks: dict[str, dict] = {}

    def _read_rsrc(rec: hfs.FileRec, label: str) -> dict:
        if not 0 < rec.rlen <= MAX_FORK_BYTES:
            raise PreformatError(f"{label} has no usable resource fork")
        return parse_resource_fork(volume.read_fork(rec, resource=True))

    cmap = hfs.discover_classic_folders(volume)
    if cmap is not None:
        selected["system"] = cmap.system_file
        forks["system"] = _read_rsrc(cmap.system_file, "System")

    # Mac OS ROM via 'tbxi'/'chrp' inside the resolved/blessed System Folder.
    rom_cands = volume.find_files(file_type=b"tbxi", creator=b"chrp")
    if rom_cands:
        target_parent = (
            selected["system"].parent if "system" in selected
            else volume.blessed if volume.blessed
            else None
        )
        if target_parent is not None:
            in_sys = [r for r in rom_cands if r.parent == target_parent]
            if in_sys:
                rom_cands = in_sys
        if len(rom_cands) > 1:
            raise PreformatError("the installer has two System Folder:Mac OS ROM files")
        selected["rom"] = rom_cands[0]
        forks["rom"] = _read_rsrc(rom_cands[0], "Mac OS ROM")

    # Drive Setup via 'APPL'/'drst', or 'APPL' inside localized Utilities carrying 'ptDR'+'MDVR'.
    ds_cands = volume.find_files(file_type=b"APPL", creator=b"drst")
    if len(ds_cands) > 1 and cmap is not None and cmap.utilities_folder is not None:
        in_util = [r for r in ds_cands if r.parent == cmap.utilities_folder.dirid]
        if in_util:
            ds_cands = in_util
    if len(ds_cands) > 1:
        raise PreformatError("the installer has two Utilities:Drive Setup files")
    if len(ds_cands) == 1:
        selected["drive-setup"] = ds_cands[0]
        forks["drive-setup"] = _read_rsrc(ds_cands[0], "Drive Setup")
    elif cmap is not None and cmap.utilities_folder is not None:
        for rec in files:
            if rec.parent != cmap.utilities_folder.dirid or rec.ftype != b"APPL" or rec.rlen <= 0:
                continue
            rf = parse_resource_fork(volume.read_fork(rec, resource=True))
            if ("ptDR", 129) in rf and ("MDVR", 200) in rf:
                if "drive-setup" in forks:
                    raise PreformatError("the installer has two Utilities:Drive Setup files")
                selected["drive-setup"] = rec
                forks["drive-setup"] = rf

    # Compatibility fallback for legacy synthetic fixtures without Finder type/creator metadata.
    fallback_found: set[str] = set()
    for rec in files:
        key = volume.path_of(rec)
        src = SOURCES.get(key)
        if src and (src not in forks or src in fallback_found):
            if src in fallback_found:
                raise PreformatError(f"the installer has two {':'.join(key)} files")
            fallback_found.add(src)
            selected[src] = rec
            forks[src] = _read_rsrc(rec, ":".join(key))

    return selected, forks


def read_iso(iso: Path, pins: dict | None = PINNED, *,
             allow_localized_unpinned: bool = False) -> IsoPieces:
    """Read and verify the pieces from the installer. Refuses a mismatch with a named reason."""
    if pins is None and not allow_localized_unpinned:
        raise PreformatError("PINNED verification table is required unless allow_localized_unpinned=True")
    iso = Path(iso)
    try:
        fh = iso.open("rb")
    except OSError as exc:
        raise PreformatError(f"cannot open the installer: {exc}") from exc
    with fh:
        head = fh.read(64 * BS)
        try:
            _, parts = apm.parse(head)
        except ValueError as exc:
            raise PreformatError(f"the installer has no Apple partition map: {exc}") from exc
        hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
        if len(hfs_parts) != 1:
            raise PreformatError(f"the installer must have one Apple_HFS partition, found {len(hfs_parts)}")
        try:
            volume = hfs.HfsVolume(fh, base=hfs_parts[0].start * BS, size=hfs_parts[0].count * BS)
            _selected, forks = _discover_iso_sources(volume)
        except hfs.HfsError as exc:
            raise PreformatError(f"cannot read the installer volume: {exc}") from exc
    missing = [SOURCE_LABEL[s] for s in SOURCE_LABEL if s not in forks]
    if missing:
        raise PreformatError(f"the installer has no {', '.join(missing)} where 9.2.2 keeps it")

    pin_map = pins or {}

    def res(source, rtype, rid):
        found = forks[source].get((rtype, rid))
        label = f"{SOURCE_LABEL[source]} '{rtype}' {rid}"
        if found is None:
            raise PreformatError(f"{label} is missing; this is not the supported 9.2.2 universal installer")
        body = found[1]
        if (source, rtype, rid) in pin_map:
            size, digest = pin_map[(source, rtype, rid)]
            if len(body) != size or hashlib.sha256(body).hexdigest() != digest:
                raise PreformatError(f"{label} does not match the supported 9.2.2 universal installer "
                                     f"({len(body)} bytes, sha256 {hashlib.sha256(body).hexdigest()[:12]}...)")
        elif allow_localized_unpinned:
            _validate_structural_piece(source, rtype, rid, body)
        else:
            raise PreformatError(f"{label} is not covered by verified SHA-256 pins")
        return body

    keys_to_read = REQUIRED_PIECE_KEYS if allow_localized_unpinned else tuple(pin_map.keys())
    # Read every pinned/validated resource first so a mismatch anywhere refuses before any write.
    got = {key: res(*key) for key in keys_to_read}
    stub = build_resource_fork([
        ("vers", 1, got[("system", "vers", 1)]), ("vers", 2, got[("rom", "vers", 2)]),
        ("itlc", 0, got[("system", "itlc", 0)]), ("itlb", 0, got[("system", "itlb", 0)]),
        ("KCHR", 0, got[("system", "KCHR", 0)]),
        # Mac OS installs the System's boot 22460 into the wrapper as boot 2 (measured).
        ("boot", 2, got[("system", "boot", 22460)]),
        ("free", 0, bytes(4096)),
    ])
    return IsoPieces(
        patch_chain=got[("drive-setup", "ptDR", 129)],
        ata_driver=got[("drive-setup", "MDVR", 200)],
        patch_descriptors=(got[("drive-setup", "pDES", 1001)], got[("drive-setup", "pDES", 1000)]),
        patches=(got[("drive-setup", "ptch", 1025)], got[("drive-setup", "ptch", 1024)]),
        boot_blocks=got[("system", "boot", 1)],
        system_fork=stub,
    )


# ---------------------------------------------------------------- geometry
@dataclass(frozen=True)
class Geometry:
    total_sectors: int
    part_start: int
    part_sectors: int
    alloc_bytes: int          # wrapper drAlBlkSiz
    alloc_blocks: int         # wrapper drNmAlBlks
    embed_start: int          # wrapper block of the embedded HFS+
    embed_blocks: int         # wrapper blocks covered by the embedded HFS+

    @property
    def embedded_first_sector(self) -> int:
        return self.part_start + WR_ALBLST + self.embed_start * (self.alloc_bytes // BS)

    @property
    def embedded_sectors(self) -> int:
        return self.embed_blocks * (self.alloc_bytes // BS)


def geometry(size_bytes: int) -> Geometry:
    """Drive Setup's wrapper geometry for a disk of ``size_bytes``.

    Rule (fits both measured Drive Setup disks exactly: 2 GiB -> 32,768 x 65,516 and
    4 GiB -> 69,632 x 61,671): the smallest multiple of 4 KiB whose block count over the
    partition (less drAlBlSt and the alternate MDB) stays within ``MAX_WRAPPER_BLOCKS``.
    Sizes are 2..32 GiB in whole MiB: below 2 GiB the System fork no longer fits in one wrapper
    block of this layout. 32 GiB is the largest size installed onto and booted (#2646: 2, 4, 8,
    16 and 32 GiB); Drive Setup's own wrapper at sizes above 4 GiB was not measured, so above
    4 GiB this rule is ours, checked by fsck_hfs and by Mac OS installing onto and booting it.
    """
    if size_bytes % SIZE_GRANULE or not MIN_BYTES <= size_bytes <= MAX_BYTES:
        raise PreformatError("a pre-formatted system disk must be 2..32 GiB in whole MiB")
    total = size_bytes // BS
    part = total - PART_START - EXTRA_SECTORS
    usable = part - WR_ALBLST - 2
    unit = WRAPPER_BLOCK_UNIT // BS
    sectors = unit
    while usable // sectors > MAX_WRAPPER_BLOCKS:
        sectors += unit
    count = usable // sectors
    return Geometry(total, PART_START, part, sectors * BS, count, EMBED_START, count - EMBED_START)


# ---------------------------------------------------------------- HFS wrapper (our code)
def _btree_header(node_size, total_nodes, max_key, leaf_records, clump):
    node = bytearray(node_size)
    struct.pack_into(">IIbBHH", node, 0, 0, 0, 1, 0, 3, 0)
    used = 1 if leaf_records else 0
    struct.pack_into(">HIIIIHHII", node, 14, used, used, leaf_records, used, used,
                     node_size, max_key, total_nodes, total_nodes - (2 if leaf_records else 1))
    struct.pack_into(">HI", node, 14 + 30, 0, clump)
    map_at = 14 + 106 + 128
    node[map_at] = 0xC0 if leaf_records else 0x80
    for i, off in enumerate((14, 14 + 106, map_at, node_size - 8)):
        struct.pack_into(">H", node, node_size - 2 * (i + 1), off)
    return bytes(node)


def _leaf(node_size, records):
    node = bytearray(node_size)
    struct.pack_into(">IIbBHH", node, 0, 0, 0, -1, 1, len(records), 0)
    off = 14
    offs = []
    for r in records:
        offs.append(off)
        node[off:off + len(r)] = r
        off += len(r)
    offs.append(off)
    if off > node_size - 2 * len(offs):
        raise PreformatError("wrapper catalog leaf overflow")
    for i, v in enumerate(offs):
        struct.pack_into(">H", node, node_size - 2 * (i + 1), v)
    return bytes(node)


def _cat_key(parent, name, pad_odd=False):
    length = 6 + len(name)
    if pad_odd and length % 2 == 0:
        length += 1
    key = bytes([length]) + struct.pack(">BI", 0, parent) + bytes([len(name)]) + name
    key = key.ljust(1 + length, b"\0")
    return key + (b"\0" if len(key) % 2 else b"")


def wrapper_sectors(name: bytes, geo: Geometry, created: int, fork: bytes,
                    boot_blocks: bytes) -> dict[int, bytes]:
    """Partition-relative sector -> bytes for the HFS wrapper, laid out as Drive Setup's.

    Files: Finder (empty, CNID 19) and System (CNID 20, its resource fork at wrapper block 4).
    Drive Setup's Desktop DB/DF and ReadMe are omitted; the installer accepted that (arm I1).
    """
    ab, count, es = geo.alloc_bytes, geo.alloc_blocks, geo.embed_start
    if len(fork) > ab:
        raise PreformatError("the wrapper System fork does not fit one allocation block")
    out = {0: boot_blocks}
    mdb = bytearray(BS)
    struct.pack_into(">2sIIHHHHHIIHIH", mdb, 0, b"BD", created, created, 0x8200, 2, 3, 0, count,
                     ab, ab, WR_ALBLST, 21, count - (2 + geo.embed_blocks + 1))
    mdb[0x24] = len(name)
    mdb[0x25:0x25 + len(name)] = name
    struct.pack_into(">IHIIIHII", mdb, 0x40, 0, 0, 0, ab, ab, 0, 2, 0)
    struct.pack_into(">I", mdb, 0x5C, 2)
    struct.pack_into(">2sHH", mdb, 0x7C, b"H+", es, geo.embed_blocks)
    struct.pack_into(">I6H", mdb, 0x82, ab, 0, 1, 0, 0, 0, 0)
    struct.pack_into(">I6H", mdb, 0x92, ab, 1, 1, 0, 0, 0, 0)
    out[2] = bytes(mdb)
    out[geo.part_sectors - 2] = bytes(mdb)
    bitmap = bytearray(-(-count // (8 * BS)) * BS)
    if 3 + len(bitmap) // BS > WR_ALBLST:
        raise PreformatError("wrapper bitmap would overlap the allocation area")
    for b in [0, 1, SYSTEM_BLOCK, *range(es, es + geo.embed_blocks)]:
        bitmap[b >> 3] |= 0x80 >> (b & 7)
    for i in range(0, len(bitmap), BS):
        out[3 + i // BS] = bytes(bitmap[i:i + BS])
    nodes = ab // BS
    bad = struct.pack(">BBIH", 7, 0, 5, 0) + struct.pack(">6H", es, geo.embed_blocks, 0, 0, 0, 0)
    out[WR_ALBLST] = _btree_header(BS, nodes, 7, 1, ab) + _leaf(BS, [bad])
    root = bytearray(70)
    struct.pack_into(">BBHHIIII", root, 0, 1, 0, 0, 2, 2, created, created, 0)
    thread = bytearray(46)
    struct.pack_into(">BB8xI", thread, 0, 3, 0, 1)
    thread[14] = len(name)
    thread[15:15 + len(name)] = name

    def file_record(ftype, cnid, flags, rlen=0, rext=None):
        r = bytearray(102)
        struct.pack_into(">BBBB4s4sH", r, 0, 2, 0, flags, 0, ftype, b"MACS", 0x5100)
        struct.pack_into(">I", r, 20, cnid)
        if rlen:
            struct.pack_into(">II", r, 36, rlen, ab)
            struct.pack_into(">HH", r, 86, *rext)
        struct.pack_into(">III", r, 44, created, created, 0)
        return bytes(r)
    catalog_at = WR_ALBLST + ab // BS
    records = [_cat_key(1, name, True) + bytes(root), _cat_key(2, b"") + bytes(thread),
               _cat_key(2, b"Finder") + file_record(b"FNDR", 19, 0),
               _cat_key(2, b"System") + file_record(b"zsys", 20, 1, len(fork), (SYSTEM_BLOCK, 1))]
    out[catalog_at] = _btree_header(BS, nodes, 37, len(records), ab) + _leaf(BS, records)
    out[WR_ALBLST + SYSTEM_BLOCK * (ab // BS)] = fork
    return out


# ---------------------------------------------------------------- embedded HFS+
def normalise_hfsplus(fp, start: int, sectors: int) -> int:
    """Make newfs_hfs's volume look like one Mac OS 9 wrote (#2640 arm F/X2): no attributes
    B-tree, catalog keyCompareType 0, cleanly unmounted, lastMountedVersion '8.10'. Returns the
    creation date. Mac OS 9 rejected the volume as damaged without this (#2640 arms D/E)."""
    base = start * BS
    fp.seek(base + 1024)
    h = bytearray(fp.read(512))
    if h[:2] != b"H+":
        raise PreformatError("newfs_hfs left no HFS+ volume header")
    block = struct.unpack_from(">I", h, 0x28)[0]
    attr = 0x70 + 3 * 80
    a_start, a_count = struct.unpack_from(">II", h, attr + 16)
    al_start, al_count = struct.unpack_from(">II", h, 0x70 + 16)
    if a_count:
        fp.seek(base + al_start * block)
        bm = bytearray(fp.read(al_count * block))
        for b in range(a_start, a_start + a_count):
            bm[b >> 3] &= ~(0x80 >> (b & 7)) & 0xFF
        fp.seek(base + al_start * block)
        fp.write(bm)
        fp.seek(base + a_start * block)
        fp.write(bytes(a_count * block))
        h[attr:attr + 80] = bytes(80)
        struct.pack_into(">I", h, 0x30, struct.unpack_from(">I", h, 0x30)[0] + a_count)
    struct.pack_into(">I", h, 4, 0x100)
    h[8:12] = b"8.10"
    cat_start = struct.unpack_from(">I", h, 0x70 + 2 * 80 + 16)[0]
    fp.seek(base + cat_start * block + 14 + 37)
    fp.write(b"\0")
    for sec in (2, sectors - 2):
        fp.seek(base + sec * BS)
        fp.write(h)
    return struct.unpack_from(">I", h, 0x10)[0]


HDIUTIL = "/usr/bin/hdiutil"
NEWFS_HFS = "/sbin/newfs_hfs"


def _run(argv: list[str]) -> str:
    try:
        r = subprocess.run(argv, capture_output=True, text=True, timeout=120)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise PreformatError(f"{Path(argv[0]).name}: {exc}") from exc
    if r.returncode:
        raise PreformatError(f"{Path(argv[0]).name}: {(r.stderr or r.stdout).strip()}")
    return r.stdout


def format_embedded(image: Path, partition: int, name: str) -> None:
    """Run macOS's newfs_hfs on one APM partition of ``image`` (attached, never mounted)."""
    out = _run([HDIUTIL, "attach", "-nomount", "-imagekey", "diskimage-class=CRawDiskImage", str(image)])
    devs = [line.split()[0] for line in out.splitlines() if line.startswith("/dev/disk")]
    if not devs:
        raise PreformatError("hdiutil attached no device")
    whole = devs[0]
    try:
        target = f"{whole}s{partition}"
        if target not in devs or not re.fullmatch(r"/dev/disk\d+s\d+", target):
            raise PreformatError(f"hdiutil exposed no partition {partition}")
        _run([NEWFS_HFS, "-v", name, "-n", "c=4096,e=1024", target.replace("/dev/disk", "/dev/rdisk")])
    finally:
        if subprocess.run([HDIUTIL, "detach", whole], capture_output=True).returncode:
            subprocess.run([HDIUTIL, "detach", "-force", whole], capture_output=True)


# ---------------------------------------------------------------- APM + assembly
def _pm_entry(start, count, name, ptype, status, boot_size=0, cksum=0, proc=b"", pad=b""):
    e = bytearray(BS)
    struct.pack_into(">2sHIII", e, 0, b"PM", 0, 7, start, count)
    e[16:16 + len(name)] = name
    e[48:48 + len(ptype)] = ptype
    struct.pack_into(">III", e, 80, 0, count, status)
    struct.pack_into(">I", e, 96, boot_size)
    struct.pack_into(">I", e, 116, cksum)
    e[120:120 + len(proc)] = proc
    e[136:136 + len(pad)] = pad
    return bytes(e)


def write_disk(pieces: IsoPieces, out: Path, size_bytes: int, *, name: str = VOLUME_NAME,
               formatter: Callable[[Path, int, str], None] = format_embedded) -> Path:
    """Write the disk to ``out`` (must not exist). Partial output is the caller's to delete."""
    geo = geometry(size_bytes)
    enc = name.encode("mac_roman")
    if not 0 < len(enc) <= 27:
        raise PreformatError("volume name must be 1..27 Mac Roman bytes")
    # Drive Setup writes each driver into a ddSize-sector area; the slack after it is zeroed here.
    d2 = pieces.patch_chain.ljust(21 * BS, b"\0")
    ata = bytearray(pieces.ata_driver)
    ata[24] = 0x44
    d3 = bytes(ata).ljust(34 * BS, b"\0")
    # Patch partition: u16 1, u16 count, then each pDES with (block, size, checksum, 82) filled.
    # Placement measured on Drive Setup's disk: mesh (pDES 1001) at block 500, ruby at 491.
    table = bytearray(struct.pack(">HH", 1, 2))
    blobs = []
    for desc, body, at in zip(pieces.patch_descriptors, pieces.patches, (500, 491)):
        d = bytearray(desc)
        struct.pack_into(">IIII", d, 12, at, len(body), apm.boot_cksum(body), 82)
        table += d
        blobs.append((at, body))
    ddm = bytearray(BS)
    struct.pack_into(">HHIHHIH", ddm, 0, 0x4552, 512, geo.total_sectors - 1, 0, 0, 0, 2)
    struct.pack_into(">IHH", ddm, 18, 64, 21, 0x0701)
    struct.pack_into(">IHH", ddm, 26, 118, 34, 0xF8FF)
    entries = [
        _pm_entry(1, 63, b"Apple", b"Apple_partition_map", 0),
        _pm_entry(64, 54, b"Macintosh", b"Apple_Driver_ATA", 0x77F, len(d2), apm.boot_cksum(d2), b"68000", b"ptDR"),
        _pm_entry(118, 74, b"Macintosh", b"Apple_Driver_ATA", 0x37F, len(d3), apm.boot_cksum(d3), b"68000",
                  bytes.fromhex("77696b690000000000000001000000000000010000000000")),
        _pm_entry(192, 512, b"Macintosh", b"Apple_Driver_IOKit", 0),
        _pm_entry(704, 512, b"Patch Partition", b"Apple_Patches", 0),
        # Phase 1: partition 6 spans only the embedded HFS+ so newfs_hfs formats exactly that.
        _pm_entry(geo.embedded_first_sector, geo.embedded_sectors, enc, b"Apple_HFS", 0x4400037F),
        _pm_entry(geo.total_sectors - EXTRA_SECTORS, EXTRA_SECTORS, b"Extra", b"Apple_Free", 0),
    ]
    out = Path(out)
    with out.open("xb") as fp:
        fp.truncate(geo.total_sectors * BS)
        fp.write(ddm)
        for i, e in enumerate(entries):
            fp.seek((1 + i) * BS)
            fp.write(e)
        for at, blob in ((64, d2), (118, d3), (704, bytes(table))):
            fp.seek(at * BS)
            fp.write(blob)
        for blk, body in blobs:
            fp.seek((704 + blk) * BS)
            fp.write(body)
    formatter(out, 6, name)
    with out.open("r+b") as fp:
        created = normalise_hfsplus(fp, geo.embedded_first_sector, geo.embedded_sectors)
        # Phase 2: partition 6 covers the wrapper. pmPad+160 'DSU1',4 is the marker Drive Setup
        # leaves on volumes it initialised (measured).
        p6 = bytearray(_pm_entry(PART_START, geo.part_sectors, enc, b"Apple_HFS", 0x4400037F))
        p6[296:301] = b"DSU1\x04"
        fp.seek(6 * BS)
        fp.write(p6)
        for sec, data in wrapper_sectors(enc, geo, created, pieces.system_fork, pieces.boot_blocks).items():
            fp.seek((PART_START + sec) * BS)
            fp.write(data)
        fp.flush()
        os.fsync(fp.fileno())
    return out


def build(iso: Path, output: Path, size_bytes: int, *, force: bool = False, name: str = VOLUME_NAME,
          pins: dict = PINNED,
          formatter: Callable[[Path, int, str], None] = format_embedded) -> Path:
    """ISO in, pre-formatted disk out, atomically: on any failure nothing is left at ``output``."""
    geometry(size_bytes)                       # refuse a bad size before reading anything
    destination = Path(output).expanduser().resolve()
    if destination.exists() and not force:
        raise PreformatError(f"output exists: {destination} (pass --force to replace it)")
    pieces = read_iso(Path(iso), pins)
    staging = destination.with_name(f".{destination.name}.preformat-{os.getpid()}.dsk")
    try:
        staging.unlink(missing_ok=True)
        write_disk(pieces, staging, size_bytes, name=name, formatter=formatter)
        os.replace(staging, destination)
    except PreformatError:
        staging.unlink(missing_ok=True)
        raise
    except Exception as exc:                   # noqa: BLE001 -- every failure must fall back
        staging.unlink(missing_ok=True)
        raise PreformatError(f"{type(exc).__name__}: {exc}") from exc
    return destination


ROLLBACK_ENV = "NS_PREFORMAT_SYSTEM_DISK"


def rollback_requested(env=os.environ) -> tuple[bool, str | None]:
    """(force blank?, receipt) for the retained rollback control (#2606 policy).

    Unset or 1 = pre-format; 0 = always the blank disk; anything else is refused with a receipt
    and pre-formatting stays on.
    """
    value = env.get(ROLLBACK_ENV)
    if value is None or value == "1":
        return False, None
    if value == "0":
        return True, f"{ROLLBACK_ENV}=0 (rollback: blank disk forced)"
    return False, f"{ROLLBACK_ENV}={value!r} REFUSED (use 0 or 1); pre-formatting stays on"
