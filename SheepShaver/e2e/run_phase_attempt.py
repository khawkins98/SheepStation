#!/usr/bin/env python3
"""Run one bounded phase attempt with isolated resources and durable receipts."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from sse2e.phase_attempt import AttemptError, run_phase


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase", required=True)
    parser.add_argument("--run-root", required=True, type=Path)
    parser.add_argument("--disk", action="append", default=[], type=Path)
    parser.add_argument("--tree", action="append", default=[], type=Path)
    parser.add_argument("--timeout", type=float)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("a phase command is required after --")
    summary = run_phase(args.run_root, args.phase, command, disk_sources=args.disk,
                        tree_sources=args.tree,
                        timeout=args.timeout, output=sys.stdout)
    print(json.dumps(summary, indent=2))
    final = summary["attempts"][-1]
    return 0 if final["verdict"] == "PASS" else (3 if final["verdict"] == "FAIL" else 4)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AttemptError as error:
        print(f"phase attempt: {error}", file=sys.stderr)
        raise SystemExit(5)
