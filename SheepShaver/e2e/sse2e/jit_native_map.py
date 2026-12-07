"""Attribute macOS ``sample`` unknown frames to live guest JIT blocks."""
from __future__ import annotations

import bisect
import json
import re
from dataclasses import dataclass
from pathlib import Path


_UNKNOWN = re.compile(
    r"^\s*\+\s+(?P<count>\d+) \?\?\?  \(in <unknown binary>\)  "
    r"\[(?P<address>0x[0-9a-fA-F]+)\]\s*$")


@dataclass(frozen=True)
class NativeBlock:
    start: int
    end: int
    guest_pc: int
    guest_insns: int


def read_map(path: Path) -> tuple[int, bool, list[NativeBlock]]:
    lines = path.read_text().splitlines()
    if not lines or not lines[0].startswith("# generation="):
        raise RuntimeError(f"invalid JIT native map header: {path}")
    header = dict(field.split("=", 1) for field in lines[0][2:].split())
    generation = int(header["generation"])
    address_unique = header.get("address_unique") == "1"
    if not address_unique:
        raise RuntimeError(
            f"JIT native addresses were reused or the map is incomplete: {path}")
    blocks: list[NativeBlock] = []
    for line in lines:
        if not line or line.startswith("#"):
            continue
        start, end, guest_pc, guest_insns = line.split("\t")
        block = NativeBlock(int(start, 16), int(end, 16), int(guest_pc, 16),
                            int(guest_insns))
        if block.end <= block.start:
            raise RuntimeError(f"invalid native range in {path}: {line}")
        blocks.append(block)
    blocks.sort(key=lambda item: item.start)
    for previous, current in zip(blocks, blocks[1:]):
        if previous.end > current.start:
            raise RuntimeError(
                f"overlapping native ranges in {path}: {previous} and {current}")
    return generation, address_unique, blocks


def attribute(sample_path: Path, map_path: Path) -> dict[str, object]:
    generation, address_unique, blocks = read_map(map_path)
    starts = [block.start for block in blocks]
    guest_counts: dict[int, int] = {}
    unknown_samples = 0
    attributed_samples = 0
    unmapped: dict[int, int] = {}
    for line in sample_path.read_text(errors="replace").splitlines():
        match = _UNKNOWN.match(line)
        if match is None:
            continue
        count = int(match.group("count"))
        address = int(match.group("address"), 16)
        unknown_samples += count
        index = bisect.bisect_right(starts, address) - 1
        if index >= 0 and address < blocks[index].end:
            pc = blocks[index].guest_pc
            guest_counts[pc] = guest_counts.get(pc, 0) + count
            attributed_samples += count
        else:
            unmapped[address] = unmapped.get(address, 0) + count
    top = sorted(guest_counts.items(), key=lambda item: (-item[1], item[0]))
    return {
        "schema_version": 1,
        "map_generation": generation,
        "address_unique": address_unique,
        "mapped_records": len(blocks),
        "unknown_samples": unknown_samples,
        "attributed_samples": attributed_samples,
        "coverage_pct": (100.0 * attributed_samples / unknown_samples
                         if unknown_samples else 0.0),
        "top_guest_blocks": [
            {"guest_pc": f"0x{pc:08x}", "samples": count,
             "pct_of_attributed": 100.0 * count / attributed_samples}
            for pc, count in top[:100]
        ],
        "top_unmapped_native": [
            {"native_pc": f"0x{address:x}", "samples": count}
            for address, count in sorted(
                unmapped.items(), key=lambda item: (-item[1], item[0]))[:20]
        ],
    }


def write_attribution(sample_path: Path, map_path: Path, output: Path) -> dict[str, object]:
    result = attribute(sample_path, map_path)
    output.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    return result
