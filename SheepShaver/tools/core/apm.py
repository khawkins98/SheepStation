#!/usr/bin/env python3
"""apm.py -- Apple Partition Map (APM) read/edit library for the faithful ATA path.

Pure data, no emulator. Field offsets verified against
SheepShaver/src/machine/disk_partmap.cpp and craft-bootable-ata-disk.py.
"""
import struct

BS = 512
DDM_SIG = 0x4552   # 'ER'  block 0 Driver Descriptor Record
PM_SIG  = 0x504D   # 'PM'  partition map entry
LK      = 0x4C4B   # HFS boot-block signature (block 0 of a bootable HFS partition)
BD      = 0x4244   # HFS MDB signature (block 2 of an HFS partition)

STATUS_WRITABLE_BIT = 0x20
STATUS_LOCKED   = 0x40000057
STATUS_WRITABLE = 0x40000077

PM_MAP_CNT  = 0x04   # pmMapBlkCnt (replicated in EVERY entry)
PM_PY_START = 0x08   # pmPyPartStart
PM_BLK_CNT  = 0x0C   # pmPartBlkCnt
PM_NAME     = 0x10   # pmPartName (32B)
PM_TYPE     = 0x30   # pmParType (32B)
PM_LG_DATA  = 0x50   # pmLgDataStart
PM_DATA_CNT = 0x54   # pmDataCnt
PM_STATUS   = 0x58   # pmPartStatus
NAME_LEN = 32

# ── Driver-partition fields (#365 research) ─────────────────────────────────────────────
# The ROM's .ATALoad reads the block-0 Driver Descriptor Record to find drivers, loads
# pmBootSize bytes of each, and VALIDATES the image against pmBootCksum. Measured
# 2026-07-25 against the working 9.2.1 boot disk; see
# docs/newworld-boot/BOOT-MEDIA-FORMATS.md 'The driver-partition contract'.
PM_LG_BOOT   = 0x5C   # pmLgBootStart (0 on both real driver partitions)
PM_BOOT_SIZE = 0x60   # pmBootSize  -- bytes the ROM loads; == ddSize * BS
PM_BOOT_ADDR = 0x64   # pmBootAddr  (0 on both real driver partitions)
PM_BOOT_ENTRY= 0x6C   # pmBootEntry (0 on both real driver partitions)
PM_BOOT_CKSUM= 0x74   # pmBootCksum -- see boot_cksum()
PM_PROCESSOR = 0x78   # pmProcessor (16B) -- '68000' on both real driver partitions
PROCESSOR_LEN = 16

# Block-0 Driver Descriptor Record
DDM_BLK_SIZE  = 0x02   # sbBlkSize
DDM_BLK_COUNT = 0x04   # sbBlkCount
DDM_DRVR_COUNT= 0x10   # sbDrvrCount
DDM_DRVR_TAB  = 0x12   # first descriptor: ddBlock(4) ddSize(2) ddType(2), 8B each

# Donor-free #365 layout.  HFS remains map entry 6 so the existing faithful
# NewWorld `/chosen` bootpath contract (`:6`) identifies the same partition.
# Blocks 8..63 are represented by three ordinary Apple_Free entries.
SYNTH_DRIVER_START = 64
SYNTH_DRIVER_PART_BLOCKS = 64
SYNTH_HFS_START = SYNTH_DRIVER_START + SYNTH_DRIVER_PART_BLOCKS
SYNTH_MAP_COUNT = 7


def boot_cksum(image):
    """pmBootCksum over a driver image: add each byte, then rotate the 16-bit accumulator left.

    Verified against BOTH driver partitions of the working 9.2.1 boot disk (0xe4ee for the
    10752-byte loader, 0xca71 for the 17408-byte .ATADisk), and verified CAUSALLY: flipping one
    byte of a driver image makes the ROM refuse the disk, and recomputing this checksum makes the
    same modified disk boot again ([READY], #365 scoping).

    Note the order -- add THEN rotate. Rotate-then-add does not reproduce Apple's values.
    """
    s = 0
    for b in image:
        s = (s + b) & 0xFFFF
        s = ((s << 1) | (s >> 15)) & 0xFFFF
    return s


