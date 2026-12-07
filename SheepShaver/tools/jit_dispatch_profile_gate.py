#!/usr/bin/env python3
"""Validate NS_JIT_PROFILE through native ABI and chained block execution (#859)."""

from __future__ import annotations

import argparse
import re
from dataclasses import dataclass
from pathlib import Path


LINE = re.compile(
    r"^\[JIT-DISPATCH-PROFILE\] full-dispatch-block-entries=(\d+) "
    r"generated-block-entries=(\d+) chained-block-entries=(\d+)$",
    re.MULTILINE,
)


@dataclass(frozen=True)
class Counts:
    full_dispatch: int
    generated: int
    chained: int


def parse_armed(text: str) -> Counts:
    """Require one live self-test report whose arithmetic proves chained execution."""
    if text.count("[JIT-CHAIN-SELFTEST] PASS") != 1:
        raise ValueError("armed run did not complete exactly one native chain self-test")
    marker_count = text.count("[JIT-DISPATCH-PROFILE]")
    if marker_count != 1:
        raise ValueError(f"expected exactly one dispatch-profile marker, found {marker_count}")
    matches = LINE.findall(text)
    if len(matches) != 1:
        raise ValueError(f"expected exactly one dispatch-profile line, found {len(matches)}")
    counts = Counts(*(int(value) for value in matches[0]))
    if counts.full_dispatch <= 0:
        raise ValueError("full-dispatch positive control is zero")
    if counts.chained <= 0:
        raise ValueError("native chain self-test produced no chained-body entries")
    if counts.generated != counts.full_dispatch + counts.chained:
        raise ValueError(
            "generated entries do not conserve full-dispatch + chained entries: "
            f"{counts.generated} != {counts.full_dispatch} + {counts.chained}"
        )
    return counts


def verify_control(text: str) -> None:
    """Default-off run must execute the same chain workload without profile output."""
    if text.count("[JIT-CHAIN-SELFTEST] PASS") != 1:
        raise ValueError("control run did not complete exactly one native chain self-test")
    if "[JIT-DISPATCH-PROFILE]" in text:
        raise ValueError("default-off control unexpectedly emitted dispatch-profile output")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--control", type=Path, required=True)
    parser.add_argument("--armed", type=Path, required=True)
    args = parser.parse_args()
    verify_control(args.control.read_text(errors="replace"))
    counts = parse_armed(args.armed.read_text(errors="replace"))
    print(
        "jit-dispatch-profile: PASS "
        f"full={counts.full_dispatch} generated={counts.generated} chained={counts.chained}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
