"""Read and cache the exact supported ROM on a NewWorld boot volume.

This product path selects the blessed System Folder, never an English filename
or a staged global ROM. HFS+ resolves bounded catalog/data-fork overflow records
without changing the primary-only diagnostic receipt reader.
"""
from __future__ import annotations

import hashlib
import os
import stat
import struct
import sys
import tempfile
from pathlib import Path

_DIAG_DIR = str(Path(__file__).resolve().parents[1] / "diagnostics")
if _DIAG_DIR not in sys.path:
    sys.path.insert(0, _DIAG_DIR)

import ns_hfs_disk_receipt as plus
from . import assets, hfs, hfsplus_rom


class RomMediaError(ValueError):
    pass


MAX_ROM_BYTES = 4 * 1024 * 1024
MAX_CATALOG_BYTES = 64 * 1024 * 1024
# Product identities only; registered research assets are deliberately excluded.
# A matched source still needs runtime decoded-identity/patch-plan admission.
SUPPORTED_ASSETS = {
    "rom-newworld-921": "v02.24",
    "rom-newworld": "v02.27",
    "rom-newworld-881": "v02.27",
    "rom-newworld-922": "v02.28",
    "rom-newworld-922-1021": "v02.28",
}
# Only 9.2.2 with its own exact v02.28 ROM is the supported product path.
# Other admitted identities are best effort; matching bytes does not establish
# an OS/ROM pairing, installation or lifecycle. Never admit research containers.
AUTOMATIC_ASSETS = frozenset({
    "rom-newworld-921",
    "rom-newworld",
    "rom-newworld-881",
    "rom-newworld-922",
    "rom-newworld-922-1021",
})
DEFAULT_CACHE = Path.home() / "Library/Caches/SheepStation/roms"


def _one(matches, blessed):
    if not blessed:
        raise RomMediaError("The volume has no blessed System Folder; choose bootable NewWorld media.")
    selected = [entry for entry in matches if entry[0] == blessed]
    if len(selected) != 1:
        raise RomMediaError(
            f"Expected one tbxi/chrp ROM in the blessed System Folder, found {len(selected)}. "
            "Choose bootable supported media or explicitly supply a supported ROM.")
    return selected[0]


# Common archive magic bytes checked before the whole-sector size check so a
# user who selects a downloaded archive (even renamed to .iso) gets an accurate
# refusal instead of a generic sector-alignment error. None of these collide
# with Apple partition maps ('ER') or HFS/HFS+ boot blocks ('LK' / zeroed).
_ARCHIVE_SIGNATURES = (
    ((b"PK\x03\x04", b"PK\x05\x06", b"PK\x07\x08"), "compressed ZIP archive"),
    ((b"7z\xbc\xaf\x27\x1c",), "compressed 7z archive"),
    ((b"Rar!\x1a\x07",), "compressed RAR archive"),
    ((b"StuffIt!",), "compressed StuffIt X archive"),
    ((b"SIT!", b"StuffIt "), "compressed StuffIt archive"),
    ((b"\x1f\x8b\x08",), "compressed gzip archive"),
    ((b"\xfd7zXZ\x00",), "compressed XZ archive"),
)


def _detect_archive_format(reader, size: int) -> str | None:
    reader.fp.seek(0)
    head = reader.fp.read(512)
    for prefixes, label in _ARCHIVE_SIGNATURES:
        if head.startswith(prefixes):
            return label
    if head.startswith(b"BZh") and len(head) >= 4 and head[3:4] in b"123456789":
        # UDBZ-compressed UDIF .dmg files can also start with a bzip2 stream at
        # offset 0; exclude them by checking for the 512-byte 'koly' trailer.
        if size >= 512:
            # Seek by absolute offset from the stat'd size so a file that
            # shrinks below 512 bytes concurrently cannot trigger EINVAL.
            reader.fp.seek(size - 512)
            if reader.fp.read(4) == b"koly":
                return None
        return "compressed bzip2 archive"
    if (len(head) >= 263 and head[:2] not in (b"ER", b"LK")
            and head[257:263] in (b"ustar\x00", b"ustar ")):
        return "tar archive"
    return None


def _snapshot(value):
    return (value.st_dev, value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns)


