#!/usr/bin/env python3
"""Check exponent-adjusted binary64 fused results against exact rational arithmetic."""

import argparse
from fractions import Fraction
from itertools import product
import os
from pathlib import Path
import re
import runpy
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
FX, FEX, OX, UX, XX, FI = (1 << bit for bit in (31, 30, 28, 27, 25, 17))
OE, UE = 0x40, 0x20
FR = 1 << 18
STATUS_MASK = FX | FEX | OX | UX | XX | FI | 0x1F000 | OE | UE | 3
SEED_MASK = FX | FEX | OX | UX | XX | FR | FI | OE | UE | 3


def profiles():
    step = Fraction(2) ** -52
    for overflow, exponent in ((True, 700), (False, -700)):
        x = Fraction(2) ** exponent
        yield f"exact-{exponent}", overflow, x, 0, x
        yield f"inexact-{exponent}", overflow, x * (1 + step), 0, x * (1 + step)
    x = Fraction(2) ** 700
    # This addend decides which neighbor wins at a binary64 midpoint.
    # It remains representable after the -1536 adjustment.
    for perturbation in (-1, 0, 1):
        yield (f"midpoint-{perturbation}", True, Fraction(3, 2) * x,
               perturbation * Fraction(2) ** 600, (1 + step) * x)
    for perturbation in (-1, 1):
        yield f"tiny-addend-{perturbation}", True, x, perturbation, x
        yield (f"tiny-midpoint-{perturbation}", True, Fraction(3, 2) * x,
               perturbation, (1 + step) * x)
    x = Fraction(2) ** -520
    for sign in (-1, 1):
        yield f"subnormal-addend-{sign}", False, x * (1 + step), sign * Fraction(2) ** -1074, x
    x = Fraction(2) ** -511
    yield "deep-cancellation", False, (1 + step) * x, -x * x, (1 - step) * x
    subnormal = Fraction(2) ** -1074
    yield "minimum-product", False, subnormal, 0, subnormal
    maximum = (2 - step) * Fraction(2) ** 1023
    yield "maximum-product", True, maximum, 0, maximum


def fixture(op, profile, mode, record, sign, crosscheck=False):
    label, overflow, a, addend, c = profile
    a, addend = sign * a, sign * addend
    b = -addend if op.endswith("sub") else addend
    enable, cause = (OE, OX) if overflow else (UE, UX)
    # Tables 3-14/3-16 round once after the exponent adjustment. The
    # negative forms negate afterward, including under directed RN.
    exact = (a * c + addend) * Fraction(2) ** (-1536 if overflow else 1536)
    rounded = FUSED["round_normal"](exact, 53, mode)
    rounded_fraction = Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0])
    result = rounded ^ (FUSED["SIGN"] if op.startswith("fn") else 0)
    fprf = 0x08 if result & FUSED["SIGN"] else 0x04
    status = FX | FEX | cause | enable | mode | fprf << 12
    if rounded_fraction != exact:
        status |= XX | FI
    if abs(rounded_fraction) > abs(exact):
        status |= FR
    cr = FUSED["CR_SEED"]
    if record:
        cr = (cr & ~FUSED["CR1"]) | ((status >> 4) & FUSED["CR1"])
    seed = (FR | FI) if not crosscheck and mode in (0, 3) else 0
    setup = [*LOAD(FUSED["CR_SEED"]), 0x7C6FF120, 0xFC00010C]
    if not crosscheck:
        setup.append(0xFD80010C | (seed >> 16) << 12)
    setup.extend((0xFF00010C | (enable >> 4) << 12, 0xFF80010C | mode << 12,
                  0xFFE0048E, *MOVES["save_fpr"](31, 20, 0x1D8)))
    source_bits = tuple(FUSED["fpr_bits"](x, 53) for x in (a, b, c))
    for reg, bits in enumerate(source_bits, 2):
        setup.extend(MOVES["load_fpr"](reg, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    target = 63 << 26 | 1 << 21 | 2 << 16 | 3 << 11 | 4 << 6 | FUSED["OPS"][op] << 1 | record
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 21: seed | enable | mode}
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188,
                0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(source_bits):
        high = 12 + 2 * index
        readback.extend(MOVES["save_fpr"](index + 2, high, 0x190 + 8 * index))
        expected[high], expected[high + 1] = bits >> 32, bits & 0xFFFFFFFF
    return {
        "name": f"{op}-{label}-sign{sign}-rn{mode}-rc{record}",
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
    }


def run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    if route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    command = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        expected = case["expected"]
        if route == "qemu":
            actual = {int(reg): int(value, 16) for reg, value in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            expected = {reg: value for reg, value in expected.items() if reg < 8}
        else:
            actual = CHECKS["actual_fields"](child.stderr)
        # QEMU retains the selected destination and status comparison scope.
        status_mask = STATUS_MASK | (FR if route != "qemu" else 0)
        expected = {**expected, 6: expected[6] & status_mask}
        masks = {6: status_mask, 21: SEED_MASK}
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            mutations = [(5, 1), (6, FI), (7, 0x01000000)]
            if route != "qemu":
                mutations.extend(((6, FR), (21, FR)))
            for reg, bit in mutations:
                if not CHECKS["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{reg} expectation")
    except ValueError as error:
        errors.append(str(error))
    if errors:
        print(f"SCALAR-FP-DOUBLE-ADJUSTED {case['name']} {route}: {', '.join(errors)}")
    return not errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check selected cases on QEMU 750")
    args = parser.parse_args()
    samples = tuple(profiles())
    records = (0, 1)
    if args.qemu:
        samples = tuple(profile for profile in samples if profile[0] in
                        ("exact-700", "inexact-700", "inexact--700", "midpoint--1", "subnormal-addend-1",
                         "tiny-addend--1", "tiny-midpoint--1", "deep-cancellation", "minimum-product",
                         "maximum-product"))
        records = (1,)
    cases = [fixture(*case, crosscheck=args.qemu)
             for case in product(FUSED["OPS"], samples, range(4), records, (1, -1))]
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-double-adjusted-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(not run(case, route, args.binary.resolve(), prefs) for case, route in product(cases, routes))
    print(f"SCALAR-FP-DOUBLE-ADJUSTED cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
