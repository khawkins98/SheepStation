#!/usr/bin/env python3
"""Run actual mtmsr/RFI and resolved DEC delivery without booting a guest."""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--observer", action="store_true",
                        help="exercise the interpreter ring's cached instruction loop")
    args = parser.parse_args()
    output = args.output or Path(tempfile.mkdtemp(prefix="wp3-line-"))
    output.mkdir(parents=True, exist_ok=True)
    home = output / "home"
    home.mkdir(exist_ok=True)
    prefs = output / "private.prefs"
    prefs.write_text("nogui true\nnosound true\nnocdrom true\nramsize 16777216\n")
    env = {key: value for key, value in os.environ.items() if not key.startswith("NS_")}
    env.update(
        HOME=str(home), NS_TEST_HEX="60000000", NS_TEST_DUMP="1", NS_TEST_WP3_LINE="1",
        NS_MACHINE="newworld", NS_M18_NK_SUPERVISOR="1", NS_M18_NK_LOWMEM_ALIAS="0",
        NS_NW_DEC_PUBLISHED="1", NS_WP3_LINE_WITNESS="1",
        NS_EXC_ENTRY="0x1000c000,0x1000c000,0x1000c000",
    )
    env.update(NS_NW_IRQ_CONSUME="1", NS_WP3="line")
    if args.observer:
        env["NS_INTERP_RING"] = str((output / "interp-ring.bin").resolve())
    passed = True
    lanes = (("0", "interp"),) if args.observer else (("0", "interp"), ("1", "jit"))
    for mode, lane in lanes:
        run = subprocess.run(
            [str(args.binary.resolve()), "--config", str(prefs)],
            env=dict(env, NS_USE_JIT=mode, NS_TEST_JIT=mode), check=False,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30,
        )
        log = output / f"{lane}.log"
        log.write_bytes(run.stdout)
        text = run.stdout.decode(errors="replace")
        rows = re.findall(r"^\[WP3-LINE-SELFTEST\] (op=.*)$", text, re.MULTILINE)
        expected_cases = [(op, pending) for op in ("mtmsr", "rfi") for pending in ("0", "1")]
        actual_cases = [tuple(row.split()[:2]) for row in rows]
        expected = [(f"op={op}", f"pending={pending}") for op, pending in expected_cases]
        timing_ok = all(row.endswith(" PASS") for row in rows)
        cases = (
            "restored-tvector", "terminal-first", "tagged-3-to-2-keeps-legacy-kick",
            "nested-tvector-control", "nested-tvector-suppressed",
            "nested-ppc-control", "nested-ppc-suppressed",
            "nested-68k-control", "nested-68k-suppressed",
            "legacy-kick-suppressed-at-depth-1", "2-to-1-empty", "uncovered-2-to-1-pending",
            "3-to-2-empty", "3-to-2-pending", "already-enabled-no-edge", "nested-msr-held",
            "mtmsr-riser-passive", "rfi-no-passive-latch",
        )
        if lane == "interp":
            cases += ("empty-msr-keeps-terminal-poll-boundary",)
        cases += ("mtmsr-alias-successor", "mtmsr-alias-pending")
        if lane == "interp":
            cases += ("competing-trigger-preserved-and-drained",)
        cases += ("isolated-backstop-delivery",)
        # #3258: the same SRR0 outcome is reached by two routes. Only the
        # forced interpreter publishes HANDLE at the exact MSR boundary; the
        # JIT lane must take the ordinary TRIGGER kick at depth 1 instead. A
        # lane that took the other route, or neither, fails here even when
        # every SRR0 check above passes.
        taken, other = (("msr-handle", "msr-trigger") if lane == "interp"
                        else ("msr-trigger", "msr-handle"))
        route_ok = bool(
            re.search(rf"^\[WP3-LINE\] line-post kind={taken} depth=1 posted=[1-9]\d*$",
                      text, re.MULTILINE)
            and not re.search(rf"^\[WP3-LINE\] line-post kind={other} depth=1 ",
                              text, re.MULTILINE))
        return_rows = re.findall(r"^\[WP3-LINE-SELFTEST\] return=(.*)$", text, re.MULTILINE)
        returns_ok = return_rows == [f"{case} PASS" for case in cases]
        observer_ok = True
        if args.observer:
            ring = output / "interp-ring.bin"
            data = ring.read_bytes() if ring.is_file() else b""
            traced = [(pc, op) for pc, op, _, _ in struct.iter_unpack("=4I", data)]
            aliases = [pc for pc, op in traced if op == 0x7C800125]
            observer_ok = (
                re.search(r"\[IRING\] [1-9]\d* interpreted insns recorded", text)
                and len(aliases) == 2 and aliases[0] == aliases[1]
                and traced.count((aliases[0] + 4, 0x38C60001)) == 1
            )
        ok = (run.returncode == 0 and actual_cases == expected and timing_ok and returns_ok
              and route_ok and observer_ok and "[WP3-LINE-SELFTEST] PASS\n" in text)
        print(f"{lane} {'PASS' if ok else 'FAIL'} ({log})")
        for row in rows + return_rows:
            print(row)
        passed &= ok
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
