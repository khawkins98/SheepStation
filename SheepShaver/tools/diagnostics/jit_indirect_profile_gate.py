#!/usr/bin/env python3
"""Validate the exact-PC indirect observer with native branch execution."""

from __future__ import annotations

import argparse
import re
from pathlib import Path


PROFILE = re.compile(r"^\[JIT-INDIRECT-PROFILE\] pc=([0-9a-f]{8}) (.+)$", re.MULTILINE)
TARGET = re.compile(
    r"^\[JIT-INDIRECT-TARGET\] pc=([0-9a-f]{8}) rank=1 "
    r"target=([0-9a-f]{8}) hits=(\d+)$",
    re.MULTILINE,
)


def _fields(payload: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    for item in payload.split():
        if "=" not in item:
            raise ValueError(f"malformed indirect-profile field: {item!r}")
        key, value = item.split("=", 1)
        if key in fields:
            raise ValueError(f"duplicate indirect-profile field: {key!r}")
        fields[key] = value
    return fields


def _completed(text: str, label: str) -> None:
    if text.count("NS_TEST_JIT: native execution complete") != 1:
        raise ValueError(f"{label} did not complete exactly one native JIT run")


def verify_control(text: str) -> None:
    """The same native return must run without any default-off output."""
    _completed(text, "control")
    if "[JIT-INDIRECT-" in text:
        raise ValueError("default-off control unexpectedly emitted indirect-profile output")


def verify_native(text: str) -> None:
    """Require one observed native return and one explicit armed-zero site."""
    _completed(text, "native arm")
    if text.count("[JIT-INDIRECT-PROFILE]") != 3:
        raise ValueError("native arm has a missing, duplicate, or malformed profile row")
    if text.count("[JIT-INDIRECT-TARGET]") != 1:
        raise ValueError("native arm has a missing, duplicate, or malformed target row")
    if text.count(
        "[JIT-INDIRECT-PROFILE] armed 2 site(s): 10004000 10004004"
    ) != 1:
        raise ValueError("native arm did not parse the exact two-site set")
    matches = PROFILE.findall(text)
    if len(matches) != 2:
        raise ValueError(f"expected exactly two native report rows, found {len(matches)}")
    reports = {pc: _fields(payload) for pc, payload in matches}
    if set(reports) != {"10004000", "10004004"}:
        raise ValueError(f"unexpected native report sites: {sorted(reports)}")

    live = reports["10004000"]
    expected_live = {
        "shape": "native",
        "opcode": "00000000",
        "hits": "1",
        "opcode_mismatch": "0",
        "pc_changed": "1",
        "fallthrough": "0",
        "same_target_ambiguous": "0",
        "mixed_mode_bail": "0",
        "ctr_low": "1/0/0/0",
        "lr_low": "1/0/0/0",
        "distinct_changed_targets": "1",
        "overflow": "0",
    }
    if live != expected_live:
        raise ValueError(f"native return report mismatch: {live}")

    expected_unseen = {
        "shape": "unseen",
        "opcode": "00000000",
        "hits": "0",
        "opcode_mismatch": "0",
        "pc_changed": "0",
        "fallthrough": "0",
        "same_target_ambiguous": "0",
        "mixed_mode_bail": "0",
        "ctr_low": "0/0/0/0",
        "lr_low": "0/0/0/0",
        "distinct_changed_targets": "0",
        "overflow": "0",
    }
    unseen = reports["10004004"]
    if unseen != expected_unseen:
        raise ValueError(f"armed-zero report mismatch: {unseen}")

    targets = TARGET.findall(text)
    if targets != [("10004000", "10008000", "1")]:
        raise ValueError(f"native target report mismatch: {targets}")


def verify_bridge(text: str) -> None:
    """Require bcctr's interpreter bridge to capture pre-handler CTR/LR."""
    _completed(text, "bridge arm")
    if text.count("[JIT-INDIRECT-PROFILE]") != 2:
        raise ValueError("bridge arm has a missing, duplicate, or malformed profile row")
    if text.count("[JIT-INDIRECT-TARGET]") != 1:
        raise ValueError("bridge arm has a missing, duplicate, or malformed target row")
    if text.count("[JIT-INDIRECT-PROFILE] armed 1 site(s): 10004008") != 1:
        raise ValueError("bridge arm did not parse its exact site")
    reports = PROFILE.findall(text)
    if len(reports) != 1 or reports[0][0] != "10004008":
        raise ValueError(f"unexpected bridge reports: {reports}")
    fields = _fields(reports[0][1])
    expected = {
        "shape": "bridge",
        "opcode": "4e800420",
        "hits": "1",
        "opcode_mismatch": "0",
        "pc_changed": "1",
        "fallthrough": "0",
        "same_target_ambiguous": "0",
        "mixed_mode_bail": "0",
        "ctr_low": "1/0/0/0",
        "lr_low": "1/0/0/0",
        "distinct_changed_targets": "1",
        "overflow": "0",
    }
    if fields != expected:
        raise ValueError(f"bridge report mismatch: {fields}")
    targets = TARGET.findall(text)
    if targets != [("10004008", "10008000", "1")]:
        raise ValueError(f"bridge target report mismatch: {targets}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--control", type=Path, required=True)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--bridge", type=Path, required=True)
    args = parser.parse_args()
    verify_control(args.control.read_text(errors="replace"))
    verify_native(args.native.read_text(errors="replace"))
    verify_bridge(args.bridge.read_text(errors="replace"))
    print("jit-indirect-profile: PASS native=1 armed-zero=1 bridge=1")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
