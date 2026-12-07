#!/usr/bin/env python3
"""Decode a coherent #888 Deus Ex SFX queue capsule without inventing state.

The teardown predicate examines only byte zero of each 0x20-byte record.  This
tool therefore calls records with a nonzero first byte writer candidates and
reports other nonzero payload bytes separately; payload residue alone cannot
explain the observed wait.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any


ENTRY_COUNT = 350
ENTRY_STRIDE = 0x20
MAX_TRACE_REGIONS = 4
KNOWN_OPCODES = {
    1: "PlaySFX",
    2: "NoteCut",
    8: "SetSFXAll",
}


class CapsuleError(ValueError):
    """The artifact cannot support a queue-content claim."""


def _u32(value: Any, field: str) -> int:
    if isinstance(value, bool):
        raise CapsuleError(f"{field} must be a 32-bit integer")
    try:
        parsed = int(value, 0) if isinstance(value, str) else int(value)
    except (TypeError, ValueError) as exc:
        raise CapsuleError(f"{field} must be a 32-bit integer") from exc
    if not 0 <= parsed <= 0xFFFFFFFF:
        raise CapsuleError(f"{field} is outside the 32-bit guest address space")
    return parsed


def decode_capsule(capsule: Any) -> dict[str, Any]:
    if not isinstance(capsule, dict):
        raise CapsuleError("capsule root must be an object")
    if capsule.get("state") != "frozen":
        raise CapsuleError("capsule state is not frozen")
    if capsule.get("queue_valid") is not True:
        raise CapsuleError("queue_valid is not true; no queue bytes may be inferred")

    queue_base = _u32(capsule.get("queue_base"), "queue_base")
    queue_end = queue_base + ENTRY_COUNT * ENTRY_STRIDE
    if queue_end > 0x100000000:
        raise CapsuleError("queue range wraps the 32-bit guest address space")

    records = capsule.get("queue_records")
    if not isinstance(records, list) or len(records) != ENTRY_COUNT:
        raise CapsuleError(f"queue_records must contain exactly {ENTRY_COUNT} entries")

    decoded: list[bytes | None] = [None] * ENTRY_COUNT
    for record in records:
        if not isinstance(record, dict):
            raise CapsuleError("every queue record must be an object")
        index = record.get("index")
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < ENTRY_COUNT:
            raise CapsuleError("queue record index is missing or out of range")
        if decoded[index] is not None:
            raise CapsuleError(f"duplicate queue record index {index}")
        raw_hex = record.get("hex")
        if not isinstance(raw_hex, str) or len(raw_hex) != ENTRY_STRIDE * 2:
            raise CapsuleError(f"queue record {index} must contain exactly 0x20 bytes")
        try:
            raw = bytes.fromhex(raw_hex)
        except ValueError as exc:
            raise CapsuleError(f"queue record {index} contains invalid hex") from exc
        if len(raw) != ENTRY_STRIDE:
            raise CapsuleError(f"queue record {index} must contain exactly 0x20 bytes")
        decoded[index] = raw

    probe = capsule.get("probe")
    if isinstance(probe, dict) and probe.get("captured"):
        r4 = _u32(probe.get("r4"), "probe.r4")
        ea = _u32(probe.get("ea"), "probe.ea")
        if r4 % ENTRY_STRIDE or r4 >= ENTRY_COUNT * ENTRY_STRIDE:
            raise CapsuleError("captured probe.r4 is not a queue-record offset")
        if ea != queue_base + r4:
            raise CapsuleError("captured probe EA does not agree with queue_base + r4")

    candidates = []
    payload_only = []
    all_zero = 0
    for index, maybe_raw in enumerate(decoded):
        assert maybe_raw is not None
        raw = maybe_raw
        nonzero_offsets = [offset for offset, value in enumerate(raw) if value]
        if raw[0]:
            ea = queue_base + index * ENTRY_STRIDE
            candidates.append({
                "index": index,
                "opcode": raw[0],
                "opcode_name": KNOWN_OPCODES.get(raw[0], "unknown"),
                "opcode_ea": f"0x{ea:08x}",
                "trace_region": f"0x{ea:08x}:0x1",
                "nonzero_offsets": nonzero_offsets,
                "hex": raw.hex(),
            })
        elif nonzero_offsets:
            payload_only.append({
                "index": index,
                "nonzero_offsets": nonzero_offsets,
                "hex": raw.hex(),
            })
        else:
            all_zero += 1

    regions = [candidate["trace_region"] for candidate in candidates]
    batches = [regions[i:i + MAX_TRACE_REGIONS]
               for i in range(0, len(regions), MAX_TRACE_REGIONS)]
    return {
        "verdict": "retained-opcode-candidates" if candidates else "no-retained-opcode",
        "queue_base": f"0x{queue_base:08x}",
        "entry_count": ENTRY_COUNT,
        "entry_stride": f"0x{ENTRY_STRIDE:x}",
        "candidate_count": len(candidates),
        "candidates": candidates,
        "payload_only_count": len(payload_only),
        "payload_only_records": payload_only,
        "all_zero_count": all_zero,
        "trace_region_batches": [",".join(batch) for batch in batches],
        "address_scope": (
            "guest EAs are exact for this frozen run only; CFM heap relocation requires "
            "the queue base to be revalidated before a later boot uses them"
        ),
    }


def _print_text(summary: dict[str, Any]) -> None:
    print(
        f"SFX_POSTMORTEM verdict={summary['verdict']} "
        f"queue_base={summary['queue_base']} candidates={summary['candidate_count']} "
        f"payload_only={summary['payload_only_count']} zero={summary['all_zero_count']}"
    )
    for candidate in summary["candidates"]:
        print(
            f"candidate slot={candidate['index']} opcode=0x{candidate['opcode']:02x} "
            f"name={candidate['opcode_name']} ea={candidate['opcode_ea']} "
            f"region={candidate['trace_region']}"
        )
    for number, regions in enumerate(summary["trace_region_batches"], 1):
        print(f"trace_batch={number} NS_M18_TRACEDB_REGIONS={regions}")
    print(f"CAUTION: {summary['address_scope']}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Decode a deus-ex-sfx-postmortem.json queue capsule")
    parser.add_argument("artifact", type=Path)
    parser.add_argument("--json", action="store_true", help="emit the summary as JSON")
    args = parser.parse_args(argv)
    try:
        capsule = json.loads(args.artifact.read_text())
        summary = decode_capsule(capsule)
    except (OSError, json.JSONDecodeError, CapsuleError) as exc:
        print(f"SFX_POSTMORTEM REFUSED: {exc}", file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(summary, indent=2, sort_keys=True))
    else:
        _print_text(summary)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
