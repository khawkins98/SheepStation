#!/usr/bin/env python3
"""Check FR and FI for normal-result scalar arithmetic on an exception build."""

import argparse
from fractions import Fraction
from itertools import product
import os
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
FX, FEX, VX, OX, UX, ZX, XX, FR, FI = (1 << bit for bit in (31, 30, 29, 28, 27, 26, 25, 18, 17))
MASK = FX | FEX | VX | OX | UX | ZX | XX | FR | FI | 0x1F003
SEED = OX | FR | FI
OPS = {"fadd": 21, "fsub": 20, "fmul": 25, "fdiv": 18, **FUSED["OPS"]}


def samples(precision):
    unit = Fraction(2) ** (1 - precision)
    half = unit / 2
    delta = Fraction(2) ** (-60 if precision == 24 else -110)
    for op, b_sign in (("fadd", 1), ("fsub", -1)):
        for label, a in (("even-tie", 1), ("odd-tie", 1 + unit), ("carry-tie", 2 - unit)):
            yield op, label, a, b_sign * half, 0, a + half
        yield op, "exact", 1, b_sign, 0, 2
    x = 1 + unit
    yield "fmul", "inexact", x, 0, x, x * x
    yield "fmul", "exact", 1, 0, 2, 2
    yield "fdiv", "inexact", 1, 3, 0, Fraction(1, 3)
    yield "fdiv", "exact", 1, 2, 0, Fraction(1, 2)
    for op in FUSED["OPS"]:
        b_sign = -1 if op.endswith("sub") else 1
        a = Fraction(3, 2)
        for label, b in (("below-tie", -delta), ("above-tie", delta)):
            yield op, label, a, b_sign * b, x, a * x + b
        yield op, "exact", 1, 0, 2, 2


def tiny_samples(precision):
    normal = Fraction(2) ** (-126 if precision == 24 else -1022)
    step = Fraction(2) ** (1 - precision)
    unit = normal * step
    yield "fadd", "exact", unit, unit, 0, 2*unit
    yield "fsub", "exact", 3*unit, unit, 0, 2*unit
    edge = 1 - Fraction(2) ** -precision
    yield "fmul", "minimum-normal-tie", normal, 0, edge, normal*edge
    for label, units in (("below-zero-tie", Fraction(1, 4)),
                         ("above-zero-tie", Fraction(3, 4)),
                         ("even-tie", Fraction(5, 2)),
                         ("odd-tie", Fraction(7, 2)), ("exact", Fraction(2))):
        yield "fmul", label, normal, 0, units*step, units*unit
        yield "fdiv", label, units*4*unit, 4, 0, units*unit
        for op in FUSED["OPS"]:
            addend = unit if op.endswith("sub") else -unit
            yield op, label, normal, addend, (units + 1)*step, units*unit


def round_tiny(exact, precision, rn):
    unit = Fraction(2) ** (-149 if precision == 24 else -1074)
    units = abs(exact) / unit
    integral, remainder = divmod(units.numerator, units.denominator)
    if rn == 0:
        increment = (2*remainder > units.denominator or
                     (2*remainder == units.denominator and integral % 2 != 0))
    else:
        increment = remainder != 0 and ((rn == 2 and exact > 0) or (rn == 3 and exact < 0))
    value = (integral + increment) * unit
    return -value if exact < 0 else value


