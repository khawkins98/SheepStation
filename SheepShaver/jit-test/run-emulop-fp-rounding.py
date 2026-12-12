#!/usr/bin/env python3
"""Verify guest mtfsfi 7,1 (FE_TOWARDZERO) does not leak into EmulOp or host boundaries."""

import argparse
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
LOAD32 = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))

OP_MICROSECONDS_WORD = 0x18000000 | (32 + 3)  # POWERPC_EMUL_OP + (OP_MICROSECONDS + 3)
MTFSFI_7_1 = 0xFF80110C
FADD_F3_F1_F2 = (63 << 26) | (3 << 21) | (1 << 16) | (2 << 11) | (21 << 1)
B_NEXT = 0x48000004
BLR = 0x4E800020

# -1.0 + -(2^-53 + 2^-60):
#   FE_TOWARDZERO -> -1.0         (0xbff0000000000000)
#   FE_TONEAREST  -> -1.0 - 2^-52 (0xbff0000000000001)
F1_NEG_ONE = 0xBFF0000000000000
F2_TINY_NEG = 0xBC90100000000000


def build_program(*, include_emulop: bool) -> list[int]:
    words = [
        *MOVES["load_fpr"](1, F1_NEG_ONE, LOAD32),
        *MOVES["load_fpr"](2, F2_TINY_NEG, LOAD32),
        MTFSFI_7_1,
    ]
    if include_emulop:
        # Branch over nothing so JIT completes the mtfsfi block before hitting EMUL_OP.
        words.append(B_NEXT)
        words.append(OP_MICROSECONDS_WORD)
    words.extend([
        FADD_F3_F1_F2,
        *MOVES["save_fpr"](3, 4, 0x180),
        BLR,
    ])
    return words


def run_case(binary: Path, prefs: Path, home: Path, *, label: str, include_emulop: bool,
             test_jit: str, extra_env: dict[str, str] | None = None) -> list[str]:
    words = build_program(include_emulop=include_emulop)
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_JIT=test_jit,
        NS_TEST_DUMP="1",
        NS_TEST_EMULOP_FP_ROUND="1",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
    )
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=15)
    log = proc.stdout + proc.stderr
    errors = []
    if proc.returncode != 0 or "REGDUMP:" not in log:
        errors.append(f"rc={proc.returncode}")
        return errors
    regs = CHECKS["actual_fields"](log)
    if (regs[4], regs[5]) != (0xBFF00000, 0x00000000):
        errors.append(f"post-EmulOp guest fadd FPR3={regs[4]:08x}{regs[5]:08x} expected=bff0000000000000")

    if include_emulop:
        em = re.findall(r"\[EMULOP-FP-ROUND\] selector=(\d+) round=(-?\d+) nearest=(-?\d+) match=(\d+)", log)
        if not em:
            errors.append("missing [EMULOP-FP-ROUND] witness")
        else:
            for sel, rnd, near, match in em:
                if match != "1":
                    errors.append(f"EmulOp(sel={sel}) saw round={rnd} != FE_TONEAREST({near})")

    hm = re.findall(r"\[HOST-FP-ROUND\] round=(-?\d+) nearest=(-?\d+) match=(\d+)", log)
    if not hm:
        errors.append("missing [HOST-FP-ROUND] witness")
    else:
        for rnd, near, match in hm:
            if match != "1":
                errors.append(f"host return saw round={rnd} != FE_TONEAREST({near})")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    args = parser.parse_args()
    binary = args.binary.resolve()

    cases = [
        ("interp-emulop", True, "0", {}),
        ("jit-native-fpscr-emulop", True, "1", {"NS_JIT_NATIVE_FPSCR_OPS": "1"}),
        ("jit-bridged-fpscr-emulop", True, "1", {"NS_JIT_NATIVE_FPSCR_OPS": "0"}),
        ("jit-native-fpscr-host-return", False, "1", {"NS_JIT_NATIVE_FPSCR_OPS": "1"}),
    ]
    failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-emulop-fp-round-") as tmp:
        tmp_path = Path(tmp)
        prefs = tmp_path / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        for label, include_emulop, test_jit, extra_env in cases:
            errs = run_case(binary, prefs, tmp_path, label=label, include_emulop=include_emulop,
                            test_jit=test_jit, extra_env=extra_env)
            if errs:
                failures += 1
                print(f"EMULOP-FP-ROUND {label} FAIL: {'; '.join(errs)}")
            else:
                print(f"EMULOP-FP-ROUND {label} PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