class DriverDescriptor:
    """One entry of the block-0 driver table: where a driver is and how much to load."""
    __slots__ = ('block', 'size_blocks', 'dtype')

    def __init__(self, block, size_blocks, dtype):
        self.block, self.size_blocks, self.dtype = block, size_blocks, dtype

    @property
    def size_bytes(self):
        return self.size_blocks * BS

    def __repr__(self):
        return (f"DriverDescriptor(block={self.block}, size_blocks={self.size_blocks}, "
                f"dtype={self.dtype:#06x})")


def parse_drivers(buf):
    """Read the block-0 Driver Descriptor Record -> [DriverDescriptor] (empty if not an APM disk)."""
    if len(buf) < BS or struct.unpack_from('>H', buf, 0)[0] != DDM_SIG:
        return []
    n = struct.unpack_from('>H', buf, DDM_DRVR_COUNT)[0]
    out = []
    for i in range(n):
        off = DDM_DRVR_TAB + i * 8
        if off + 8 > BS:
            break
        blk, sz, typ = struct.unpack_from('>IHH', buf, off)
        out.append(DriverDescriptor(blk, sz, typ))
    return out


def driver_boot_fields(buf, idx):
    """The boot/driver fields of partition-map entry `idx` (1-based, as printed by apm-tool)."""
    e = idx * BS
    return {
        'lg_boot_start': struct.unpack_from('>I', buf, e + PM_LG_BOOT)[0],
        'boot_size':     struct.unpack_from('>I', buf, e + PM_BOOT_SIZE)[0],
        'boot_addr':     struct.unpack_from('>I', buf, e + PM_BOOT_ADDR)[0],
        'boot_entry':    struct.unpack_from('>I', buf, e + PM_BOOT_ENTRY)[0],
        'boot_cksum':    struct.unpack_from('>I', buf, e + PM_BOOT_CKSUM)[0],
        'processor':     _cstr(buf[e + PM_PROCESSOR:e + PM_PROCESSOR + PROCESSOR_LEN]),
    }


def set_driver_boot_fields(buf, idx, boot_size, cksum, processor='68000',
                           lg_boot_start=0, boot_addr=0, boot_entry=0):
    """Write the boot/driver fields of partition-map entry `idx`. Mutates `buf` (bytearray)."""
    e = idx * BS
    struct.pack_into('>I', buf, e + PM_LG_BOOT, lg_boot_start)
    struct.pack_into('>I', buf, e + PM_BOOT_SIZE, boot_size)
    struct.pack_into('>I', buf, e + PM_BOOT_ADDR, boot_addr)
    struct.pack_into('>I', buf, e + PM_BOOT_ENTRY, boot_entry)
    struct.pack_into('>I', buf, e + PM_BOOT_CKSUM, cksum)
    buf[e + PM_PROCESSOR:e + PM_PROCESSOR + PROCESSOR_LEN] = \
        processor.encode('latin1')[:PROCESSOR_LEN - 1].ljust(PROCESSOR_LEN, b'\0')


def set_drivers(buf, descriptors, blk_count=None, blk_size=BS):
    """Rewrite block 0's Driver Descriptor Record from `descriptors`. Mutates `buf` (bytearray).

    Everything the ROM needs to find drivers, generated rather than inherited -- this is the half
    of a synthetic driver partition that #365 does NOT need Apple bytes for.
    """
    struct.pack_into('>H', buf, 0, DDM_SIG)
    struct.pack_into('>H', buf, DDM_BLK_SIZE, blk_size)
    if blk_count is not None:
        struct.pack_into('>I', buf, DDM_BLK_COUNT, blk_count)
    struct.pack_into('>H', buf, DDM_DRVR_COUNT, len(descriptors))
    for i, d in enumerate(descriptors):
        struct.pack_into('>IHH', buf, DDM_DRVR_TAB + i * 8, d.block, d.size_blocks, d.dtype)
    # clear any stale trailing descriptors
    end = DDM_DRVR_TAB + len(descriptors) * 8
    tail = DDM_DRVR_TAB + 8 * 8
    if tail > end:
        buf[end:tail] = b'\0' * (tail - end)


