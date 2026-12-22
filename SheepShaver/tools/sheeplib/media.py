"""Inspect and prepare classic-Mac media for NewSheep's faithful ATA path.

This is intentionally a file/partition adapter, not an HFS implementation.  It
recognises a bare HFS volume or an Apple Partition Map containing a bootable HFS
partition and can stream that partition into the donor-free #365 ATA container.
The source is never opened writable.
"""

from __future__ import annotations

import contextlib
import ctypes
import hashlib
import os
import platform
import shutil
import struct
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

_CORE_DIR = str(Path(__file__).resolve().parents[1] / "core")
if _CORE_DIR not in sys.path:
    sys.path.insert(0, _CORE_DIR)

import apm
import ata_driver

BS = apm.BS
MAX_MAP_ENTRIES = 256
# Map entries that own no bytes any reader ever opens. Retail Apple discs pad their map
# with zero-length Apple_Void placeholders, Toast-authored ones with Apple_Extra, and an
# image truncated at the end of its last real partition leaves a trailing Apple_Free
# running a few blocks past EOF. All three are ordinary on authentic media.
INERT_PARTITION_TYPES = frozenset({"Apple_Void", "Apple_Extra", "Apple_Free"})
MIN_BLANK_BYTES = 800 * 1024
# MEASURED 2026-08-17 (#1007 item 1). This cap arrived with the clean-room ATA driver work
# (#366) and was assumed to encode classic HFS's ~2 GB ceiling. It does not: an installed
# 9.2.2 volume from this path is an HFS WRAPPER ('BD') around embedded HFS+ ('H+'), so the
# filesystem is HFS+ and is not capped here. The emulated device is not the limit either --
# dev_ata.cpp advertises LBA28, 0x0FFFFFFF sectors = 128 GiB -- and APM block counts are
# 32-bit. Raised to 8 GiB once a 4 GiB target was shown to install and boot end to end; that 8
# was set ahead of the default, not from any failure. Raised to 32 GiB (#2646) when SheepStation
# began offering a Fresh Install size choice up to 32 GiB: 2/8/16/32 GiB pre-formatted disks
# installed 9.2.2 and booted it to the Finder headless
# (/Users/Shared/macemu/dumps/disk-size-20261026/RESULT.md). The blank fallback must accept every
# size the app offers, or a failed pre-format would silently become a create failure. 32 GiB is
# the largest size TESTED; it is not a device limit (LBA28, 128 GiB, is the device ceiling) and
# not the real-hardware "first 8 GB" Open Firmware startup rule, which this boot path never hit.
MAX_BLANK_BYTES = 32 * 1024 * 1024 * 1024
DEFAULT_BLANK_BYTES = 256 * 1024 * 1024

REFRESHABLE_DRIVER_SHA256 = frozenset(ata_driver.PADDED_IDENTITIES[:-1])


@dataclass(frozen=True)
class DriverRefresh:
    source_sha256: str
    target_sha256: str
    changed: bool
    output: Path


class MediaError(ValueError):
    """The input is not usable media, or the requested output is unsafe."""


class MediaReadError(MediaError):
    """A media candidate exists or was requested, but host OS permissions/I/O blocked reading it."""


@contextlib.contextmanager
def _open_media_rb(source: Path):
    """Open `source` read-only, mapping host OSError (e.g. macOS TCC EPERM) to MediaReadError."""
    try:
        with source.open("rb") as fp:
            yield fp
    except OSError as exc:
        raise MediaReadError(f"cannot read media '{source}': {exc}") from exc


def _is_regular_file(source: Path) -> bool:
    """Return `source.is_file()`, mapping OSError (e.g. EACCES on parent dir) to MediaReadError."""
    try:
        return source.is_file()
    except OSError as exc:
        raise MediaReadError(f"cannot read media '{source}': {exc}") from exc


# Name the measured example. Some older drivers still boot unmodified.
STALE_MEASURED = ("driver bdc8c141 kept an exchange disk from mounting (#58) and a system "
                  "disk from booting (blinking ?, measured 2026-12-11 on "
                  "newworld-native-product-v0228)")


class DriverNotManaged(MediaError):
    """The ATA driver is not an exact NewSheep artifact eligible for refresh."""


