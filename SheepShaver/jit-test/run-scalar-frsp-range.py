#!/usr/bin/env python3
"""Check scalar frsp range adjustment against rational rounding."""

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
EXACT = runpy.run_path(str(HERE / "run-scalar-fp-exact-underflow.py"))
FUSED, MOVES, CHECKS, LOAD = (EXACT[name] for name in ("FUSED", "MOVES", "CHECKS", "LOAD"))
SIGN, CR_SEED, CR1 = (EXACT[name] for name in ("SIGN", "CR_SEED", "CR1"))
FX, FEX, UX, UE = (EXACT[name] for name in ("FX", "FEX", "UX", "UE"))
OX, OE, XX, FI = 0x10000000, 0x40, 0x02000000, 0x20000
FR = 0x40000
NI = 4
STATUS_MASK = 0xFE03F063
SEED_MASK = FX | FEX | UX | OX | OE | UE | 3
TWO = Fraction(2)
MINIMUM_NORMAL = TWO**-126
MINIMUM_SUBNORMAL = TWO**-149
MAXIMUM_SINGLE = (2 - TWO**-23) * TWO**127


def round_significand(source, mode):
    magnitude = abs(source)
    exponent = magnitude.numerator.bit_length() - magnitude.denominator.bit_length()
    if magnitude < TWO**exponent:
        exponent -= 1
    unit = TWO**exponent
    rounded = FUSED["round_normal"](source / unit, 24, mode)
    return Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0]) * unit


def round_tiny(source, mode):
    units = abs(source) / MINIMUM_SUBNORMAL
    integral, remainder = divmod(units.numerator, units.denominator)
    if mode == 0:
        increment = 2 * remainder > units.denominator or (2 * remainder == units.denominator and integral & 1)
    else:
        increment = remainder and ((source > 0 and mode == 2) or (source < 0 and mode == 3))
    return (integral + bool(increment)) * MINIMUM_SUBNORMAL * (-1 if source < 0 else 1)


def oracle(source, mode, enables, ni):
    rounded = round_significand(source, mode)
    negative = source < 0
    cause = 0
    infinity = False
    if abs(source) < MINIMUM_NORMAL:
        if enables & UE:
            cause = UX
            result = rounded * TWO**192
            inexact = rounded != source
        else:
            result = round_tiny(source, mode)
            inexact = result != source
            if inexact:
                cause = UX
    elif abs(rounded) >= TWO**128:
        cause = OX
        if enables & OE:
            result = rounded * TWO**-192
            inexact = rounded != source
        else:
            infinity = mode == 0 or (negative and mode == 3) or (not negative and mode == 2)
            result = -MAXIMUM_SINGLE if negative else MAXIMUM_SINGLE
            inexact = True
    else:
        result = rounded
        inexact = result != source

    # NI flushes an ordinary rounded binary32 subnormal. Enabled range
    # exceptions deliver an exponent-adjusted binary64 result instead.
    adjusted = bool((cause == UX and enables & UE) or (cause == OX and enables & OE))
    if ni and not adjusted and abs(result) < MINIMUM_NORMAL:
        result = Fraction(0)

    if infinity:
        bits = 0x7FF0000000000000 | (SIGN if negative else 0)
        cls = 0x09 if negative else 0x05
    else:
        bits = EXACT["signed_bits"](abs(result), negative)
        if not result:
            cls = 0x12 if negative else 0x02
        else:
            cls = 0x08 if negative else 0x04
            if abs(result) < MINIMUM_NORMAL and not adjusted:
                cls |= 0x10
    return bits, cls, cause, inexact, adjusted


