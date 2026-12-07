#!/usr/bin/env python3
"""Fail-closed parser for the Classic Mac OS File Mapping probe receipt."""

from __future__ import annotations

import argparse
from pathlib import Path


STATUS_FIELDS = (
    "process", "page_err", "flmp_err", "vm_err", "create", "open_write",
    "write", "close_write",
    "mapped_open", "map", "unmap", "mapped_close", "reopen", "read", "close_read",
)
REQUIRED_FIELDS = set(STATUS_FIELDS) | {
    "verdict", "stage", "page", "flmp_raw", "vm_raw",
    "expected_len", "view_len", "delete_data", "boundary", "boundary_ok",
    "expected_hash", "mapped_hash", "ordinary_hash",
}


class ReceiptError(ValueError):
    pass


def parse_receipt(text: str) -> dict[str, object]:
    line = text.replace("\r", "\n").strip()
    if "\n" in line:
        raise ReceiptError("receipt must contain exactly one non-empty line")
    words = line.split()
    if not words or words[0] != "FMAP1":
        raise ReceiptError("missing FMAP1 marker")
    raw: dict[str, str] = {}
    for word in words[1:]:
        if "=" not in word:
            raise ReceiptError(f"malformed field: {word}")
        key, value = word.split("=", 1)
        if not key or not value or key in raw:
            raise ReceiptError(f"invalid or duplicate field: {key}")
        raw[key] = value
    missing = REQUIRED_FIELDS - raw.keys()
    if missing:
        raise ReceiptError("missing fields: " + ", ".join(sorted(missing)))
    if raw["verdict"] not in {"PASS", "FAIL"}:
        raise ReceiptError("invalid verdict")

    parsed: dict[str, object] = dict(raw)
    decimal = set(STATUS_FIELDS) | {
        "page", "expected_len", "view_len",
        "delete_data", "boundary_ok",
    }
    hexadecimal = {"flmp_raw", "vm_raw", "expected_hash", "mapped_hash", "ordinary_hash"}
    try:
        for key in decimal:
            parsed[key] = int(raw[key], 10)
        for key in hexadecimal:
            parsed[key] = int(raw[key], 16)
        boundary = tuple(int(part, 16) for part in raw["boundary"].split(","))
    except ValueError as exc:
        raise ReceiptError(f"invalid numeric field: {exc}") from exc
    if len(boundary) != 7 or any(value < 0 or value > 255 for value in boundary):
        raise ReceiptError("boundary must contain seven bytes")
    parsed["boundary"] = boundary

    if raw["verdict"] == "PASS":
        nonzero = [key for key in STATUS_FIELDS if parsed[key] != 0]
        if nonzero:
            raise ReceiptError("PASS has failing status: " + ", ".join(nonzero))
        # The producer returns before mapping when either selector fails or its
        # required capability is absent. Other bits remain opaque: these masks
        # do not establish the acceptance journey's independent full VM state.
        if any(not 0 <= parsed[key] <= 0xFFFFFFFF for key in ("flmp_raw", "vm_raw")):
            raise ReceiptError("PASS has attributes outside the 32-bit producer range")
        if parsed["flmp_raw"] & 1 != 1 or parsed["vm_raw"] & 9 != 9:
            raise ReceiptError("PASS lacks required File Mapping capabilities")
        if parsed["delete_data"] not in (0, -43):
            raise ReceiptError("PASS has failing fixture deletion status")
        if parsed["boundary_ok"] != 1:
            raise ReceiptError("PASS has failed boundary check")
        if (not 512 <= parsed["page"] <= 1048576
                or parsed["expected_len"] != 3 * parsed["page"]):
            raise ReceiptError("PASS has invalid page/length contract")
        if parsed["view_len"] != parsed["expected_len"]:
            raise ReceiptError("PASS has mismatched view length")
        page = parsed["page"]
        offsets = (0, page - 1, page, page + 1, 2 * page - 1, 2 * page, 3 * page - 1)
        expected_boundary = tuple(((offset * 131) + 17) & 0xFF for offset in offsets)
        if parsed["boundary"] != expected_boundary:
            raise ReceiptError("PASS has incorrect boundary bytes")
        if raw["stage"] != "complete":
            raise ReceiptError("PASS stage is not complete")
        # Equality alone accepts three identical invented hashes. Recompute the
        # producer's FNV-1a32 pattern independently of every reported digest.
        # The page bound above caps this host work at three MiB; this verifies
        # receipt consistency, not guest execution or fresh-run provenance.
        expected_hash = 2166136261
        for offset in range(parsed["expected_len"]):
            expected_hash = ((expected_hash ^ (((offset * 131) + 17) & 0xFF))
                             * 16777619) & 0xFFFFFFFF
        if any(parsed[key] != expected_hash
               for key in ("expected_hash", "mapped_hash", "ordinary_hash")):
            raise ReceiptError("PASS has incorrect fixture hashes")
    return parsed


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("receipt", type=Path)
    args = parser.parse_args()
    try:
        receipt = parse_receipt(args.receipt.read_text(encoding="ascii"))
    except (OSError, UnicodeError, ReceiptError) as exc:
        parser.error(str(exc))
    print(f"{receipt['verdict']} stage={receipt['stage']} page={receipt['page']}")
    return 0 if receipt["verdict"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
