#!/usr/bin/env python3
"""Read V2 DECODE-TRACE hook observations; never certify retirement or a zero.

The trailer certifies the row set only. Atomic counters are read separately;
no cross-row arithmetic establishes a coherent snapshot or whole-run coverage.
Legacy summaries lack observation units and remain UNMEASURED.
"""
import argparse
import json
import re
from pathlib import Path

UNITS = ("decode-pre-handler", "jit-block-leader", "jit-block-containment",
         "isi-fetch-attempt", "vector-fetch-success")
QUALIFYING = UNITS[:2]
PREFIX = "[DECODE-TRACE V2] "
NUMBER = r"(?:0|[1-9][0-9]*)"
HEX = r"[0-9a-f]{8}"


def parse(text):
    result = {"present": "[DECODE-TRACE V" in text,
              "valid": False, "reason": "legacy or absent unit-bearing receipt", "rows": []}
    if not result["present"]:
        return result
    try:
        records = []
        for line in text.splitlines():
            if line.startswith("[DECODE-TRACE V"):
                if line.startswith("[DECODE-TRACE V2 hit#"):
                    continue  # sampled detail is not the summary authority
                if not line.startswith(PREFIX):
                    raise ValueError("unsupported version or malformed prefix")
                body = line[len(PREFIX):]
                if body.startswith("LIMITS "):
                    continue  # descriptive limits do not grant coverage
                records.append(body)
            if re.match(r"\[DECODE-TRACE\]\s+(?:target |LIVENESS:)", line):
                raise ValueError("mixed legacy and versioned summary")
        begin = re.fullmatch(r"BEGIN targets=(\d+) anchors=(\d+) units=5 snapshot=noncoherent completion=UNMEASURED retirement=UNMEASURED", records[0] if records else "")
        if not begin:
            raise ValueError("missing or malformed BEGIN")
        nt, na = map(int, begin.groups())
        if not 0 <= nt <= 16 or not 0 <= na <= 3:
            raise ValueError("dimensions outside producer bounds")
        if records[-1] != f"END targets={nt} anchors={na} units=5":
            raise ValueError("missing or inconsistent END")
        lanes, rows, identities, vector = {}, {}, {}, None
        for body in records[1:-1]:
            match = re.fullmatch(rf"LANE unit=(\S+) observations=({NUMBER})", body)
            if match:
                unit, value = match.groups()
                if unit not in UNITS or unit in lanes:
                    raise ValueError("unknown or duplicate lane")
                lanes[unit] = int(value)
                continue
            match = re.fullmatch(rf"VECTOR attempts=({NUMBER}) refused=({NUMBER})", body)
            if match:
                if vector is not None:
                    raise ValueError("duplicate VECTOR")
                vector = dict(zip(("attempts", "refused"), map(int, match.groups())))
                continue
            match = re.fullmatch(rf"(TARGET|ANCHOR) index=(\d+) requested=({HEX}) alt=({HEX}) form=([01]) unit=(\S+) address=({HEX}) observations=({NUMBER}) identity=(\S+)", body)
            if not match:
                raise ValueError("unknown or malformed summary row")
            kind, index, requested, alt, form, unit, address, count, identity = match.groups()
            index, form, count = int(index), int(form), int(count)
            key = kind, index, form, unit
            pair = int(requested, 16), int(alt, 16)
            expected_identity = "contained-target" if unit == "jit-block-containment" else "observed-pc"
            if (unit not in UNITS or index >= (nt if kind == "TARGET" else na)
                    or key in rows or int(address, 16) != pair[form]
                    or identity != expected_identity):
                raise ValueError("duplicate, out-of-range, or inconsistent row identity")
            if identities.setdefault((kind, index), pair) != pair:
                raise ValueError("inconsistent requested/alternate pair")
            rows[key] = {"kind": kind, "index": index, "requested": pair[0], "alt": pair[1],
                         "form": form, "unit": unit, "address": int(address, 16),
                         "observations": count, "identity": identity}
        if set(lanes) != set(UNITS) or len(rows) != (nt + na) * 2 * len(UNITS) or vector is None:
            raise ValueError("incomplete row set")
        counts = list(lanes.values()) + list(vector.values()) + [r["observations"] for r in rows.values()]
        if any(value > 2**64 - 1 for value in counts):
            raise ValueError("counter outside uint64 range")
        result.update(valid=True, reason="structural receipt only; completion and retirement UNMEASURED",
                      rows=list(rows.values()), lanes=lanes, vector=vector)
    except ValueError as exc:
        result["reason"] = str(exc)
    return result


def observation(receipt, pc):
    """Require the observed address itself, never infer it from a requested alias."""
    out = {"status": "UNMEASURED", "reason": receipt["reason"], "observations": []}
    if not receipt["valid"]:
        return out
    out["observations"] = [row for row in receipt["rows"]
                           if row["kind"] == "TARGET" and row["address"] == pc]
    for row in out["observations"]:
        if row["unit"] in QUALIFYING and row["observations"] > 0:
            out.update(status="OBSERVED", unit=row["unit"], address=pc, count=row["observations"],
                       reason="hook observed this PC; handler completion and retirement UNMEASURED")
            return out
    out["reason"] = "no positive exact pre-handler/block-leader observation; other units and zeros do not prove execution or absence"
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--log", required=True)
    ap.add_argument("--pc", required=True, type=lambda s: int(s, 16))
    args = ap.parse_args()
    try:
        answer = observation(parse(Path(args.log).read_text(errors="replace")), args.pc)
    except OSError as exc:
        answer = {"status": "UNMEASURED", "reason": str(exc)}
    print(json.dumps(answer, sort_keys=True))
    return 0 if answer["status"] == "OBSERVED" else 2


if __name__ == "__main__":
    raise SystemExit(main())