def _set_pm_entry(buf, idx, map_count, start, count, name, ptype, status,
                  lg_data_start=0, data_count=None):
    """Author one complete 512-byte partition-map entry.

    `name` is normally a str, encoded here as Latin-1 -- fine for the ASCII-only
    map labels this module invents itself ("Apple_Free", "Reserved 1", ...). A
    caller that already holds the name pre-encoded in a SPECIFIC charset (e.g.
    MacRoman, to match an HFS volume name hformat wrote from the same bytes)
    may pass `bytes`/`bytearray` instead; those land verbatim, with no second
    encoding pass to disagree with the first.
    """
    off = idx * BS
    buf[off:off + BS] = b'\0' * BS
    struct.pack_into('>H', buf, off, PM_SIG)
    struct.pack_into('>I', buf, off + PM_MAP_CNT, map_count)
    struct.pack_into('>II', buf, off + PM_PY_START, start, count)
    name_bytes = bytes(name) if isinstance(name, (bytes, bytearray)) \
        else name.encode('latin1', 'replace')
    buf[off + PM_NAME:off + PM_NAME + NAME_LEN] = \
        name_bytes[:NAME_LEN - 1].ljust(NAME_LEN, b'\0')
    buf[off + PM_TYPE:off + PM_TYPE + NAME_LEN] = \
        ptype.encode('latin1', 'replace')[:NAME_LEN - 1].ljust(NAME_LEN, b'\0')
    struct.pack_into('>I', buf, off + PM_LG_DATA, lg_data_start)
    struct.pack_into('>I', buf, off + PM_DATA_CNT,
                     count if data_count is None else data_count)
    struct.pack_into('>I', buf, off + PM_STATUS, status)


def synthetic_apm_prefix(hfs_blocks, driver, writable=False, name="Untitled",
                         exact_ddm_count=False):
    """Build blocks 0..127 of the donor-free APM container.

    Keeping this separate lets the CLI stream multi-hundred-megabyte HFS images
    without holding the input and output in memory at once.

    WHY `exact_ddm_count`: Classic HFS wrappers use Drive Setup's `total - 1`
    sector convention, whereas native writable HFS+ checks (`native-hfsplus.py
    verify` and `media.inspect`) enforce `ddm_block_count == size // BS` so
    truncated images cannot pass verification. Keep `total - 1` default for
    existing Classic HFS callers and set `exact_ddm_count=True` for HFS+ ATA
    containers.
    """
    if hfs_blocks < 3:
        raise ValueError("bare HFS image is too small")
    if not driver:
        raise ValueError("ATA driver payload is empty")

    driver_blocks = (len(driver) + BS - 1) // BS
    if driver_blocks > SYNTH_DRIVER_PART_BLOCKS:
        raise ValueError("ATA driver exceeds its 64-block partition")
    driver_image = bytes(driver).ljust(driver_blocks * BS, b'\0')
    free_start = SYNTH_HFS_START + hfs_blocks
    free_blocks = 16
    total = free_start + free_blocks
    out = bytearray(SYNTH_HFS_START * BS)

    set_drivers(
        out,
        [DriverDescriptor(SYNTH_DRIVER_START, driver_blocks, 0x0701)],
        blk_count=total if exact_ddm_count else total - 1,
    )

    _set_pm_entry(out, 1, SYNTH_MAP_COUNT, 1, SYNTH_MAP_COUNT,
                  "Apple", "Apple_partition_map", 0x0000003F)
    _set_pm_entry(out, 2, SYNTH_MAP_COUNT, SYNTH_DRIVER_START,
                  SYNTH_DRIVER_PART_BLOCKS, "NewSheep ATA",
                  "Apple_Driver_ATA", 0x0000077F)
    # Real, non-overlapping free-space entries keep the boot HFS at p6 without
    # pretending to provide IOKit, patch, or additional driver partitions.
    _set_pm_entry(out, 3, SYNTH_MAP_COUNT, 8, 18,
                  "Reserved 1", "Apple_Free", 0x00000001)
    _set_pm_entry(out, 4, SYNTH_MAP_COUNT, 26, 19,
                  "Reserved 2", "Apple_Free", 0x00000001)
    _set_pm_entry(out, 5, SYNTH_MAP_COUNT, 45, 19,
                  "Reserved 3", "Apple_Free", 0x00000001)
    _set_pm_entry(out, 6, SYNTH_MAP_COUNT, SYNTH_HFS_START, hfs_blocks,
                  name or "Untitled", "Apple_HFS",
                  STATUS_WRITABLE if writable else STATUS_LOCKED)
    _set_pm_entry(out, 7, SYNTH_MAP_COUNT, free_start, free_blocks,
                  "Extra", "Apple_Free", 0x00000001)

    driver_at = SYNTH_DRIVER_START * BS
    out[driver_at:driver_at + len(driver_image)] = driver_image
    set_driver_boot_fields(
        out, 2, boot_size=len(driver_image),
        cksum=boot_cksum(driver_image), processor='68000'
    )
    return bytes(out)