def fixture(sample, precision, sign, rn, record, tiny=False):
    op, label, a, b, c, exact = sample
    exact = sign * Fraction(exact)
    if tiny:
        value = round_tiny(exact, precision, rn)
        rounded = FUSED["fpr_bits"](value, precision)
        if value == 0 and exact < 0:
            rounded |= FUSED["SIGN"]
    else:
        rounded = FUSED["round_normal"](exact, precision, rn)
        value = Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0])
    result = rounded ^ (FUSED["SIGN"] if op.startswith("fn") else 0)
    negative = bool(result & FUSED["SIGN"])
    if tiny:
        minimum_normal = Fraction(2) ** (-126 if precision == 24 else -1022)
        if abs(value) >= minimum_normal:
            result_class = 0x08 if negative else 0x04
        else:
            result_class = (0x18 if negative else 0x14) if value else (0x12 if negative else 0x02)
    else:
        result_class = 0x08 if negative else 0x04
    status = OX | rn | (result_class << 12)
    if value != exact:
        status |= FX | XX | FI
        if tiny:
            status |= UX
    if abs(value) > abs(exact):
        status |= FR
    cr = FUSED["CR_SEED"]
    if record:
        cr = (cr & ~FUSED["CR1"]) | ((status >> 4) & FUSED["CR1"])

    # Seed a sticky cause and both per-result flags before the target.
    setup = [*LOAD(FUSED["CR_SEED"]), 0x7C6FF120, 0xFC00110C,
             0xFD80610C, 0xFF80010C | rn << 12,
             0xFFE0048E, *MOVES["save_fpr"](31, 20, 0x1D8)]
    source_bits = tuple(FUSED["fpr_bits"](x, precision)
                        for x in (sign * a, b if op == "fdiv" else sign * b, c))
    for reg, bits in enumerate(source_bits, 2):
        setup.extend(MOVES["load_fpr"](reg, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    primary = 59 if precision == 24 else 63
    target = primary << 26 | 1 << 21 | 2 << 16 | OPS[op] << 1 | record
    if op != "fmul":
        target |= 3 << 11
    if op == "fmul" or op in FUSED["OPS"]:
        target |= 4 << 6
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 21: SEED | rn}
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188,
                0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(source_bits):
        high = 12 + 2 * index
        readback.extend(MOVES["save_fpr"](2 + index, high, 0x190 + 8 * index))
        expected[high], expected[high + 1] = bits >> 32, bits & 0xFFFFFFFF

    # A following add at 3/4 ulp distinguishes nearest from toward-zero.
    # No software RN write occurs between the two arithmetic instructions.
    addend = sign * 3 * Fraction(2) ** (-precision - 1)
    a_bits = FUSED["fpr_bits"](sign, precision)
    b_bits = FUSED["fpr_bits"](addend, precision)
    readback.extend(MOVES["load_fpr"](8, a_bits, LOAD))
    readback.extend(MOVES["load_fpr"](9, b_bits, LOAD))
    readback.append(primary << 26 | 10 << 21 | 8 << 16 | 9 << 11 | OPS["fadd"] << 1)
    readback.extend(MOVES["save_fpr"](10, 8, 0x1A8))
    following = FUSED["round_normal"](sign + addend, precision, rn)
    expected[8], expected[9] = following >> 32, following & 0xFFFFFFFF
    return {
        "name": f"{op}-{precision}-{label}-sign{sign}-rn{rn}-rc{record}" + ("-tiny" if tiny else ""),
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
    }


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
        masks = {6: MASK, 21: MASK}
        expected = case["expected"]
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            for reg, bit in ((5, 1), (6, FR), (6, FI), (7, 0x01000000), (9, 1), (21, FR)):
                if not CHECKS["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{reg} expectation")
    except ValueError as error:
        errors.append(str(error))
    if errors:
        print(f"SCALAR-FP-NORMAL-FR {case['name']} {route}: {', '.join(errors)}")
    return not errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    args = parser.parse_args()
    cases = [fixture(sample, precision, sign, rn, record, tiny)
             for precision in (24, 53)
             for tiny, profiles in ((False, samples), (True, tiny_samples))
             for sample, sign, rn, record in product(profiles(precision), (1, -1), range(4), (0, 1))]
    routes = ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-normal-fr-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(not run(case, route, args.binary.resolve(), prefs)
                       for case, route in product(cases, routes))
    print(f"SCALAR-FP-NORMAL-FR cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
