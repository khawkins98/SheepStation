#!/usr/bin/env python3
"""Require explicit Arming receipts in a caller-owned log; not a liveness test.

Only named owners are covered. A receipt is an arming snapshot, not proof of
observation, complete shutdown, or authenticity of an arbitrary supplied log.
"""
import argparse
import re
from pathlib import Path

NAME = re.compile(r"[A-Za-z0-9_.:-]+\Z")
ARMED = re.compile(r"ARMED \(precondition: [^\r\n]+\)\Z")


def validate(text, required):
    """Return diagnostics; any diagnostic makes this contract unusable."""
    errors = []
    for name in required:
        if not NAME.fullmatch(name):
            errors.append(f"invalid required instrument name: {name!r}")
            continue
        prefix = f"[ARM] {name} "
        receipts = [line[len(prefix):] for line in text.splitlines()
                    if line.startswith(prefix) or line == prefix.rstrip()]
        if not receipts:
            errors.append(f"{name}: missing required ARMED receipt")
        elif any(not ARMED.fullmatch(receipt) for receipt in receipts):
            # Never let an earlier ARMED line conceal a later refusal (or vice
            # versa). Repeated consistent owner snapshots are legitimate.
            errors.append(f"{name}: unusable or conflicting receipt: "
                          + " | ".join(receipts))
    if not required:
        errors.append("at least one required instrument must be named")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--require", action="append", required=True,
                        help="exact instrument name; repeat for multiple owners")
    args = parser.parse_args()
    try:
        errors = validate(args.log.read_text(encoding="utf-8", errors="replace"),
                          args.require)
    except OSError as exc:
        errors = [f"cannot read receipt log: {exc}"]
    for error in errors:
        print(f"ARMING-RECEIPT-FAIL: {error}")
    if errors:
        return 3
    print("ARMING-RECEIPTS: PASS required=" + ",".join(args.require)
          + " (arming only; observation liveness not established)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