def extract(source: Path, partition: int | None = None):
    source = Path(source).expanduser().resolve(strict=True)
    before = source.stat()
    if not stat.S_ISREG(before.st_mode):
        raise RomMediaError("ROM discovery needs a whole-sector regular disk image.")
    reader = plus.Reader(source)
    try:
        if _snapshot(os.fstat(reader.fp.fileno())) != _snapshot(before):
            raise RomMediaError("The source media changed before ROM discovery.")
        archive = _detect_archive_format(reader, before.st_size)
        if archive:
            raise RomMediaError(
                f"The selected file is a {archive}, not a disk image. "
                "Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg)."
            )
        if before.st_size < 1536 or before.st_size % 512:
            raise RomMediaError("ROM discovery needs a whole-sector regular disk image.")
        if reader.read(0, 2) == b"ER":
            # Optical DDMs describe 2 KiB transport blocks while their APM
            # records and partition geometry remain in 512-byte sectors.
            first = reader.read(512, 512, "partition map")
            count = plus.be32(first, 4)
            if first[:2] != b"PM" or not 1 <= count <= min(4096, reader.size // 512 - 1):
                raise RomMediaError("Invalid Apple partition map.")
            partitions, spans = [], []
            for index in range(1, count + 1):
                entry = reader.read(index * 512, 512, "partition map entry")
                if entry[:2] != b"PM" or plus.be32(entry, 4) != count:
                    raise RomMediaError("Inconsistent Apple partition map.")
                start, blocks = plus.be32(entry, 8), plus.be32(entry, 12)
                kind = plus.cstr(entry[48:80])
                if kind in ("Apple_HFS", "Apple_partition_map"):
                    plus.checked_span(start, blocks, reader.size // 512, "APM partition")
                if not blocks and kind in ("Apple_HFS", "Apple_partition_map"):
                    raise RomMediaError("Empty boot or map partition entry.")
                if index == 1 and (kind != "Apple_partition_map" or start != 1 or blocks < count):
                    raise RomMediaError("Invalid Apple partition map self-entry.")
                if index != 1 and kind == "Apple_partition_map":
                    raise RomMediaError("Duplicate Apple partition map self-entry.")
                if blocks:
                    spans.append((start, start + blocks, index,
                                  kind in ("Apple_HFS", "Apple_partition_map")))
                if kind == "Apple_HFS":
                    partitions.append({"index": index, "start": start, "blocks": blocks})
            # Protect every boot candidate and the map from aliased bytes, even
            # with an explicit selector. Retail optical maps contain empty inert
            # entries, trailing free-space overhang and overlapping driver/patch
            # descriptors; their opaque payloads are never read or used as ROM
            # selection authorities. HFS/map bounds always use the stored file,
            # never DDM advertised capacity. This checks discovery authorities, not
            # whole-map consistency or which partition the guest will boot.
            furthest_any, furthest_authority = (0, 0), (0, 0)
            for start, end, index, authority in sorted(spans):
                previous_end, previous_index = furthest_any if authority else furthest_authority
                if start < previous_end:
                    raise RomMediaError(
                        f"Overlapping Apple partition map entries {previous_index} and {index}.")
                if end > furthest_any[0]:
                    furthest_any = (end, index)
                if authority and end > furthest_authority[0]:
                    furthest_authority = (end, index)
            if partition is not None:
                partitions = [part for part in partitions if part["index"] == partition]
            if len(partitions) != 1:
                raise RomMediaError("ROM discovery requires one unambiguous Apple_HFS boot partition. "
                                    "Select its partition or explicitly supply a supported ROM.")
            part = partitions[0]
        else:
            if partition is not None:
                raise RomMediaError("A boot partition was selected on media without an Apple partition map.")
            part = {"index": None, "start": 0, "blocks": before.st_size // 512}
        base = part["start"] * 512
        head = reader.read(base + 1024, 512)
        is_plus = head[:2] in (b"H+", b"HX") or (
            head[:2] == b"BD" and head[124:126] in (b"H+", b"HX"))
        if is_plus:
            volume = hfsplus_rom.RomVolume(reader, part["start"], part["blocks"])
            if volume.catalog.logical_size > MAX_CATALOG_BYTES:
                raise RomMediaError("The HFS+ catalog exceeds the bounded ROM discovery limit.")
            # TN1150 finderInfo[3] is the Mac OS 8/9 System Folder;
            # finderInfo[0] can select another startup folder on dual-boot disks.
            blessed = struct.unpack_from(">I", reader.read(volume.base + 1024, 512), 92)[0]
            candidates = []
            for item in volume.catalog_inventory():
                if item["type"] != "file":
                    continue
                raw = item["recordSpan"].raw
                key_len = struct.unpack_from(">H", raw)[0]
                value = 2 + key_len + (key_len & 1)
                if raw[value + 48:value + 56] == b"tbxichrp":
                    candidates.append((item["parentCNID"], item, value))
            _, node, value = _one(candidates, blessed)
            fork = hfsplus_rom.parse_fork(node["recordSpan"].raw, value + 88)
            if not 0 < fork.logical_size <= MAX_ROM_BYTES:
                raise RomMediaError("The ROM data fork has an invalid or unsupported size.")
            fork = volume.resolve_fork(fork, node["cnid"])
            data = volume.read_fork(fork, "ROM data fork")
            location = node["path"]
            filesystem = "hfsplus"
        else:
            volume = hfs.HfsVolume(reader.fp, base=base, size=part["blocks"] * 512)
            if max(volume.ct_fl_size, volume.xt_fl_size) > MAX_CATALOG_BYTES:
                raise RomMediaError("The HFS catalog exceeds the bounded ROM discovery limit.")
            candidates = [(entry.parent, entry) for entry in
                          volume.find_files(file_type=b"tbxi", creator=b"chrp")]
            _, node = _one(candidates, volume.blessed)
            if not 0 < node.dlen <= MAX_ROM_BYTES:
                raise RomMediaError("The ROM data fork has an invalid or unsupported size.")
            # HFS read_fork reads full allocation runs before trimming. The ROM's
            # logical-size bound does not bound those runs on crafted media;
            # logical chunks retain overflow support without reading padding.
            data = b"".join(volume.iter_fork_chunks(node, chunk_size=1024 * 1024))
            location = ":".join(volume.path_of(node))
            filesystem = "hfs"
        if (_snapshot(os.fstat(reader.fp.fileno())) != _snapshot(before)
                or _snapshot(source.stat()) != _snapshot(before)):
            raise RomMediaError("The source media changed during ROM discovery; retry while stopped.")
    except plus.ReceiptError as exc:
        raise RomMediaError(f"Cannot read the boot media's HFS+ ROM: {exc}") from exc
    finally:
        reader.close()
    return data, {"source_path": str(source), "source_size": before.st_size,
                  "source_mtime_ns": before.st_mtime_ns, "filesystem": filesystem,
                  "catalog_path": location,
                  # Outer partition geometry uses bytes in the source image,
                  # never the embedded HFS+ base or DDM transport block units.
                  "partition_index": part["index"],
                  "partition_offset_bytes": part["start"] * 512,
                  "partition_size_bytes": part["blocks"] * 512,
                  "source_device": before.st_dev, "source_inode": before.st_ino,
                  "source_ctime_ns": before.st_ctime_ns}


def _identity(data, provenance):
    specs, _ = assets.load_manifest()
    digest = hashlib.sha256(data).hexdigest()
    md5 = hashlib.md5(data).hexdigest()
    matches = [(specs[name], family) for name, family in SUPPORTED_ASSETS.items()
               if name in specs and len(data) == specs[name].size and md5 == specs[name].md5]
    if len(matches) != 1:
        raise RomMediaError(
            f"Unsupported or ambiguous NewWorld ROM (MD5 {md5}). "
            "Use Mac OS 9.2.2 media with its v02.28 ROM, or explicitly supply an admitted "
            "v02.24, v02.27 or v02.28 ROM. No separately staged ROM was substituted.")
    spec, family = matches[0]
    return data, {**provenance, "sha256": digest, "md5": md5,
                  "family": family, "asset": spec.name}


def identify(source: Path, partition: int | None = None, *, allowed_assets=None):
    try:
        data, provenance = extract(source, partition)
        data, provenance = _identity(data, provenance)
        if provenance["asset"] not in AUTOMATIC_ASSETS:
            raise RomMediaError(
                f"Automatic boot-media ROM selection is not yet qualified for {provenance['family']}. "
                "Use Mac OS 9.2.2 media with its v02.28 ROM, or choose the optional "
                "supported manual ROM override. No separately staged ROM was substituted.")
        # A consumer may allow fewer identities than the best-effort product set. Intersect after identity admission but before cache writes:
        # the GUI set must not silently open a narrower caller. Ordinary
        # copied ATA admission separately requires preserving physical geometry.
        # This restriction cannot grant an identity outside the exact admitted set.
        if allowed_assets is not None and provenance["asset"] not in allowed_assets:
            families = sorted(SUPPORTED_ASSETS[name] for name in
                              AUTOMATIC_ASSETS.intersection(allowed_assets)
                              if name in SUPPORTED_ASSETS)
            remedy = " or ".join(families) or "an admitted"
            raise RomMediaError(
                f"Automatic boot-media ROM selection for this consumer is not yet qualified for {provenance['family']}. "
                f"Use {remedy} boot media, an explicit pinned --profile, or a validated "
                "manual --rom override. No separately staged ROM was substituted.")
        return data, provenance
    except (OSError, assets.ManifestError, hfs.HfsError, plus.ReceiptError, struct.error, UnicodeError) as exc:
        raise RomMediaError(f"Cannot read the boot media's ROM: {exc}") from exc


def identify_file(source: Path):
    """Validate an explicit override by the same product identity contract."""
    try:
        source = Path(source).expanduser().resolve(strict=True)
        before = source.stat()
        if not stat.S_ISREG(before.st_mode) or not 0 < before.st_size <= MAX_ROM_BYTES:
            raise RomMediaError("The ROM override must be a regular file of at most 4 MiB.")
        with source.open("rb") as stream:
            if _snapshot(os.fstat(stream.fileno())) != _snapshot(before):
                raise RomMediaError("The ROM override changed before reading.")
            data = stream.read(MAX_ROM_BYTES + 1)
            if (_snapshot(os.fstat(stream.fileno())) != _snapshot(before)
                    or _snapshot(source.stat()) != _snapshot(before)):
                raise RomMediaError("The ROM override changed during reading; retry while stopped.")
        return _identity(data, {"source_path": str(source), "source_size": before.st_size,
                               "source_mtime_ns": before.st_mtime_ns,
                               "filesystem": "rom-file", "catalog_path": "",
                               "partition_index": None, "partition_offset_bytes": None,
                               "partition_size_bytes": None, "source_device": before.st_dev,
                               "source_inode": before.st_ino, "source_ctime_ns": before.st_ctime_ns})
    except (OSError, assets.ManifestError) as exc:
        raise RomMediaError(f"Cannot read the ROM override: {exc}") from exc


def resolve(source: Path, cache_dir: Path | None = None, partition: int | None = None, *, allowed_assets=None):
    return _cache(*identify(source, partition, allowed_assets=allowed_assets), cache_dir)


def resolve_file(source: Path, cache_dir: Path | None = None):
    return _cache(*identify_file(source), cache_dir)


def _cache(data, provenance, cache_dir):
    digest = provenance["sha256"]
    try:
        cache = Path(cache_dir or DEFAULT_CACHE).expanduser().resolve()
        cache.mkdir(parents=True, exist_ok=True)
        destination = cache / f"{digest}.rom"
        if destination.exists() or destination.is_symlink():
            if destination.is_symlink() or destination.stat().st_size != len(data):
                raise RomMediaError(f"Invalid ROM cache entry: {destination}; remove it and retry.")
            if hashlib.sha256(destination.read_bytes()).hexdigest() != digest:
                raise RomMediaError(f"Corrupt ROM cache entry: {destination}; remove it and retry.")
        else:
            # Unique staging files and atomic publication prevent a parallel reader
            # from opening partial ROM bytes. Only the cache is ever written.
            fd, temporary = tempfile.mkstemp(prefix=".rom-", dir=cache)
            try:
                with os.fdopen(fd, "wb") as output:
                    output.write(data)
                    output.flush()
                    os.fsync(output.fileno())
                os.replace(temporary, destination)
            finally:
                Path(temporary).unlink(missing_ok=True)
        return {**provenance, "path": str(destination)}
    except OSError as exc:
        raise RomMediaError(f"Cannot cache the boot media's ROM: {exc}") from exc
