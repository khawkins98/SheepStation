#!/usr/bin/env python3
"""Check scalar arithmetic invalid and zero-divide state on an exception-enabled build."""

import argparse
from fractions import Fraction
from itertools import product
import os
from pathlib import Path
import runpy
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]

SIGN = FUSED["SIGN"]
INF, QNAN, ONE, TWO = 0x7FF0000000000000, 0x7FF8000000000000, 0x3FF0000000000000, 0x4000000000000000
FX, FEX, VX, OX, UX, ZX, XX = (1 << bit for bit in range(31, 24, -1))
VXSNAN, VXISI, VXIDI, VXZDZ, VXIMZ = (1 << bit for bit in range(24, 19, -1))
FR, FI = 1 << 18, 1 << 17
VE, OE, UE, ZE, XE = (1 << bit for bit in range(7, 2, -1))
INVALID_CAUSES = 0x01F80700
SEED_FPRF = 0x12000  # Negative zero, distinct from every suppressed operation's result.
STATUS_MASK = 0xFFFFF7FB
OPS = {"fdiv": 18, "fsub": 20, "fadd": 21, "fmul": 25}
SAMPLES = (
    ("fadd", "infinity-cancellation", INF, SIGN | INF, VXISI, VE, QNAN),
    ("fsub", "infinity-cancellation", INF, INF, VXISI, VE, QNAN),
    ("fmul", "infinity-times-zero", INF, 0, VXIMZ, VE, QNAN),
    ("fdiv", "zero-over-zero", 0, 0, VXZDZ, VE, QNAN),
    ("fdiv", "infinity-over-infinity", INF, INF, VXIDI, VE, QNAN),
    ("fdiv", "one-over-zero", ONE, 0, ZX, ZE, INF),
)


def summarize(causes, enables, fx):
    status = causes | enables | (FX if fx else 0)
    if causes & INVALID_CAUSES:
        status |= VX
    pairs = ((INVALID_CAUSES, VE), (OX, OE), (UX, UE), (ZX, ZE), (XX, XE))
    if any(causes & cause and enables & enable for cause, enable in pairs):
        status |= FEX
    return status


def result_class(bits):
    absolute = bits & (SIGN - 1)
    negative = bool(bits & SIGN)
    if absolute > INF:
        return 0x11000
    if absolute == INF:
        return (0x09 if negative else 0x05) << 12
    if absolute == 0:
        return (0x12 if negative else 0x02) << 12
    return (0x08 if negative else 0x04) << 12


