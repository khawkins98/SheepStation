#!/usr/bin/env python3
"""Compare two qualified, matched JIT phase-profile snapshots.

The report is descriptive attribution evidence.  In particular, an address that
is absent from one captured top-N list is not reported as having executed zero
times, and a rate difference is not reported as a cause.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Any


class RejectError(ValueError):
    """The input is malformed rather than merely unqualified."""


class InconclusiveError(ValueError):
    """The input lacks a control required for comparison evidence."""


def _number(value: object, where: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise RejectError(f"{where} must be numeric")
    result = float(value)
    if not math.isfinite(result):
        raise RejectError(f"{where} must be finite")
    return result


def _count(value: object, where: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
        raise RejectError(f"{where} must be a non-negative integer")
    return value


def _qualify(profile: object, label: str) -> dict[str, Any]:
    if not isinstance(profile, dict):
        raise RejectError(f"{label} profile must be a JSON object")
    elapsed = _number(profile.get("elapsedSeconds"), f"{label}.elapsedSeconds")
    if elapsed <= 0.0:
        raise InconclusiveError(f"{label} elapsed interval is not positive")
    cpu = profile.get("cpu")
    if not isinstance(cpu, dict):
        raise RejectError(f"{label}.cpu must be an object")

    requirements = (
        (profile.get("enabled") is True, "profiling was not enabled"),
        (profile.get("state") == "frozen", "snapshot is not frozen"),
        (profile.get("coverage") == "jit-chain-entry", "JIT coverage is not exact"),
        (profile.get("generationStable") is True, "cache generation was not stable"),
        (profile.get("generationStart") is not None, "cache generation start is absent"),
        (profile.get("generationStart") == profile.get("generationEnd"),
         "cache generation changed"),
        (cpu.get("qualified") is True, "CPU attribution did not qualify"),
        (cpu.get("coverage") == "cpu-exact-entry", "CPU coverage is not exact"),
    )
    for holds, reason in requirements:
        if not holds:
            raise InconclusiveError(f"{label}: {reason}")
    overflow = cpu.get("overflow")
    if not isinstance(overflow, dict):
        raise RejectError(f"{label}.cpu.overflow must be an object")
    for name, value in overflow.items():
        if _count(value, f"{label}.cpu.overflow.{name}") != 0:
            raise InconclusiveError(f"{label}: CPU attribution overflowed in {name}")

    return profile


def _rows(profile: dict[str, Any], category: str) -> list[dict[str, Any]]:
    if category == "generatedBlocks":
        value = profile.get("blocks")
    elif category == "requestedBlocks":
        value = profile.get("requestedBlocks")
    else:
        value = (profile.get("cpu") or {}).get({
            "interpreterBlocks": "interpreterBlocks",
            "inlineFallbacks": "inlineFallbacks",
        }[category])
    if not isinstance(value, list):
        raise RejectError(f"{category} must be an array")
    for index, row in enumerate(value):
        if not isinstance(row, dict):
            raise RejectError(f"{category}[{index}] must be an object")
    return value


def _key(row: dict[str, Any], category: str, where: str) -> str:
    pc = row.get("pc")
    if not isinstance(pc, str):
        raise RejectError(f"{where}.pc must be a string")
    try:
        int(pc, 16)
    except ValueError as exc:
        raise RejectError(f"{where}.pc is not hexadecimal") from exc
    if category == "inlineFallbacks":
        opcode = row.get("opcode")
        if not isinstance(opcode, str):
            raise RejectError(f"{where}.opcode must be a string")
        try:
            int(opcode, 16)
        except ValueError as exc:
            raise RejectError(f"{where}.opcode is not hexadecimal") from exc
        return f"{pc.lower()}:{opcode.lower()}"
    return pc.lower()


def _index(profile: dict[str, Any], category: str,
           label: str) -> dict[str, dict[str, Any]]:
    result: dict[str, dict[str, Any]] = {}
    for index, row in enumerate(_rows(profile, category)):
        where = f"{label}.{category}[{index}]"
        key = _key(row, category, where)
        if key in result:
            raise RejectError(f"{label}.{category} contains duplicate key {key}")
        _count(row.get("count"), f"{where}.count")
        result[key] = row
    return result


def _entry(key: str, row: dict[str, Any], elapsed: float,
           category: str) -> dict[str, Any]:
    result: dict[str, Any] = {
        "key": key,
        "pc": row["pc"],
        "count": row["count"],
        "ratePerSecond": row["count"] / elapsed,
    }
    if category == "inlineFallbacks":
        result["opcode"] = row["opcode"]
    return result


def _category(control: dict[str, Any], exit_phase: dict[str, Any], category: str,
              min_rate: float, min_ratio: float, limit: int) -> dict[str, Any]:
    control_elapsed = float(control["elapsedSeconds"])
    exit_elapsed = float(exit_phase["elapsedSeconds"])
    left = _index(control, category, "control")
    right = _index(exit_phase, category, "exit")

    changes = []
    for key in left.keys() & right.keys():
        control_rate = left[key]["count"] / control_elapsed
        exit_rate = right[key]["count"] / exit_elapsed
        if max(control_rate, exit_rate) < min_rate:
            continue
        if control_rate == 0.0 or exit_rate == 0.0:
            fold = math.inf
        else:
            fold = max(exit_rate / control_rate, control_rate / exit_rate)
        if fold < min_ratio:
            continue
        changes.append({
            "key": key,
            "pc": right[key]["pc"],
            "opcode": right[key].get("opcode"),
            "controlCount": left[key]["count"],
            "exitCount": right[key]["count"],
            "controlRatePerSecond": control_rate,
            "exitRatePerSecond": exit_rate,
            "exitOverControlRate": (
                exit_rate / control_rate if control_rate > 0.0 else None),
            "direction": "exit-higher" if exit_rate > control_rate else "control-higher",
            "foldMagnitude": fold if math.isfinite(fold) else None,
        })
    changes.sort(key=lambda row: (
        math.inf if row["foldMagnitude"] is None else row["foldMagnitude"],
        max(row["controlRatePerSecond"], row["exitRatePerSecond"])), reverse=True)

    exit_only = [
        _entry(key, right[key], exit_elapsed, category)
        for key in right.keys() - left.keys()
        if right[key]["count"] / exit_elapsed >= min_rate
    ]
    exit_only.sort(key=lambda row: row["ratePerSecond"], reverse=True)
    control_only = [
        _entry(key, left[key], control_elapsed, category)
        for key in left.keys() - right.keys()
        if left[key]["count"] / control_elapsed >= min_rate
    ]
    control_only.sort(key=lambda row: row["ratePerSecond"], reverse=True)

    return {
        "controlCaptured": len(left),
        "exitCaptured": len(right),
        "sharedCaptured": len(left.keys() & right.keys()),
        "sharedRateChanges": changes[:limit],
        # These names deliberately say top-only: the profiler exports bounded
        # top lists, so absence cannot be converted into a zero-execution claim.
        "exitTopOnly": exit_only[:limit],
        "controlTopOnly": control_only[:limit],
        "absenceMeaning": "not present in the other captured top list; execution is unknown",
    }


def _total_metrics(profile: dict[str, Any]) -> dict[str, int]:
    cpu = profile["cpu"]
    fields = {
        "generatedEntries": profile.get("total"),
        "guestInstructions": profile.get("guestInsns"),
        "dispatchEntries": profile.get("dispatchTotal"),
        "chainedEntries": profile.get("chainedTotal"),
        "interpreterBlocks": cpu.get("interpreterBlockTotal"),
        "inlineFallbacks": cpu.get("inlineFallbackTotal"),
        "jitToInterpreter": cpu.get("jitToInterpreter"),
        "interpreterToJit": cpu.get("interpreterToJit"),
    }
    return {name: _count(value, name) for name, value in fields.items()}


def compare_profiles(control_obj: object, exit_obj: object, *,
                     elapsed_tolerance: float = 0.05, min_rate: float = 1000.0,
                     min_ratio: float = 2.0, limit: int = 20) -> dict[str, Any]:
    if not 0.0 <= elapsed_tolerance < 1.0:
        raise RejectError("elapsed tolerance must be in [0, 1)")
    if min_rate < 0.0 or min_ratio < 1.0 or limit < 1:
        raise RejectError("minimum rate/ratio and limit are out of range")
    control = _qualify(control_obj, "control")
    exit_phase = _qualify(exit_obj, "exit")
    control_elapsed = float(control["elapsedSeconds"])
    exit_elapsed = float(exit_phase["elapsedSeconds"])
    elapsed_delta = abs(exit_elapsed - control_elapsed) / max(control_elapsed, exit_elapsed)
    if elapsed_delta > elapsed_tolerance:
        raise InconclusiveError(
            f"elapsed intervals differ by {elapsed_delta:.3%}, above "
            f"{elapsed_tolerance:.3%}")
    if control.get("boundary") != exit_phase.get("boundary"):
        raise InconclusiveError("phase boundary contracts differ")
    control_requested = set(_index(control, "requestedBlocks", "control"))
    exit_requested = set(_index(exit_phase, "requestedBlocks", "exit"))
    if control_requested != exit_requested:
        raise InconclusiveError("requested block filters differ")

    control_totals = _total_metrics(control)
    exit_totals = _total_metrics(exit_phase)
    totals = {}
    for name in control_totals:
        control_rate = control_totals[name] / control_elapsed
        exit_rate = exit_totals[name] / exit_elapsed
        totals[name] = {
            "controlCount": control_totals[name],
            "exitCount": exit_totals[name],
            "controlRatePerSecond": control_rate,
            "exitRatePerSecond": exit_rate,
            "exitOverControlRate": (
                exit_rate / control_rate if control_rate > 0.0 else None),
        }

    return {
        "schemaVersion": 1,
        "qualification": "PASS",
        "scope": "descriptive phase attribution; no causal claim",
        "duration": {
            "controlSeconds": control_elapsed,
            "exitSeconds": exit_elapsed,
            "relativeDifference": elapsed_delta,
            "maximumRelativeDifference": elapsed_tolerance,
        },
        "cache": {
            "controlGeneration": control["generationStart"],
            "exitGeneration": exit_phase["generationStart"],
            "stableWithinEachPhase": True,
        },
        "thresholds": {
            "minimumRatePerSecond": min_rate,
            "minimumFoldMagnitude": min_ratio,
            "resultLimitPerList": limit,
        },
        "totals": totals,
        "categories": {
            category: _category(
                control, exit_phase, category, min_rate, min_ratio, limit)
            for category in ("generatedBlocks", "requestedBlocks",
                             "interpreterBlocks", "inlineFallbacks")
        },
        "limitations": [
            "Counts are normalized by each phase's host-monotonic elapsed interval.",
            "Per-PC arrays are bounded top lists; absence from a list does not mean "
            "zero execution.",
            "Rate differences are correlations that rank discriminator candidates, not causes.",
            "Profile instrumentation makes these intervals ineligible as "
            "product-performance scores.",
        ],
    }


def _read(path: Path) -> object:
    try:
        return json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise RejectError(f"cannot read {path}: {exc}") from exc


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", type=Path, help="matched pre-exit/control profile JSON")
    parser.add_argument("exit", type=Path, help="exit-treatment profile JSON")
    parser.add_argument("--elapsed-tolerance", type=float, default=0.05)
    parser.add_argument("--min-rate", type=float, default=1000.0)
    parser.add_argument("--min-ratio", type=float, default=2.0)
    parser.add_argument("--limit", type=int, default=20)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)
    try:
        report = compare_profiles(
            _read(args.control), _read(args.exit),
            elapsed_tolerance=args.elapsed_tolerance,
            min_rate=args.min_rate, min_ratio=args.min_ratio, limit=args.limit)
    except InconclusiveError as exc:
        print(json.dumps({"qualification": "INCONCLUSIVE", "reason": str(exc)}),
              file=sys.stderr)
        return 4
    except RejectError as exc:
        print(json.dumps({"qualification": "REJECT", "reason": str(exc)}),
              file=sys.stderr)
        return 5
    encoded = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.write_text(encoded)
    else:
        sys.stdout.write(encoded)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