@dataclass(frozen=True)
class MediaInfo:
    path: Path
    kind: str
    size: int
    hfs_start: int
    hfs_blocks: int
    volume: str
    blessed_dir: int
    partition_index: int | None = None
    partition_locked: bool | None = None
    has_ata_driver: bool = False

    @property
    def is_cd(self) -> bool:
        return self.kind == "apm-cd"

    @property
    def is_data_volume(self) -> bool:
        return self.kind in (
            "apm-hfs-data", "bare-hfs-data", "apm-hfsplus-data", "apm-hfsplus-ata")

    @property
    def is_bootable(self) -> bool:
        return not self.is_data_volume

    @property
    def ata_ready(self) -> bool:
        return self.kind == "apm-ata"

    @property
    def exchange_ready(self) -> bool:
        """Whether this medium can attach as the guest-writable ATA slave Exchange Disk.

        WHY keep `ata_ready` restricted to `apm-ata`? Boot paths (`--system`,
        `--media`, `NS_M18_ATA_IMAGE`) inspect `ata_ready`/`is_bootable` and require
        Classic boot blocks ('LK'+'BD'); an unblessed HFS+ ATA volume mounts on the
        ATA bus under `.ATADisk` once booted, so `--exchange` accepts both shapes
        while boot paths continue rejecting non-bootable HFS+ Exchange Disks.
        """
        return self.ata_ready or (self.kind == "apm-hfsplus-ata" and self.has_ata_driver)

    @property
    def profile_ready(self) -> bool:
        """The pinned HEAVY bootpath names HFS partition 6 and 9.2.1 needs it locked."""
        return self.ata_ready and self.partition_index == 6 and self.partition_locked is True


def _read_at(fp, offset: int, size: int) -> bytes:
    fp.seek(offset)
    return fp.read(size)


def _u16(buf: bytes, offset: int = 0) -> int:
    if len(buf) < offset + 2:
        return -1
    return struct.unpack_from(">H", buf, offset)[0]


def _u32(buf: bytes, offset: int) -> int:
    if len(buf) < offset + 4:
        return 0
    return struct.unpack_from(">I", buf, offset)[0]


def _cstr(buf: bytes) -> str:
    return buf.split(b"\0", 1)[0].decode("latin1", "replace")


def _hfs_metadata(fp, start: int, *, require_boot_block: bool = True) -> tuple[str, int] | None:
    boot = _read_at(fp, start * BS, BS)
    mdb = _read_at(fp, (start + 2) * BS, BS)
    if _u16(mdb) != apm.BD:
        return None
    if require_boot_block and _u16(boot) != apm.LK:
        return None
    name_len = mdb[0x24]
    # MacRoman, not latin1: classic Mac OS HFS volume names are MacRoman-encoded
    # on disk (hformat/software_stage.py's _validate_volume_name writes them that
    # way) -- decoding as latin1 turned any accented title's bytes back into
    # mojibake in the JSON `volume` field this function feeds.
    volume = mdb[0x25:0x25 + name_len].decode("mac_roman", "replace")
    return volume or "Untitled", _u32(mdb, 0x5C)


def _hfs_candidates(parts: list[tuple[int, int, int, str, str, int]],
                    size: int) -> list[tuple[int, int, int, int]]:
    """In-bounds Apple_HFS partitions from `parts`, as (idx, start, count, status)."""
    candidates = []
    for idx, start, count, _name, ptype, status in parts:
        if ptype != "Apple_HFS" or count < 3:
            continue
        if start * BS + count * BS > size:
            continue
        candidates.append((idx, start, count, status))
    return candidates