def fixture(op, label, precision, record, alias, a, b, result, raised, enables, sticky,
            inexact=False):
    # PEM §3.3.6.1 and Book I §4.4.1 suppress the current invalid/zero-divide
    # result; an older sticky cause still contributes to summaries only.
    causes = sticky & ~FX
    seed_status = sticky | FR | FI | SEED_FPRF | enables
    before = summarize(causes, enables, sticky & FX) | FR | FI | SEED_FPRF
    suppress = bool((raised & INVALID_CAUSES and enables & VE) or (raised & ZX and enables & ZE))
    fd = (1, 2, 3)[alias]
    initial = (TWO, a, b)[alias]
    status = summarize(causes | raised, enables, sticky & FX or raised & ~causes)
    status |= SEED_FPRF if suppress else result_class(result)
    if inexact:
        status |= FI
    cr = FUSED["CR_SEED"]
    setup = [*LOAD(cr), 0x7C6FF120]  # mtcrf 255,r3
    for field in range(8):
        nibble = (seed_status >> (28 - 4 * field)) & 0xF
        setup.append(0xFC00010C | field << 23 | nibble << 12)
    # Read FPSCR before the instruction in the same execution window.
    setup.extend((0xFFE0048E, *MOVES["save_fpr"](31, 12, 0x1A8)))
    registers = {2: a, 3: b}
    if not alias:
        registers[1] = initial
    for reg, bits in sorted(registers.items()):
        setup.extend(MOVES["load_fpr"](reg, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    target = ((59 if precision == 24 else 63) << 26 | fd << 21 | 2 << 16 |
              3 << (6 if op == "fmul" else 11) | OPS[op] << 1 | record)
    readback = [*MOVES["save_fpr"](fd, 4, 0x180), 0xFFE0048E, 0xDBE10188,
                0x80C1018C, 0x7CE00026]
    result = initial if suppress else result
    if record:
        cr = (cr & ~FUSED["CR1"]) | ((status >> 4) & FUSED["CR1"])
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 13: before}
    for reg, gpr in ((2, 8), (3, 10)):
        if reg != fd:
            readback.extend(MOVES["save_fpr"](reg, gpr, 0x190 + (reg - 2) * 8))
            expected[gpr], expected[gpr + 1] = registers[reg] >> 32, registers[reg] & 0xFFFFFFFF
    # Adjusted inexact FR is subject to #3144. All other selected operations
    # clear the seeded FR, and every case must read it back before the target.
    mask = STATUS_MASK & ~FR if inexact else STATUS_MASK
    return {
        "name": (f"{op}{'s' if precision == 24 else ''}-{label}-rc{record}"
                 f"-en{enables:02x}-sticky{sticky:08x}-alias{alias}"),
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "masks": {6: mask, 13: STATUS_MASK},
    }


def programs():
    for precision, record in product((24, 53), (0, 1)):
        for op, label, a, b, cause, enable, result in SAMPLES:
            for enables, sticky, alias in product((0, enable), (0, cause, FX | cause), range(3)):
                yield fixture(op, label, precision, record, alias, a, b, result, cause, enables, sticky)
        snan = INF | (1 << 29) | int(precision == 53)
        for op in OPS:
            yield fixture(op, "snan-with-older-invalid", precision, record, 1,
                          snan, ONE, snan | QNAN, VXSNAN, VE, VXIMZ)
        controls = (
            ("old-vx-zx-clean", SIGN, TWO, SIGN, 0, VE | ZE, VXIMZ | ZX),
            ("infinity-over-signed-zero", INF, SIGN, SIGN | INF, 0, VE | ZE, VXIMZ),
            ("zero-over-zero-ze-only", 0, 0, QNAN, VXZDZ, ZE, ZX),
            ("one-over-zero-ve-only", ONE, 0, INF, ZX, VE, VXIMZ),
            ("qnan-with-older-invalid", QNAN, ONE, QNAN, 0, VE, VXSNAN),
        )
        for label, a, b, result, cause, enables, sticky in controls:
            yield fixture("fdiv", label, precision, record, 0, a, b, result, cause, enables, sticky)
        separation, adjustment = (100, 192) if precision == 24 else (700, 1536)
        for overflow, inexact in product((False, True), repeat=2):
            direction = 1 if overflow else -1
            unit = Fraction(2) ** (1 - precision)
            value = (1 + unit if inexact else 1) * Fraction(2) ** (direction * separation)
            cause, enable = (OX, OE) if overflow else (UX, UE)
            adjusted = value * value * Fraction(2) ** (-direction * adjustment)
            bits = FUSED["fpr_bits"](value, precision)
            result = FUSED["round_normal"](adjusted, precision, 0)
            label = f"adjusted-{'overflow' if overflow else 'underflow'}-{'inexact' if inexact else 'exact'}"
            yield fixture("fmul", label, precision, record, 0, bits, bits, result,
                          cause | (XX if inexact else 0), enable, cause, inexact)


def run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_USE_JIT="0", NS_TEST_HEX=case["words"],
               NS_TEST_DUMP="1", NS_TEST_REQUIRE_FPU_EXCEPTIONS="1")
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    child = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                           capture_output=True, text=True, timeout=30)
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        actual = CHECKS["actual_fields"](child.stderr)
        errors.extend(CHECKS["mismatches"](actual, case["expected"], case["masks"]))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            for register, bit in ((5, 1), (6, FX), (7, 0x01000000), (13, FR)):
                wrong = {register: case["expected"][register] ^ bit}
                if not CHECKS["mismatches"](actual, wrong, case["masks"]):
                    errors.append(f"accepted wrong GPR{register} expectation")
    except ValueError as failure:
        errors.append(str(failure))
    if errors:
        print(f"NONFUSED-EXCEPTIONS {case['name']} {route}: {', '.join(errors)}")
    return not errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    args = parser.parse_args()
    cases = list(programs())
    routes = ("interpreter", "jit")
    failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-nonfused-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        for case, route in product(cases, routes):
            failures += not run(case, route, args.binary.resolve(), prefs)
    print(f"NONFUSED-EXCEPTIONS cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