def wrap_hfs_with_driver(hfs, driver, writable=False, name=None):
    """Create a deterministic APM ATA disk from bare HFS + clean-room driver.

    `driver` is caller-supplied so this data library stays independent of the
    payload build.  No donor disk or inherited partition bytes participate.
    """
    if len(hfs) < 3 * BS:
        raise ValueError("bare HFS image is too small")
    if not is_lk(hfs, 0):
        raise ValueError("bare HFS image has no 'LK' boot blocks")
    if struct.unpack_from('>H', hfs, 2 * BS)[0] != BD:
        raise ValueError("bare HFS image has no 'BD' master directory block")
    hfs_blocks = (len(hfs) + BS - 1) // BS
    out = bytearray(synthetic_apm_prefix(
        hfs_blocks, driver, writable=writable,
        name=name or hfs_volname(hfs, 0) or "Untitled"
    ))
    hfs_at = SYNTH_HFS_START * BS
    if len(out) != hfs_at:
        raise AssertionError("synthetic APM prefix length drift")
    free_blocks = 16
    out.extend(hfs)
    out.extend(b'\0' * (hfs_blocks * BS - len(hfs)))
    out.extend(b'\0' * (free_blocks * BS))
    return bytes(out)


DATA_HFS_START = 64   # first partition's offset in this driver-free map -- the same
                       # 64-block gap the container conventionally reserves ahead of
                       # the first partition


#  The emulator's native ATAPI backend (the same optical-insert path
# `sheep preflight --optical` gates) consumes 2,048-byte sectors directly, so
# a data-volume image handed to it must be a whole number of those sectors.
# `wrap_hfs_with_driver`'s bootable siblings never go through that transport,
# so only this wrapper pads.
OPTICAL_SECTOR_BYTES = 2048


def wrap_hfs_data_only(hfs, name="Untitled"):
    """Wrap a bare HFS volume in a minimal driver-free Apple Partition Map.

    For software discs, which are mounted but never booted: there is no driver
    partition and no 'LK' boot block. `wrap_hfs_with_driver` is the bootable
    counterpart and deliberately keeps its 'LK' requirement.

    `name` is passed straight through to `_set_pm_entry` -- pass pre-encoded
    `bytes` (e.g. MacRoman, to match an HFS volume name written by hformat
    from those same bytes) when the caller needs a specific charset instead
    of this module's default Latin-1.
    """
    if len(hfs) % BS:
        raise ValueError(f"HFS volume is not a whole number of {BS}-byte blocks")
    hfs_blocks = len(hfs) // BS
    if hfs_blocks < 3:
        raise ValueError("HFS volume is too small to hold boot blocks and an MDB")

    total_blocks = DATA_HFS_START + hfs_blocks
    # Pad with trailing raw bytes past the declared Apple_HFS partition's end so the
    # file length is sector-aligned for ATAPI. This is untracked space, not a real
    # Apple_Free map entry: the map count stays 1 (just the Apple_HFS partition), so
    # nothing describes these trailing bytes as a partition. That's fine for a
    # read-only ATAPI transport, which never looks past the one partition it mounts;
    # it does mean the padding is outside media.inspect()'s bounds check and the
    # Apple_HFS partition's own bytes, both of which stay exactly as they were.
    blocks_per_sector = OPTICAL_SECTOR_BYTES // BS
    if total_blocks % blocks_per_sector:
        total_blocks += blocks_per_sector - (total_blocks % blocks_per_sector)
    buf = bytearray(total_blocks * BS)

    struct.pack_into('>H', buf, 0, DDM_SIG)
    struct.pack_into('>H', buf, DDM_BLK_SIZE, BS)
    struct.pack_into('>I', buf, DDM_BLK_COUNT, total_blocks)

    _set_pm_entry(buf, 1, 1, DATA_HFS_START, hfs_blocks,
                  name, "Apple_HFS", STATUS_WRITABLE)

    buf[DATA_HFS_START * BS:DATA_HFS_START * BS + len(hfs)] = hfs
    return bytes(buf)


