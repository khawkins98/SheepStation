#!/usr/bin/env python3
"""Fail-closed validator for an authentic repeated same-PID NewWorld Restart log."""
from __future__ import annotations

import argparse
from pathlib import Path
import sys

def restart_cycle_contract_error(text: str, cycles: int) -> str | None:
    if cycles < 2:
        return "restart acceptance requires at least two cycles"
    lines = text.splitlines()
    for marker in ("[SYSV]", "[BOOT]", "[READY]"):
        if sum(line.startswith(marker) for line in lines) < cycles:
            return f"fewer than {cycles} {marker} lifecycle markers"
    if sum(
        line.startswith("[CUDA] authentic guest RESET acknowledged;")
        or line.startswith("[PMU] authentic guest RESET acknowledged;")
        for line in lines
    ) < cycles:
        return "missing authentic RESET acknowledgement for every cycle"
    if not any(
        line.startswith("[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.")
        or line.startswith("[PMU] authentic guest POWERDOWN acknowledged; Shutdown complete.")
        for line in lines
    ):
        return "missing final authentic POWERDOWN"
    if "[DUMP-DONE]" not in text:
        return "missing DUMP-DONE"
    if "TIMED_OUT=1" in text:
        return "run timed out"
    return None


def restart_gate_refusal_error(text: str, profile: str, enabled: bool) -> str | None:
    if (not enabled or profile != "newworld") and "authentic guest RESET acknowledged" in text:
        return "RESET was accepted while restart gate/profile was disabled"
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--cycles", type=int, default=2)
    parser.add_argument("--profile", default="newworld")
    parser.add_argument("--enabled", action="store_true")
    args = parser.parse_args()
    try:
        text = args.log.read_text(errors="replace")
    except OSError as exc:
        print(f"RESTART-CONTRACT: FAIL: cannot read log: {exc}")
        return 1
    error = restart_gate_refusal_error(text, args.profile, args.enabled)
    if error is None and args.enabled and args.profile == "newworld":
        error = restart_cycle_contract_error(text, args.cycles)
    if error:
        print(f"RESTART-CONTRACT: FAIL: {error}")
        return 1
    print("RESTART-CONTRACT: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
