#!/usr/bin/env python3
"""Check exponent-adjusted scalar single fused results on an exception-enabled build."""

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

FUSED = runpy.run_path(str(Path(__file__).with_name("run-scalar-fp-fused.py")))
HERE = FUSED["HERE"]
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
SIGN = FUSED["SIGN"]
FX, FEX, OX, UX, XX, FR, FI = (1 << bit for bit in (31, 30, 28, 27, 25, 18, 17))
OE, UE = 0x40, 0x20
RN = 3
CR1 = FUSED["CR1"]
CR_SEED = FUSED["CR_SEED"]
def make_case(op, label, raw_inputs, mode, record, enables, result, status, check_seed):
    setup = [
        *LOAD(CR_SEED), 0x7C6FF120, 0xFC00010C,
        0xFF00010C | (enables >> 4) << 12, 0xFF80010C | mode << 12,
    ]
    seed = (FR | FI) if enables and mode in (0, 3) else 0
    if check_seed:
        setup.extend((0xFD80010C | ((seed >> 16) << 12),
                      0xFFE0048E, *MOVES["save_fpr"](31, 20, 0x1D8)))
    for reg, bits in enumerate(raw_inputs, 2):
        setup.extend(MOVES["load_fpr"](reg, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    xo = FUSED["OPS"][op]
    target = 59 << 26 | 1 << 21 | 2 << 16 | 3 << 11 | 4 << 6 | xo << 1 | record
    readback = [
        *MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026,
    ]
    cr = (CR_SEED & ~CR1) | ((status >> 4) & CR1) if record else CR_SEED
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 21: seed | enables | mode}
    for index, value in enumerate(raw_inputs):
        gpr = 12 + 2*index
        readback.extend(MOVES["save_fpr"](2 + index, gpr, 0x1C0 + 8*index))
        expected[gpr], expected[gpr + 1] = value >> 32, value & 0xFFFFFFFF
    return {
        "name": f"{op}s-{label}-rn{mode}-rc{record}",
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "expected": expected,
        "adjusted": bool(enables),
    }


def finite_cases(op, mode, record, check_seed=True):
    subtract = op.endswith("sub")
    negate = op.startswith("fn")
    step = Fraction(2) ** -23
    big = Fraction(2) ** 100
    small = Fraction(2) ** -100
    midpoint_profiles = []
    for b in (-1, 0, 1):
        for offset in (1, 3):
            midpoint_profiles.append((f"overflow-mid-{offset}-addend{b}", Fraction(3, 2)*big,
                                      b, (1+offset*step)*big, OE, -192, OX))
    for index, (a_delta, c_delta) in enumerate(((1,-1),(1,1),(1,-2),(1,2),(1,0),(-1,0))):
        midpoint_profiles.append((f"underflow-mid-{index}", (1+a_delta*step)*small,
                                  0, (Fraction(3,2)+c_delta*step)*small, UE, 192, UX))
    profiles = [
        ("ordinary-midpoint", Fraction(3,2), -Fraction(2)**-60, 1+step, 0, 0, 0),
        ("overflow-exact", big, 0, big, OE, -192, OX),
        ("underflow-exact", small, 0, small, UE, 192, UX),
        *midpoint_profiles,
    ]
    for sign, (label, a, addend, c, enables, exponent_shift, causes) in product((1,-1), profiles):
        exact = sign * (a*c + addend) * Fraction(2) ** exponent_shift
        rounded = FUSED["round_normal"](exact, 24, mode)
        rounded_fraction = Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0])
        inexact = rounded_fraction != exact
        result = rounded ^ (SIGN if negate else 0)
        fprf = 0x08 if result & SIGN else 0x04
        status = FX | (FEX if enables else 0) | causes | fprf << 12 | enables | mode
        if inexact:
            status |= XX | FI
        if enables and abs(rounded_fraction) > abs(exact):
            status |= FR
        raw = tuple(FUSED["fpr_bits"](value, 24) for value in
                    (sign*a, sign * (-addend if subtract else addend), c))
        case = make_case(op, f"{label}-sign{sign}", raw, mode, record, enables, result, status, check_seed)
        # A local follow-up add uses 3/4 ulp, so nearest and toward-zero
        # differ. Keep the QEMU comparison stream identical.
        a_follow = sign
        b_follow = sign * (3 if check_seed else 1) * Fraction(2) ** -25
        follow_words = (
            *MOVES["load_fpr"](8, FUSED["fpr_bits"](a_follow, 24), LOAD),
            *MOVES["load_fpr"](9, FUSED["fpr_bits"](b_follow, 24), LOAD),
            59 << 26 | 10 << 21 | 8 << 16 | 9 << 11 | 21 << 1,
            *MOVES["save_fpr"](10, 8, 0x1A8),
        )
        case["words"] += " " + " ".join(f"{word:08x}" for word in follow_words)
        following = FUSED["round_normal"](a_follow + b_follow, 24, mode)
        case["expected"][8], case["expected"][9] = following >> 32, following & 0xFFFFFFFF
        yield case


STATUS_MASK = FX | FEX | OX | UX | XX | FI | 0x0001F000 | OE | UE | RN


def run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_TEST_HEX=case["words"], NS_TEST_DUMP="1", NS_USE_JIT="0")
    if route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    argv = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        argv = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    child = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=30)
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        expected = case["expected"]
        if route == "qemu":
            actual = {int(reg): int(value, 16) for reg, value in re.findall(
                r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            expected = {reg: value for reg, value in expected.items() if reg < 8}
        else:
            actual = CHECKS["actual_fields"](child.stderr)
        # The selected QEMU comparison retains its original status scope.
        mask = STATUS_MASK | (FR if route != "qemu" and case["adjusted"] else 0)
        expected = {**expected, 6: expected[6] & mask}
        masks = {6: mask, 21: FR | FI | OE | UE | RN}
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            mutations = [(5, 1), (6, FI), (7, 0x01000000)]
            if route != "qemu":
                mutations.append((21, FR))
                if case["adjusted"]:
                    mutations.append((6, FR))
            for reg, bit in mutations:
                if not CHECKS["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{reg} expectation")
    except ValueError as failure:
        errors.append(str(failure))
    if errors:
        print(f"SCALAR-FP-FUSED-ADJUSTED {case['name']} {route}: {', '.join(errors)}")
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    args = parser.parse_args()
    cases = [case for op, mode, record in product(FUSED["OPS"], range(4), (0, 1))
             for case in finite_cases(op, mode, record, check_seed=not args.qemu)]
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fused-adjusted-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        for case, route in product(cases, routes):
            failures += run(case, route, args.binary.resolve(), prefs)
    print(f"SCALAR-FP-FUSED-ADJUSTED cases={len(cases)} runs={len(cases)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