def _cstr(b):
    return b.split(b'\0')[0].decode('latin1', 'replace')


class Partition:
    __slots__ = ('idx', 'start', 'count', 'name', 'type', 'status')
    def __init__(self, idx, start, count, name, ptype, status):
        self.idx, self.start, self.count = idx, start, count
        self.name, self.type, self.status = name, ptype, status
    @property
    def writable(self):
        return bool(self.status & STATUS_WRITABLE_BIT)


def parse(buf):
    """Parse an APM disk image (bytes). Returns (ddr_block_count, [Partition])."""
    if struct.unpack_from('>H', buf, 0)[0] != DDM_SIG:
        raise ValueError("block 0 is not an APM DDR ('ER')")
    ddr_block_count = struct.unpack_from('>I', buf, 4)[0]
    if struct.unpack_from('>H', buf, 1 * BS)[0] != PM_SIG:
        raise ValueError("block 1 is not a PM entry (not an APM disk?)")
    map_cnt = struct.unpack_from('>I', buf, 1 * BS + PM_MAP_CNT)[0]
    parts = []
    for i in range(1, map_cnt + 1):
        off = i * BS
        if off + BS > len(buf) or struct.unpack_from('>H', buf, off)[0] != PM_SIG:
            break
        start, cnt = struct.unpack_from('>II', buf, off + PM_PY_START)
        name = _cstr(buf[off+PM_NAME:off+PM_NAME+NAME_LEN])
        ptype = _cstr(buf[off+PM_TYPE:off+PM_TYPE+NAME_LEN])
        status = struct.unpack_from('>I', buf, off + PM_STATUS)[0]
        parts.append(Partition(i, start, cnt, name, ptype, status))
    return ddr_block_count, parts


def hfs_volname(buf, part_start):
    off = (part_start + 2) * BS
    if struct.unpack_from('>H', buf, off)[0] != BD:
        return None
    ln = buf[off + 0x24]
    return buf[off+0x25:off+0x25+ln].decode('latin1', 'replace')

def hfs_blessed(buf, part_start):
    off = (part_start + 2) * BS
    if struct.unpack_from('>H', buf, off)[0] != BD:
        return 0
    return struct.unpack_from('>I', buf, off + 0x5C)[0]

def is_lk(buf, part_start):
    return struct.unpack_from('>H', buf, part_start * BS)[0] == LK


def set_part_status(buf, idx, writable):
    """Return a copy of `buf` with partition `idx`'s pmPartStatus writable bit
    (0x20) set or cleared. No other byte changes."""
    out = bytearray(buf)
    off = idx * BS + PM_STATUS
    status = struct.unpack_from('>I', out, off)[0]
    if writable:
        status |= STATUS_WRITABLE_BIT
    else:
        status &= ~STATUS_WRITABLE_BIT
    struct.pack_into('>I', out, off, status)
    return bytes(out)