def fixture(label, source, mode, record, alias, enables, sticky, fx_seed, qemu, *, ni=False):
    result, cls, cause, inexact, adjusted = oracle(source, mode, enables, ni)
    dest = 3 if alias else 1
    word = 63 << 26 | dest << 21 | 3 << 11 | 12 << 1 | record
    source_bits = FUSED["fpr_bits"](source, 53)
    field7 = mode | (NI if ni else 0)
    seed = sticky | enables | field7 | (FX if fx_seed else 0)
    if (sticky == UX and enables & UE) or (sticky == OX and enables & OE):
        seed |= FEX
    score_fr = not qemu and (cause != OX or adjusted)
    fraction_seed = (FR | FI) if score_fr and mode in (0, 3) else 0
    seed |= fraction_seed
    status = (seed & ~(FR | FI)) | cause | cls << 12
    rounded = (round_tiny(source, mode) if not adjusted and abs(source) < MINIMUM_NORMAL
               else round_significand(source, mode))
    if score_fr and abs(rounded) > abs(source):
        status |= FR
    if adjusted:
        status |= FEX
    if inexact:
        status |= XX | FI
    if cause & ~sticky or inexact:
        status |= FX
    cr = (CR_SEED & ~CR1) | ((status >> 4) & CR1) if record else CR_SEED

    setup = [
        *LOAD(CR_SEED), 0x7C6FF120,
        0xFC80010C | (0x8000 if sticky == UX else 0),
        0xFC00010C | (0x8000 if fx_seed else 0) | (0x1000 if sticky == OX else 0),
        0xFF00010C | (enables >> 4) << 12,
        0xFF80010C | field7 << 12,
        *([0xFD80010C | (fraction_seed >> 16) << 12] if fraction_seed else []),
        *MOVES["load_fpr"](3, source_bits, LOAD),
        0xFFE0048E, *MOVES["save_fpr"](31, 10, 0x198),
        0x48000008, 0x60000000,
    ]
    readback = [*MOVES["save_fpr"](dest, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 11: seed}
    if not alias:
        readback.extend(MOVES["save_fpr"](3, 12, 0x1A0))
        expected[12], expected[13] = source_bits >> 32, source_bits & 0xFFFFFFFF
    name = (f"{label}-sign{int(source < 0)}-rn{mode}-rc{record}-alias{int(alias)}"
            f"-enable{enables:x}-sticky{sticky:x}-fx{int(fx_seed)}")
    case = dict(name=name, target=word, target_pc=FUSED["START"] + 4*len(setup),
                default_bridge=True, expected=expected, score_fr=score_fr,
                words=" ".join(f"{part:08x}" for part in (*setup, word, *readback)))
    if ni:
        case["name"] += "-ni1"
        case["masks"] = {6: STATUS_MASK | NI, 11: SEED_MASK | NI}
    return case


def cases(qemu):
    samples = (
        ("ordinary-exact", Fraction(1), True),
        ("ordinary-inexact", 1 + 3*TWO**-25, True),
        ("underflow-exact", TWO**-200, True),
        ("underflow-inexact", (1 + 3*TWO**-25) * TWO**-200, True),
        ("overflow-exact", TWO**130, True),
        ("overflow-inexact", (1 + 3*TWO**-25) * TWO**130, True),
        ("just-tiny-half", MINIMUM_NORMAL - MINIMUM_SUBNORMAL/2, True),
        ("just-tiny-quarter", MINIMUM_NORMAL - MINIMUM_SUBNORMAL/4, True),
        ("maximum-single", MAXIMUM_SINGLE, True),
        ("overflow-midpoint", MAXIMUM_SINGLE + TWO**103, True),
        ("exact-subnormal", TWO**-128, True),
        ("wide-underflow", (1 + 3*TWO**-25) * TWO**-1000, False),
        ("wide-overflow", (1 + 3*TWO**-25) * TWO**1000, False),
        ("minimum-double-subnormal", TWO**-1074, False),
        ("underflow-even-tie", (1 + TWO**-24) * TWO**-200, False),
        ("underflow-odd-tie", (1 + 3*TWO**-24) * TWO**-200, False),
        ("overflow-even-tie", (1 + TWO**-24) * TWO**130, False),
        ("overflow-odd-tie", (1 + 3*TWO**-24) * TWO**130, False),
        ("zero-side", MINIMUM_SUBNORMAL/4, False),
        ("minsub-side", 3*MINIMUM_SUBNORMAL/4, False),
        ("denormal-even-tie", 5*MINIMUM_SUBNORMAL/2, False),
        ("denormal-odd-tie", 7*MINIMUM_SUBNORMAL/2, False),
        ("denormal-inexact", 11*MINIMUM_SUBNORMAL/4, False),
    )
    for (name, magnitude, qemu_range), sign, mode, record, alias in product(
            samples, (1, -1), range(4), (1,) if qemu else (0, 1),
            (False,) if qemu else (False, True)):
        source = magnitude * sign
        enable = UE if magnitude < MINIMUM_NORMAL else OE
        for active in (0, enable):
            if qemu and (not qemu_range or (magnitude < MINIMUM_NORMAL and not active)):
                continue
            yield fixture(name, source, mode, record, alias, active, 0, False, qemu)
    if not qemu:
        for label, value, enable, cause in (
            ("repeat-ue", TWO**-200, UE, UX), ("repeat-oe", TWO**130, OE, OX),
        ):
            for record, alias, fx_seed in product((0, 1), (False, True), (False, True)):
                yield fixture(label, value, 0, record, alias, enable, cause, fx_seed, False)


def ni_cases():
    samples = (
        ("adjusted-subnormal-magnitude", TWO**-320, UE),
        ("adjusted-subnormal-inexact", (1 + 3*TWO**-25) * TWO**-320, UE),
        ("adjusted-very-tiny", TWO**-1000, UE),
        ("adjusted-ordinary-magnitude", TWO**-200, UE),
        ("adjusted-overflow", TWO**130, OE),
        ("adjusted-overflow-inexact", (1 + 3*TWO**-25) * TWO**130, OE),
        ("ordinary-subnormal", TWO**-127, 0),
        ("ordinary-normal-midpoint", MINIMUM_NORMAL - MINIMUM_SUBNORMAL/2, 0),
        ("ordinary-minimum-normal", MINIMUM_NORMAL, 0),
    )
    for (name, magnitude, enable), sign, mode, record, alias in product(
            samples, (1, -1), range(4), (0, 1), (False, True)):
        yield fixture(name, sign * magnitude, mode, record, alias, enable, 0, False, False, ni=True)

    # A repeated enabled range cause must preserve FX when NI is set.
    # An inexact adjusted result also raises XX, which is a new cause.
    repeated_range = (
        ("repeat-ue-ni", TWO**-200, UE, UX),
        ("repeat-oe-ni", TWO**130, OE, OX),
    )
    for (name, magnitude, enable, cause), inexact, sign, mode, record, alias, seeded in product(
            repeated_range, (False, True), (1, -1), range(4), (0, 1), (False, True), (False, True)):
        factor = 1 + TWO**-30 if inexact else 1
        label = name + ("-inexact" if inexact else "-exact")
        yield fixture(label, sign * magnitude * factor, mode, record, alias,
                      enable, cause, seeded, False, ni=True)


def run(case, route, binary, prefs, cpu, label="SCALAR-FRSP-RANGE"):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    expected = case["expected"]
    argv = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        argv = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", cpu, "--hex", case["words"]]
        expected = {reg: value for reg, value in expected.items() if reg < 8}
    else:
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    result = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=30)
    errors = [f"exit={result.returncode}"] if result.returncode else []
    masks = case.get("masks", {6: STATUS_MASK, 11: SEED_MASK}).copy()
    if case.get("score_fr", False):
        masks[6] |= FR
        masks[11] |= FR | FI
    try:
        if route == "qemu":
            observed = {int(reg): int(bits, 16) for reg, bits in
                        re.findall(r"\br([4567])=([0-9a-f]{8})\b", result.stdout)}
        else:
            observed = CHECKS["actual_fields"](result.stderr)
        errors.extend(CHECKS["mismatches"](observed, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, result.stderr))
        if not errors:
            mutations = [(5, 1), (6, FI), (7, 0x01000000)]
            if case.get("score_fr", False):
                mutations.extend(((6, FR), (11, FR), (11, FI)))
            if masks[6] & NI and 11 in expected:
                mutations.extend(((6, NI), (11, NI)))
            for reg, bit in mutations:
                if not CHECKS["mismatches"](observed, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{reg} expectation")
    except ValueError as failure:
        errors.append(str(failure))
    if errors:
        print(f"{label} {case['name']} {route}: {', '.join(errors)}", flush=True)
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    parser.add_argument("--cpu", choices=("750", "7400"), default="750")
    args = parser.parse_args()
    programs = tuple(cases(args.qemu))
    if not args.qemu:
        programs += tuple(ni_cases())
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-frsp-range-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(run(case, route, args.binary.resolve(), prefs, args.cpu)
                       for case, route in product(programs, routes))
    print(f"SCALAR-FRSP-RANGE cases={len(programs)} runs={len(programs)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