def inspect(path: str | os.PathLike[str]) -> MediaInfo:
    """Classify `path` and locate its bootable HFS byte range without loading it."""
    source = Path(path).expanduser().resolve()
    try:
        size = source.stat().st_size
    except OSError as exc:
        raise MediaReadError(f"cannot read media '{source}': {exc}") from exc
    if not _is_regular_file(source):
        raise MediaError(f"media is not a regular file: {source}")
    if size < 3 * BS:
        raise MediaError(f"media is too small ({size} bytes)")

    with _open_media_rb(source) as fp:
        first = _read_at(fp, 0, BS)
        bare = _hfs_metadata(fp, 0)
        if bare is not None:
            volume, blessed = bare
            return MediaInfo(source, "bare-hfs", size, 0, (size + BS - 1) // BS,
                             volume, blessed)

        # A raw volume fresh out of hformat, never booted/blessed: it has a
        # valid MDB but no 'LK' boot block. Mirror the APM data-volume
        # fallback below rather than widening the bootable check above, so
        # boot paths keep refusing it (is_bootable is False for this kind).
        bare_unblessed = _hfs_metadata(fp, 0, require_boot_block=False)
        if bare_unblessed is not None:
            volume, blessed = bare_unblessed
            return MediaInfo(source, "bare-hfs-data", size, 0, (size + BS - 1) // BS,
                             volume, blessed)

        if _u16(first) != apm.DDM_SIG:
            raise MediaError("not a bare bootable HFS volume or an Apple Partition Map")
        ddm_block_size = _u16(first, apm.DDM_BLK_SIZE)
        ddm_block_count = _u32(first, apm.DDM_BLK_COUNT)
        entry1 = _read_at(fp, BS, BS)
        if _u16(entry1) != apm.PM_SIG:
            raise MediaError("block 0 is an Apple driver descriptor, but block 1 is not APM")
        map_count = _u32(entry1, apm.PM_MAP_CNT)
        if not 1 <= map_count <= MAX_MAP_ENTRIES:
            raise MediaError(f"unsafe APM entry count: {map_count}")

        parts: list[tuple[int, int, int, str, str, int]] = []
        for idx in range(1, map_count + 1):
            entry = _read_at(fp, idx * BS, BS)
            if _u16(entry) != apm.PM_SIG:
                raise MediaError(f"invalid APM entry {idx}")
            start = _u32(entry, apm.PM_PY_START)
            count = _u32(entry, apm.PM_BLK_CNT)
            name = _cstr(entry[apm.PM_NAME:apm.PM_NAME + apm.NAME_LEN])
            ptype = _cstr(entry[apm.PM_TYPE:apm.PM_TYPE + apm.NAME_LEN])
            status = _u32(entry, apm.PM_STATUS)
            if _u32(entry, apm.PM_MAP_CNT) != map_count:
                raise MediaError(f"APM entry {idx} disagrees about the map size")
            # Only geometry we might actually read has to lie inside the image. Inert
            # entries (INERT_PARTITION_TYPES) and zero-length placeholders own no such
            # bytes, and _hfs_candidates independently bounds every partition this
            # function opens. #1062 added a blanket rejection here for the writable-HFS+
            # shape and #1072 narrowed it to one exact type; both still refused authentic
            # retail media -- iso-921 and iso-904 each carry Apple_Void placeholders and
            # an Apple_Free tail 8 blocks past EOF, so `make e2e-newworld` could not run.
            # Writable HFS+ keeps its own stricter shape below, which independently
            # rejects empty entries, an under-describing DDM, overlap, and an
            # out-of-bounds Apple_HFS.
            if count and ptype not in INERT_PARTITION_TYPES and (
                    start >= (size // BS) or count > (size // BS) - start):
                raise MediaError(f"APM entry {idx} is empty or outside the media")
            parts.append((idx, start, count, name, ptype, status))

        has_ata = any(p[4] == "Apple_Driver_ATA" for p in parts)
        has_atapi = any(p[4] == "Apple_Driver_ATAPI" for p in parts)
        iso9660 = _read_at(fp, 0x8001, 5) == b"CD001"
        candidates = _hfs_candidates(parts, size)
        for idx, start, count, status in candidates:
            metadata = _hfs_metadata(fp, start)
            if metadata is None:
                continue
            volume, blessed = metadata
            kind = "apm-ata" if has_ata else ("apm-cd" if has_atapi or iso9660 else "apm-hfs")
            return MediaInfo(
                source, kind, size, start, count, volume, blessed,
                partition_index=idx,
                partition_locked=not bool(status & apm.STATUS_WRITABLE_BIT),
                has_ata_driver=has_ata,
            )

        # A software disc is never booted, so it legitimately has no 'LK' boot
        # block. Classify it distinctly rather than widening the bootable check:
        # boot paths must keep refusing it.
        for idx, start, count, status in candidates:
            metadata = _hfs_metadata(fp, start, require_boot_block=False)
            if metadata is None:
                continue
            volume, blessed = metadata
            return MediaInfo(
                source, "apm-hfs-data", size, start, count, volume, blessed,
                partition_index=idx,
                partition_locked=not bool(status & apm.STATUS_WRITABLE_BIT),
                has_ata_driver=False,
            )

        # Native writable product media is non-journaled, case-insensitive HFS+.
        # Its volume header is at sector 2 just like an HFS MDB, but the catalog owns
        # the Unicode volume name; the APM name is the bounded inspection identity.
        for idx, start, count, status in candidates:
            signature = _read_at(fp, (start + 2) * BS, 2)
            if signature == b"HX":
                raise MediaError("HFSX is not an accepted writable product volume")
            if signature == b"H+":
                if any(part[2] == 0 for part in parts):
                    raise MediaError("writable product APM contains an empty entry")
                if ddm_block_size != BS or ddm_block_count != size // BS:
                    raise MediaError("DDM does not describe the complete 512-byte-block media")
                if len(candidates) != 1:
                    raise MediaError("writable product media must contain exactly one Apple_HFS partition")
                if not status & apm.STATUS_WRITABLE_BIT:
                    raise MediaError("writable product Apple_HFS partition is locked")
                # The stricter shape is specific to writable HFS+ normalization. Legacy
                # boot-media inspection accepts historical maps that do not self-describe.
                first_part = parts[0]
                if (first_part[1] != 1 or first_part[2] < map_count
                        or first_part[4] != "Apple_partition_map"):
                    raise MediaError("APM entry 1 is not the complete partition-map self-entry")
                for left, part in enumerate(parts):
                    a0, a1 = part[1], part[1] + part[2]
                    for other in parts[left + 1:]:
                        b0, b1 = other[1], other[1] + other[2]
                        if max(a0, b0) < min(a1, b1):
                            raise MediaError(f"APM entries {part[0]} and {other[0]} overlap")
                attributes = _u32(_read_at(fp, (start + 2) * BS, BS), 4)
                if attributes & 0x00002000:
                    raise MediaError("journaled HFS+ is not accepted writable product media")
                part_name = next(p[3] for p in parts if p[0] == idx)
                kind = "apm-hfsplus-ata" if has_ata else "apm-hfsplus-data"
                return MediaInfo(
                    source, kind, size, start, count,
                    part_name or "Untitled", 0, partition_index=idx,
                    partition_locked=not bool(status & apm.STATUS_WRITABLE_BIT),
                    has_ata_driver=has_ata,
                )

    raise MediaError("APM contains no bootable Apple_HFS partition ('LK' + 'BD')")


def _generated_driver_location(source: Path) -> tuple[int, int, int, bytes]:
    """Return (map index, byte offset, loaded size, bytes) for a safe refresh candidate."""
    with _open_media_rb(source) as fp:
        header = fp.read(apm.SYNTH_HFS_START * BS)
    try:
        _count, parts = apm.parse(header)
    except (ValueError, struct.error) as exc:
        raise MediaError(f"driver refresh requires a valid generated APM disk: {exc}") from exc
    drivers = apm.parse_drivers(header)
    driver_parts = [part for part in parts if part.type == "Apple_Driver_ATA"]
    if len(drivers) != 1 or len(driver_parts) != 1:
        raise MediaError("driver refresh requires exactly one generated Apple_Driver_ATA")
    descriptor = drivers[0]
    part = driver_parts[0]
    if (descriptor.block != part.start or descriptor.dtype != 0x0701
            or part.count != apm.SYNTH_DRIVER_PART_BLOCKS):
        raise MediaError("driver refresh refuses an unknown ATA driver layout")
    fields = apm.driver_boot_fields(header, part.idx)
    loaded_size = descriptor.size_bytes
    if (fields["boot_size"] != loaded_size or fields["lg_boot_start"] != 0
            or fields["boot_addr"] != 0 or fields["boot_entry"] != 0
            or fields["processor"] != "68000"):
        raise MediaError("driver refresh refuses non-generated boot metadata")
    offset = descriptor.block * BS
    loaded = header[offset:offset + loaded_size]
    if len(loaded) != loaded_size or apm.boot_cksum(loaded) != fields["boot_cksum"]:
        raise MediaError("driver refresh refuses a truncated or checksum-invalid driver")
    if b"NewSheep clean-room ATA driver" not in loaded:
        raise MediaError("driver refresh refuses a driver without NewSheep provenance")
    return part.idx, offset, loaded_size, loaded


def _driver_state(source_hash: str, target_hash: str) -> str:
    """Keep inspection and explicit copy-only recovery on the same identity ledger."""
    if source_hash == target_hash:
        return "current"
    if source_hash in REFRESHABLE_DRIVER_SHA256:
        return "stale"
    return "unknown-generated"


def generated_driver_identity(source: str | os.PathLike[str]) -> tuple[str, str | None]:
    """Return (state, driver sha256 or None). Read-only.

    States:
    - ``current``: this build's payload.
    - ``stale``: a known historical SheepStation clean-room payload (#58, #70).
    - ``unknown-generated``: the layout, checksum and clean-room provenance marker prove
      SheepStation generated it, but the hash is neither current nor known-stale (a newer,
      unreleased or forgotten build). Callers warn loudly but still attach it (#70 stage 2):
      without a measured failure there is no basis to refuse.
    - ``unmanaged``: proprietary or third-party drivers, a non-generated layout, missing or
      multiple drivers, and checksum-invalid or truncated payloads (a damaged generated driver
      lands here because its bytes can no longer be identified). Not ours to judge; callers
      treat them as before this check existed. A generated driver edited locally but still
      checksum-valid keeps its provenance marker and is ``unknown-generated``.
    """
    source_path = Path(source).expanduser().resolve()
    if not _is_regular_file(source_path):
        raise MediaError(f"cannot read media '{source_path}'")
    try:
        _idx, _offset, _size, loaded = _generated_driver_location(source_path)
    except MediaReadError:
        # Permission/TCC/I/O failures must stay distinguishable from non-APM or
        # third-party media so callers do not silently treat unreadable disks as healthy.
        raise
    except MediaError:
        return "unmanaged", None
    source_hash = hashlib.sha256(loaded).hexdigest()
    target_hash = hashlib.sha256(ata_driver.padded_driver_image()).hexdigest()
    return _driver_state(source_hash, target_hash), source_hash


def overlay_eligible(source: Path, stale_hash: str) -> bool:
    """Check a known stale disk against the Unix ATA view before admitting it.

    Compare the generator's fixed entries verbatim. Volume names and flags can
    change, but only the original free tail or a single graft can follow p6.
    test_file_overlay_matches_refresh exercises both sides on the same bytes.
    """
    if stale_hash in ata_driver.COPY_ONLY_IDENTITIES:
        return False
    with _open_media_rb(source) as fp:
        prefix = fp.read(apm.SYNTH_HFS_START * BS)
        sectors, partial = divmod(os.fstat(fp.fileno()).st_size, BS)
    if partial or len(prefix) != apm.SYNTH_HFS_START * BS:
        return False
    blocks = int.from_bytes(prefix[4:8], "big")
    n = int.from_bytes(prefix[22:24], "big")
    if blocks not in (sectors, sectors - 1) or not 1 <= n <= apm.SYNTH_DRIVER_PART_BLOCKS:
        return False
    start = apm.SYNTH_DRIVER_START * BS
    old = prefix[start:start + n * BS]
    if (hashlib.sha256(old).hexdigest() != stale_hash or
            any(prefix[start + len(old):start + len(ata_driver.padded_driver_image())])):
        return False
    template = apm.synthetic_apm_prefix(3, old)
    if prefix[:4] != template[:4] or prefix[8:6*BS] != template[8:6*BS]:
        return False
    def entry(index):
        return struct.unpack_from(">2s2xIII32x11s", prefix, index * BS)
    sig, entries, offset, count, kind = entry(6)
    if (sig, entries, offset, kind[:10]) != (b"PM", 7, 128, b"Apple_HFS\0") or count < 3:
        return False
    sig, entries, offset, size, kind = entry(7)
    if (sig, entries) != (b"PM", 7) or offset + size != sectors:
        return False
    if kind[:10] == b"Apple_HFS\0":
        return blocks == sectors - 1 and offset == 144 + count and size > 0
    return kind == b"Apple_Free\0" and offset == 128 + count and size == 16


def generated_driver_state(source: str | os.PathLike[str]) -> str:
    """The state half of :func:`generated_driver_identity`."""
    return generated_driver_identity(source)[0]


def refreshed_copy_path(path: str | os.PathLike[str]) -> Path:
    """Where a stale-driver recovery command writes its copy: beside the original, never it."""
    path = Path(path)
    return path.with_name(f"{path.stem}-refreshed{path.suffix or '.dsk'}")


def _clone_or_copy_media(source: Path, output: Path, *, force: bool) -> None:
    """Create the staged media, using APFS copy-on-write when the host supports it."""
    if output.exists():
        if not force:
            raise FileExistsError(output)
        output.unlink()
    # WHY use clonefile rather than always streaming the image: legacy combined disks are
    # commonly several GiB, while the refresh changes only the driver partition. An APFS clone
    # preserves the copy-only safety contract without requiring another disk image worth of space.
    if platform.system() == "Darwin":
        libc = ctypes.CDLL(None, use_errno=True)
        clonefile = libc.clonefile
        clonefile.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint32]
        clonefile.restype = ctypes.c_int
        if clonefile(os.fsencode(source), os.fsencode(output), 0) == 0:
            return
        # A concurrent creator may now own output. The exclusive open
        # below must never remove that file, even if clonefile failed.
    with source.open("rb") as src, _open_output(output, False) as dst:
        try:
            shutil.copyfileobj(src, dst, 1024 * 1024)
            dst.flush()
        except Exception:
            output.unlink(missing_ok=True)
            raise


def _check_refresh_space(source: Path, driver_index: int, offset: int,
                         old_size: int, new_size: int) -> None:
    # Identification tolerates private metadata and incomplete maps so the
    # launcher can still flag a known driver. Writing needs proof of ownership.
    with _open_media_rb(source) as fp:
        prefix = fp.read(apm.SYNTH_HFS_START * BS)
        sectors, partial = divmod(os.fstat(fp.fileno()).st_size, BS)
    blocks, parts = apm.parse(prefix)
    count = struct.unpack_from(">I", prefix, BS + apm.PM_MAP_CNT)[0]
    start, end = apm.SYNTH_DRIVER_START, apm.SYNTH_HFS_START
    if (partial or sectors < end or blocks not in (sectors, sectors - 1)
            or prefix[2:4] != BS.to_bytes(2, "big") or offset != start * BS
            or not len(parts) == count < start or parts[0].type != "Apple_partition_map"
            or parts[0].start != 1 or parts[0].count < count):
        raise MediaError("driver refresh requires a complete generated partition map")
    for part in parts:
        stop = part.start + part.count
        if (struct.unpack_from(">I", prefix, part.idx * BS + apm.PM_MAP_CNT)[0] != count
                or not part.start or stop > sectors
                or (part.idx != 1 and part.start <= count)
                or (part.idx != driver_index and part.start < end and stop > start)):
            raise MediaError("driver refresh refuses unsafe partition bounds")
    if any(prefix[offset + old_size:offset + new_size]):
        raise MediaError("driver refresh refuses occupied driver growth space")


def refresh_generated_driver(source: str | os.PathLike[str],
                             output: str | os.PathLike[str], *,
                             force: bool = False) -> DriverRefresh:
    """Copy media and refresh only a known historical generated ATA driver.

    The source is never opened writable.  HFS partitions and all other blocks are
    copied byte-for-byte; only the driver payload and its checksum-bearing APM
    fields may differ in the output.
    """
    source_path = Path(source).expanduser().resolve()
    output_path = Path(output).expanduser().resolve()
    if source_path == output_path:
        raise MediaError("driver refresh output must differ from the source")
    if not _is_regular_file(source_path):
        raise MediaError(f"cannot read media '{source_path}'")
    # A distinct pathname can still name the source inode through a hard link.
    # Refuse it before --force opens/truncates the output, or the copy-only
    # contract would destroy the source while claiming to preserve it.
    if output_path.exists() and os.path.samefile(source_path, output_path):
        raise MediaError("driver refresh output must not be a hard-link alias of the source")
    part_idx, driver_offset, old_size, old_driver = _generated_driver_location(source_path)
    source_hash = hashlib.sha256(old_driver).hexdigest()
    target_driver = ata_driver.padded_driver_image()
    target_hash = hashlib.sha256(target_driver).hexdigest()
    state = _driver_state(source_hash, target_hash)
    if state == "unknown-generated":
        raise DriverNotManaged(
            f"driver refresh refuses unknown clean-room identity {source_hash}")
    changed = state == "stale"
    if len(target_driver) > apm.SYNTH_DRIVER_PART_BLOCKS * BS:
        raise MediaError("current generated ATA driver exceeds its reserved partition")

    if changed:
        _check_refresh_space(source_path, part_idx, driver_offset, old_size, len(target_driver))
    output_path.parent.mkdir(parents=True, exist_ok=True)
    created = False
    try:
        _clone_or_copy_media(source_path, output_path, force=force)
        created = True
        if changed:
            with output_path.open("r+b") as dst:
                # The general APM writers clear unused descriptors and processor
                # padding. Preserve private fields on copy-only layouts.
                dst.seek(driver_offset)
                dst.write(target_driver.ljust(old_size, b"\0"))
                dst.seek(apm.DDM_DRVR_TAB + 4)
                dst.write(struct.pack(">H", len(target_driver) // BS))
                dst.seek(part_idx * BS + apm.PM_BOOT_SIZE)
                dst.write(struct.pack(">I", len(target_driver)))
                dst.seek(part_idx * BS + apm.PM_BOOT_CKSUM)
                dst.write(struct.pack(">I", apm.boot_cksum(target_driver)))
                dst.flush()
                os.fsync(dst.fileno())
        _idx, _off, _size, verified = _generated_driver_location(output_path)
        if hashlib.sha256(verified).hexdigest() != target_hash:
            raise MediaError("refreshed driver did not verify after write")
    except FileExistsError as exc:
        raise MediaError(f"output exists: {output_path} (pass --force to replace it)") from exc
    except Exception:
        if created:
            try:
                output_path.unlink()
            except OSError:
                pass
        raise
    return DriverRefresh(source_hash, target_hash, changed, output_path)


def _open_output(path: Path, force: bool):
    path.parent.mkdir(parents=True, exist_ok=True)
    return path.open("wb" if force else "xb")


def wrap(source: str | os.PathLike[str], output: str | os.PathLike[str], *,
         writable: bool = False, force: bool = False) -> tuple[MediaInfo, Path]:
    """Stream the source's boot HFS into a persistent donor-free ATA container."""
    info = inspect(source)
    destination = Path(output).expanduser().resolve()
    if destination == info.path:
        raise MediaError("output must differ from the source (the source is never modified)")

    prefix = apm.synthetic_apm_prefix(
        info.hfs_blocks, ata_driver.driver_image(), writable=writable, name=info.volume,
        exact_ddm_count=(info.kind == "apm-hfsplus-data"))
    remaining = info.hfs_blocks * BS
    source_remaining = min(remaining, info.size - info.hfs_start * BS)
    created = False
    try:
        with info.path.open("rb") as src, _open_output(destination, force) as dst:
            created = True
            dst.write(prefix)
            src.seek(info.hfs_start * BS)
            while source_remaining:
                chunk = src.read(min(1024 * 1024, source_remaining))
                if not chunk:
                    raise MediaError("source ended inside its declared HFS partition")
                dst.write(chunk)
                source_remaining -= len(chunk)
                remaining -= len(chunk)
            if remaining:
                dst.write(b"\0" * remaining)
            dst.write(b"\0" * (16 * BS))
    except FileExistsError as exc:
        raise MediaError(f"output exists: {destination} (pass --force to replace it)") from exc
    except Exception:
        if created:
            try:
                destination.unlink()
            except OSError:
                pass
        raise
    return info, destination


def graft(media: str | os.PathLike[str], target: str | os.PathLike[str] | None,
          output: str | os.PathLike[str], *,
          target_size: int | None = None,
          target_name: str | None = None, force: bool = False) -> tuple[MediaInfo, int, int]:
    """Wrap `media` for faithful ATA boot (unless it already is one) and graft `target`
    onto the SAME disk as an additional writable Apple_HFS partition -- one ATA device,
    two partitions, for a single-device installer + fresh-target-disk boot (#446). This
    sidesteps the separate ATA-slave-device path entirely (which does not yet complete a
    real transfer; see dev_dbdma.h).

    `target` need not be formatted -- a blank hardfile from `create_blank` grafts fine and
    the guest's own Disk Init package presents the normal "initialize this disk?" dialog
    for it, exactly as it would for real unformatted media.

    `target` may be omitted (None) in favour of `target_size` (bytes): a blank hardfile of
    that size is created and grafted in one step -- #445's "one command" on-ramp, so a
    caller doesn't need a separate `create_blank` call and a throwaway file to clean up.

    Returns (source MediaInfo, source partition index, target partition index) so the
    caller can construct both OFCI bootpaths (installer vs. the freshly-installed system).
    """
    if (target is None) == (target_size is None):
        raise MediaError("graft needs exactly one of target= or target_size=")

    info = inspect(media)
    destination = Path(output).expanduser().resolve()

    tmp_target_dir: str | None = None
    if target is None:
        tmp_target_dir = tempfile.mkdtemp(prefix="sheep-graft-target-")
        target_path = create_blank(Path(tmp_target_dir) / "target.dsk", size=target_size,
                                    force=True)
    else:
        target_path = Path(target).expanduser().resolve()
    try:
        if destination in (info.path, target_path):
            raise MediaError("output must differ from both the source media and the target")

        if info.profile_ready:
            base = info.path.read_bytes()
        else:
            tmp_dir = tempfile.mkdtemp(prefix="sheep-graft-base-")
            try:
                tmp_path = Path(tmp_dir) / "base.dsk"
                wrap(info.path, tmp_path, writable=False, force=True)
                base = tmp_path.read_bytes()
            finally:
                shutil.rmtree(tmp_dir, ignore_errors=True)

        target_bytes = target_path.read_bytes()
    finally:
        if tmp_target_dir is not None:
            shutil.rmtree(tmp_target_dir, ignore_errors=True)

    try:
        out, target_idx = apm.graft_hfs(base, target_bytes, writable=True,
                                         name=target_name, reuse_free=True)
    except ValueError as exc:
        raise MediaError(str(exc)) from exc

    try:
        with _open_output(destination, force) as dst:
            dst.write(out)
    except FileExistsError as exc:
        raise MediaError(f"output exists: {destination} (pass --force to replace it)") from exc

    # profile-ready inputs keep their own partition index; freshly-wrapped ones always land
    # on the synthetic container's boot partition (6).
    source_idx = info.partition_index if info.profile_ready and info.partition_index else 6
    return info, source_idx, target_idx


def clone_or_wrap_for_boot(source: str | os.PathLike[str],
                           output: str | os.PathLike[str], *,
                           preserve_ata6: bool = False) -> tuple[MediaInfo, str]:
    """Prepare a disposable writable host file while preserving guest lock metadata."""
    info = inspect(source)
    destination = Path(output)
    # Ordinary prepared ATA6 boots must keep their real partition geometry and
    # guest writability. The historical explicit-profile adapter still normalizes
    # other inputs to locked partition 6; this opt-in does not qualify bare volumes.
    if preserve_ata6 and (not info.ata_ready or info.partition_index != 6):
        raise MediaError("preserve_ata6 requires a prepared ATA image at partition 6")
    if info.profile_ready or preserve_ata6:
        # Imported here to keep this data module usable outside the CLI.
        import shutil
        shutil.copy2(info.path, destination)
        return info, ("copied prepared ATA6 image without changing guest lock metadata"
                      if preserve_ata6 else "copied profile-ready ATA image")
    wrap(info.path, destination, writable=False)
    if info.ata_ready:
        return info, "normalized ATA image to locked HFS partition 6"
    return info, "generated locked ATA wrapper"


def parse_size(text: str) -> int:
    raw = text.strip().lower()
    multiplier = 1
    for suffix, value in (("gib", 1024 ** 3), ("gb", 1000 ** 3), ("g", 1024 ** 3),
                          ("mib", 1024 ** 2), ("mb", 1000 ** 2), ("m", 1024 ** 2),
                          ("kib", 1024), ("kb", 1000), ("k", 1024)):
        if raw.endswith(suffix):
            raw, multiplier = raw[:-len(suffix)], value
            break
    try:
        size = int(raw) * multiplier
    except ValueError as exc:
        raise MediaError(f"invalid size '{text}' (examples: 100M, 1G)") from exc
    if not MIN_BLANK_BYTES <= size <= MAX_BLANK_BYTES:
        raise MediaError(f"size must be between 800K and {MAX_BLANK_BYTES >> 30}G for an HFS+ hardfile")
    return size


def create_blank(output: str | os.PathLike[str], *, size: int = DEFAULT_BLANK_BYTES,
                 force: bool = False) -> Path:
    """Create a sparse, unformatted hardfile for Mac OS to initialise."""
    if not MIN_BLANK_BYTES <= size <= MAX_BLANK_BYTES:
        raise MediaError(f"size must be between 800K and {MAX_BLANK_BYTES >> 30}G for an HFS+ hardfile")
    destination = Path(output).expanduser().resolve()
    try:
        with _open_output(destination, force) as fp:
            fp.seek(size - 1)
            fp.write(b"\0")
    except FileExistsError as exc:
        raise MediaError(f"output exists: {destination} (pass --force to replace it)") from exc
    return destination