def swap_entries(buf, idx1, idx2, require_same_type=True):
    """Return a copy of `buf` with partition-map entries `idx1` and `idx2` swapped --
    their complete 512-byte records (type, name, status, and data-block pointers all
    travel together). No other block changes.

    APM map order (which physical map block a partition's record occupies) is
    independent of where that partition's DATA blocks live (pmPyPartStart is
    per-entry). Swapping records is therefore a pure map-block content swap: neither
    partition's data moves. This exists for #461 -- the real ROM's cold-boot
    GetStartupDevice logic only ever considers the FIRST Apple_HFS map entry as the
    boot candidate (real TN1189 ATA hardware behavior), so making the freshly
    installed target occupy that slot is how a same-disk installer+target layout
    gets the ROM to boot the target without any ROM-side override.

    By default this REFUSES to swap two entries of different `pmParType` -- e.g.
    trading an `Apple_HFS` slot for an `Apple_Driver_ATA`/`Apple_partition_map` slot
    would move which map index the ROM's block-0 Driver Descriptor Record and
    `install_build_drive` (atadisk.s) associate with a driver vs. a filesystem,
    which is a real, silent way to brick boot -- callers who genuinely need that
    (none exist in-tree today) must pass `require_same_type=False` explicitly.
    """
    _, parts = parse(buf)
    by_idx = {p.idx: p for p in parts}
    for idx in (idx1, idx2):
        if idx not in by_idx:
            raise ValueError(f"partition-map index {idx} does not exist")
    if require_same_type and idx1 != idx2 and by_idx[idx1].type != by_idx[idx2].type:
        raise ValueError(
            f"refusing to swap mismatched partition types: p{idx1} is "
            f"'{by_idx[idx1].type}', p{idx2} is '{by_idx[idx2].type}' "
            "(pass require_same_type=False to override)")
    out = bytearray(buf)
    if idx1 != idx2:
        off1, off2 = idx1 * BS, idx2 * BS
        a = bytes(out[off1:off1 + BS])
        b = bytes(out[off2:off2 + BS])
        out[off1:off1 + BS] = b
        out[off2:off2 + BS] = a
    return bytes(out)


def graft_hfs(disk, hfs, writable=True, name=None, reuse_free=False):
    """Graft bare-HFS image `hfs` as an additional Apple_HFS partition on APM
    disk `disk`. Non-mutating: returns (new disk bytes, new partition's map index).

    The new PM entry goes in the next free block of the partition-map region, UNLESS
    `reuse_free` lets it reuse an existing Apple_Free entry -- which may be any index,
    not necessarily the highest one, so the index is returned explicitly rather than
    left for the caller to guess (re-parsing and assuming "the last entry" breaks the
    moment a reused free slot isn't trailing, e.g. grafting a second time onto an
    already-grafted disk). pmMapBlkCnt is bumped in EVERY entry (the resident
    .ATADisk scanner reads it to know how many entries to scan). The HFS data is
    appended at end-of-disk.
    """
    ddr_cnt, parts = parse(disk)
    if not parts:
        raise ValueError("source disk has no partitions")
    old_map_cnt = len(parts)
    new_idx = old_map_cnt + 1                      # block for the new PM entry
    replacing_free = False
    # guard: the new map block must not collide with partition data
    data_starts = [p.start for p in parts if p.type != 'Apple_partition_map' and p.start > old_map_cnt]
    if data_starts and new_idx >= min(data_starts):
        free_parts = [p for p in parts if p.type == 'Apple_Free'] if reuse_free else []
        if not free_parts:
            raise ValueError("no free partition-map slot (map region full); repartition required")
        # Reuse only the map record. The HFS bytes still append at end-of-disk, so no
        # existing data partition is relocated.
        new_idx = max(free_parts, key=lambda p: p.idx).idx
        replacing_free = True

    # physical placement of the grafted volume: append at end of disk
    hfs_blocks = (len(hfs) + BS - 1) // BS
    new_start = max(len(disk) // BS, max(p.start + p.count for p in parts))

    out = bytearray(disk)
    if len(out) < new_start * BS:                  # pad any slack up to new_start
        out.extend(b'\0' * (new_start * BS - len(out)))
    out.extend(hfs)
    if len(hfs) % BS:                              # pad the grafted volume to a block
        out.extend(b'\0' * (BS - (len(hfs) % BS)))
    total = len(out) // BS

    # DDR sbBlkCount = total-1 (Drive Setup convention, matches craft script)
    struct.pack_into('>I', out, 4, total - 1)

    vname = (name or hfs_volname(hfs, 0) or 'Untitled')
    status = STATUS_WRITABLE if writable else STATUS_LOCKED
    new_map_cnt = old_map_cnt if replacing_free else old_map_cnt + 1
    _set_pm_entry(out, new_idx, new_map_cnt, new_start, hfs_blocks,
                  vname, 'Apple_HFS', status)

    # bump pmMapBlkCnt in every entry (existing + new)
    for i in range(1, new_map_cnt + 1):
        struct.pack_into('>I', out, i * BS + PM_MAP_CNT, new_map_cnt)
    return bytes(out), new_idx
