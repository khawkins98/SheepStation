"""Layer-1 offline fork replacement on a private HFS+ disk clone; nothing is mounted on the host."""
from __future__ import annotations

from pathlib import Path
import struct
import sys

TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import ns_hfs_disk_receipt as hfsplus  # noqa: E402

HEADER_FREE_BLOCKS = 48         # HFSPlusVolumeHeader.freeBlocks
RECORD_FORKS = (88, 168)        # HFSPlusCatalogFile.dataFork, .resourceFork


def macbinary_forks(raw: bytes) -> tuple[bytes, bytes]:
    """The data and resource forks of a MacBinary file."""
    if len(raw) < 128 or raw[0] or not 1 <= raw[1] <= 63 or raw[74]:
        raise ValueError("not a MacBinary file")
    data_size, rsrc_size = struct.unpack_from(">II", raw, 83)
    rsrc_at = 128 + (data_size + 127) // 128 * 128
    data, rsrc = raw[128:128 + data_size], raw[rsrc_at:rsrc_at + rsrc_size]
    if (len(data), len(rsrc)) != (data_size, rsrc_size):
        raise ValueError("truncated MacBinary file")
    return data, rsrc


def replace_forks(clone: Path, path: str, data: bytes, rsrc: bytes) -> None:
    """Replace both forks of the existing file ``path`` in ``clone``.

    Each fork gets one contiguous extent. The name, CNID, Finder info and dates stay as they
    were, so the catalog tree keeps its shape and only one record in it changes. The caller owns
    ``clone``: an interrupted write leaves it damaged.
    """
    reader = hfsplus.Reader(clone)
    try:
        vol = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))[1]
        found = [i for i in vol.catalog_inventory() if i["path"] == path and i["type"] == "file"]
        if len(found) != 1:
            raise ValueError(f"expected one file {path!r}, found {len(found)}")
        item = found[0]
        old = [item["dataFork"], item["resourceFork"]]
        if any(fork["extentCoverage"] != "full" for fork in old):
            raise ValueError(f"{path!r} has extents-overflow records")
        bitmap = bytearray(vol.read_fork(vol.allocation, "allocation bitmap"))
        # One character per block: a run of free blocks is then a substring search.
        used = bytearray("".join(f"{b:08b}" for b in bitmap).encode()[:vol.total_blocks])
        free_before = used.count(b"0")
        for start, count in old[0]["extents"] + old[1]["extents"]:
            used[start:start + count] = b"0" * count

        record = bytearray(item["recordSpan"].raw)
        key_len = hfsplus.be16(record, 0)
        value_at = 2 + key_len + (key_len & 1)
        writes: list[tuple[int, bytes]] = []
        for fork_at, body in zip(RECORD_FORKS, (data, rsrc)):
            count = -(-len(body) // vol.block_size)
            start = used.find(b"0" * count) if count else 0
            if start < 0:
                raise ValueError(f"no run of {count} free blocks for {path!r}")
            used[start:start + count] = b"1" * count
            at = value_at + fork_at
            struct.pack_into(">Q", record, at, len(body))       # clumpSize at +8 is kept
            struct.pack_into(">I", record, at + 12, count)
            record[at + 16:at + 80] = struct.pack(">II", start, count).ljust(64, b"\0")
            writes.append((vol.base + start * vol.block_size,
                           body.ljust(count * vol.block_size, b"\0")))

        for i in range(0, vol.total_blocks, 8):
            bits = used[i:i + 8].decode()
            bitmap[i // 8] = int(bits, 2) << (8 - len(bits))
        for spans, body in (
                (item["recordPhysicalSpans"], bytes(record)),
                (vol.fork_physical_spans(vol.allocation, 0, len(bitmap), "allocation bitmap"),
                 bytes(bitmap))):
            for span in spans:
                size = span["end"] - span["start"]
                writes.append((span["start"], body[:size]))
                body = body[size:]
        free = vol.counters["freeBlocks"] + used.count(b"0") - free_before
        writes.append((vol.vh_sector * hfsplus.SECTOR + HEADER_FREE_BLOCKS, struct.pack(">I", free)))
    finally:
        reader.close()
    with open(clone, "r+b") as fh:
        for offset, body in writes:
            fh.seek(offset)
            fh.write(body)
