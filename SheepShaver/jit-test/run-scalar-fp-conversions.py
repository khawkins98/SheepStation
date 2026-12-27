#!/usr/bin/env python3
"""Score scalar conversions and their FPSCR/CR effects on applicable routes."""

import argparse
import math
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
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
SCORER = HERE / "run-merge-unpack-alias.py"
QEMU = HERE / "qemu-fpscr-oracle.py"
START = 0x10004000
CR_SEED = 0xA5C39E71
STICKY_OX = 0x10000000
RN_MASK = 0x00000003
FPRF_MASK = 0x0001F000
CR1_MASK = 0x0F000000
OPS = {"frsp": 12, "fctiw": 14, "fctiwz": 15}
# The frsp inputs lie in the normal binade [1, 2) in magnitude.
# With a fixed exponent, binary32 rounding is exact integer rounding on this grid.
GRID = 1 << 23
SINGLE_INPUTS = (Fraction(1), 1 + Fraction(1, 2 * GRID),
                 1 + Fraction(3, 2 * GRID), 1 + Fraction(3, 4 * GRID))
INTEGER_INPUTS = (Fraction(2), Fraction(5, 2), Fraction(7, 2), Fraction(11, 4))
MIN_SUBNORMAL = 2.0**-149
MIN_NORMAL = 2.0**-126
MAX_SINGLE = float.fromhex("0x1.fffffep127")
SIGN = 1 << 63
MIN_WORD, MAX_WORD = -(1 << 31), (1 << 31) - 1
NAN_PAYLOADS = {"qnan": 0x7FF8ABCD23456789, "snan": 0x7FF0ABCD23456789}
SINGLE_BOUNDARIES = (
    "zero", "half-min-subnormal", "min-subnormal", "normal-midpoint",
    "min-normal", "max-finite", "overflow", "infinity", *NAN_PAYLOADS,
)
INTEGER_BOUNDARIES = (
    ("zero", 0.0), ("last-even-tie", 2147483646.5), ("max", 2147483647.0),
    ("above-max", 2147483647.5), ("min-magnitude", 2147483648.0),
    ("past-min-magnitude", 2147483648.5), ("infinity", math.inf),
    *NAN_PAYLOADS.items(),
)


def rounded_integer(value, mode):
    if mode == 0:
        return round(value)
    if mode == 1:
        return int(value)
    if mode == 2:
        return -((-value.numerator) // value.denominator)
    return value.numerator // value.denominator


def double_words(value):
    # These inputs and the rounded grid points all fit exactly in binary64.
    return struct.unpack(">II", struct.pack(">d", float(value)))


def load_r3(word):
    return 0x3C600000 | word >> 16, 0x60630000 | word & 0xFFFF


def finite_case(op, record, mode, sign, sample):
    values = SINGLE_INPUTS if op == "frsp" else INTEGER_INPUTS
    value = sign * values[sample]
    if op == "frsp":
        result = Fraction(rounded_integer(value * GRID, mode), GRID)
        destination = dict(zip((4, 5), double_words(result)))
        fprf = 4 if result > 0 else 8
    else:
        effective_mode = 1 if op == "fctiwz" else mode
        destination = {5: rounded_integer(value, effective_mode) & 0xFFFFFFFF}
        fprf = None
    return make_case(op, record, mode, sign, str(sample), double_words(value), destination, fprf)


def single_boundary(label, mode, sign):
    away = mode == (2 if sign > 0 else 3)
    if label in NAN_PAYLOADS:
        bits = NAN_PAYLOADS[label] | (SIGN if sign < 0 else 0)
        # PEM D.4.1 preserves the sign and upper payload and quiets an sNaN.
        result = (bits | (1 << 51)) & ~((1 << 29) - 1)
        return (bits >> 32, bits & 0xFFFFFFFF), (result >> 32, result & 0xFFFFFFFF), 0x11

    # These exact boundary magnitudes give known adjacent binary32 values.
    choices = {
        "zero": (0.0, 0.0),
        "half-min-subnormal": (MIN_SUBNORMAL / 2, MIN_SUBNORMAL if away else 0.0),
        "min-subnormal": (MIN_SUBNORMAL, MIN_SUBNORMAL),
        "normal-midpoint": (MIN_NORMAL - MIN_SUBNORMAL / 2,
                            MIN_NORMAL if away or mode == 0 else MIN_NORMAL - MIN_SUBNORMAL),
        "min-normal": (MIN_NORMAL, MIN_NORMAL),
        "max-finite": (MAX_SINGLE, MAX_SINGLE),
        "overflow": (2.0**128, math.inf if away or mode == 0 else MAX_SINGLE),
        "infinity": (math.inf, math.inf),
    }
    source, result = choices[label]
    if result == 0.0:
        fprf = 0x02 if sign > 0 else 0x12
    elif math.isinf(result):
        fprf = 0x05 if sign > 0 else 0x09
    elif result < MIN_NORMAL:
        fprf = 0x14 if sign > 0 else 0x18
    else:
        fprf = 0x04 if sign > 0 else 0x08
    return double_words(sign * source), double_words(sign * result), fprf


def boundary_cases():
    for op, record, mode, sign, alias in product(OPS, range(2), range(4), (1, -1), (False, True)):
        if op == "frsp":
            for label in SINGLE_BOUNDARIES:
                source, result, fprf = single_boundary(label, mode, sign)
                yield make_case(op, record, mode, sign, label, source,
                                dict(zip((4, 5), result)), fprf, alias)
            continue

        effective_mode = 1 if op == "fctiwz" else mode
        for label, magnitude in INTEGER_BOUNDARIES:
            if label in NAN_PAYLOADS:
                bits = magnitude | (SIGN if sign < 0 else 0)
                source, result = (bits >> 32, bits & 0xFFFFFFFF), MIN_WORD
            else:
                value = sign * magnitude
                source = double_words(value)
                if value < MIN_WORD:
                    result = MIN_WORD
                elif value > MAX_WORD:
                    result = MAX_WORD
                else:
                    result = rounded_integer(Fraction(value), effective_mode)
            # PEM leaves the high destination word and FPRF undefined.
            yield make_case(op, record, mode, sign, label, source,
                            {5: result & 0xFFFFFFFF}, None, alias)


def make_case(op, record, mode, sign, label, source, destination, fprf, alias=False):
    hi, lo = source
    fd = 2 if alias else 1
    setup = (
        *load_r3(CR_SEED), 0x7C6FF120,  # mtcrf 255,r3
        0xFC00110C,                    # mtfsfi 0,1 (seed sticky OX)
        0xFF80010C | mode << 12,       # mtfsfi 7,RN
        *load_r3(hi), 0x90610100, *load_r3(lo), 0x90610104,
        0xC8410100,                    # lfd f2,0x100(r1)
        0x48000008, 0x60000000,        # isolate the target at a JIT block entry
    )
    target = 0xFC001000 | fd << 21 | OPS[op] << 1 | record
    readback = (
        0xD8010130 | fd << 21, 0x80810130, 0x80A10134,
        0xFFE0048E, 0xDBE10138, 0x80C1013C,  # mffs f31, then read FPSCR
        0x7CE00026,                          # mfcr r7
    )
    expected = {**destination, 6: STICKY_OX | mode}
    masks = {6: STICKY_OX | RN_MASK}
    if fprf is not None:
        expected[6] |= fprf << 12
        masks[6] |= FPRF_MASK
    polarity = "pos" if sign > 0 else "neg"
    overlap = "-overlap" if alias else ""
    return dict(
        name=f"{op}-rc{record}-rn{mode}-{polarity}-{label}{overlap}",
        target=target, target_pc=START + 4 * len(setup), default_bridge=bool(record),
        record=record, expected=expected, masks=masks,
        words=" ".join(f"{word:08x}" for word in (*setup, target, *readback)),
    )


# PEM Appendix D.4.2 defines these fields for signed-word conversion.
FX, FEX, VX = 0x80000000, 0x40000000, 0x20000000
XX, VXSNAN, VXCVI = 0x02000000, 0x01000000, 0x00000100
FR, FI, VE, XE = 0x00040000, 0x00020000, 0x80, 0x08
PRIOR_CLASS = 0x12000  # Negative zero, distinct from the independent frD seed.
INTEGER_STATE_MASK = 0xFFF6018B


def integer_state_samples():
    for edge, offset in product((MIN_WORD, MAX_WORD),
                                (Fraction(n, 4) for n in (-8, -4, -3, -2, -1, 0, 1, 2, 3, 4, 8))):
        value = edge + offset
        yield f"edge{edge}-offset{offset}", value, double_words(value), 0
    for label, value, extra in (
        ("positive-infinity", math.inf, 0), ("negative-infinity", -math.inf, 0),
        ("qnan", NAN_PAYLOADS["qnan"], 0), ("snan", SIGN | NAN_PAYLOADS["snan"], VXSNAN),
    ):
        source = (value >> 32, value & 0xFFFFFFFF) if isinstance(value, int) else double_words(value)
        yield label, None, source, VXCVI | extra


def integer_state_case(op, record, mode, sample, ve, alias, sticky=0, xe=False):
    label, value, source, causes = sample
    if value is None:
        word = MAX_WORD if label == "positive-infinity" else MIN_WORD
    else:
        integer = rounded_integer(value, 1 if op == "fctiwz" else mode)
        word = min(MAX_WORD, max(MIN_WORD, integer))
        if word != integer:
            causes = VXCVI
        elif integer != value:
            causes = XX

    status = STICKY_OX | mode | (VE if ve else 0) | (XE if xe else 0)
    if causes & ~sticky:
        status |= FX
    cause_bits = causes | sticky
    status |= cause_bits
    if cause_bits & (VXSNAN | VXCVI):
        status |= VX
        if ve:
            status |= FEX
    if cause_bits & XX and xe:
        status |= FEX
    if causes == XX:
        status |= FI
        if abs(integer) > abs(value):
            status |= FR

    seed = (0x12345678, 0x89ABCDEF)
    preserved = ve and bool(causes & (VXSNAN | VXCVI))
    mask = INTEGER_STATE_MASK
    if preserved:
        destination = dict(zip((4, 5), source if alias else seed))
        status |= PRIOR_CLASS
        mask |= FPRF_MASK
    else:
        destination = {5: word & 0xFFFFFFFF}
    case = make_case(op, record, mode, 1, label, source, destination, None, alias)
    case["default_bridge"] = True
    # Replace the two ordinary FPSCR writes with the complete state seed.
    # mtfsfi derives VX/FEX from the injected sticky causes.
    start = [int(word, 16) for word in case["words"].split()]
    seeded_fpscr = (STICKY_OX | PRIOR_CLASS | FR | FI | sticky
                    | (VE if ve else 0) | (XE if xe else 0) | mode)
    setup = [0xFC00010C | field << 23 | ((seeded_fpscr >> (28 - 4 * field)) & 15) << 12
             for field in range(8)]
    if not alias:
        setup.extend((*load_r3(seed[0]), 0x90610108, *load_r3(seed[1]), 0x9061010C, 0xC8210108))
    start[3:5] = setup
    case["words"] = " ".join(f"{word:08x}" for word in start)
    case["target_pc"] += 4 * (len(setup) - 2)
    case["name"] += f"-ve{int(ve)}-xe{int(xe)}-old{sticky:08x}"
    cr = CR_SEED if not record else (CR_SEED & ~CR1_MASK) | ((status >> 4) & CR1_MASK)
    case["expected"].update({6: status, 7: cr})
    case["masks"][6] = mask
    return case


def integer_state_cases():
    modes = tuple(product(("fctiw", "fctiwz"), (False, True), range(4)))
    samples = tuple(integer_state_samples())
    for (op, record, mode), sample, ve in product(modes, samples, (False, True)):
        for alias in ((False, True) if ve else (False,)):
            yield integer_state_case(op, record, mode, sample, ve, alias)
    by_name = {sample[0]: sample for sample in samples}
    exact = ("exact", Fraction(1), double_words(1), 0)
    inexact = ("inexact", Fraction(5, 4), double_words(Fraction(5, 4)), 0)
    controls = (
        (inexact, XX, False, False),
        (by_name["positive-infinity"], VXCVI, True, False),
        (by_name["snan"], VXCVI, True, False),
        (by_name["snan"], VXSNAN, True, False),
        (inexact, VXCVI, True, False),
        (exact, VXCVI, True, False),
        (inexact, 0, False, True),
        (inexact, XX, False, True),
    )
    for (op, record, mode), (sample, sticky, ve, xe), alias in product(modes, controls, (False, True)):
        yield integer_state_case(op, record, mode, sample, ve, alias, sticky, xe)


def score(case, actual, mismatches, route):
    expected = dict(case["expected"])
    exact_state = 7 in expected
    if not exact_state:
        expected[7] = CR_SEED
        if case["record"]:
            # The record form projects the observed exception summary including FX.
            # Independently score OX and RN above. QEMU models inexact exception
            # status that the default NewSheep build leaves unchanged.
            expected[7] = CR_SEED & ~CR1_MASK | (actual[6] >> 4) & CR1_MASK
    fprf = expected[6] & FPRF_MASK
    # D.4.1 classifies a binary32 subnormal before widening. QEMU 750
    # instead reports the normal class of the stored binary64 value.
    qemu_difference = (
        route == "qemu" and fprf in (0x14000, 0x18000)
        and (actual[6] & FPRF_MASK) == (fprf & ~0x10000)
    )
    if qemu_difference:
        expected[6] &= ~0x10000
    errors = mismatches(actual, expected, case["masks"])
    controls = [(7, 0x01000000, "CR1")]
    if fprf:
        controls.append((6, 0x10000, "FPRF class"))
    if exact_state:
        controls.append((6, FI, "conversion FI"))
    if not fprf or exact_state:
        controls.append((5, 1, "integer result"))
    for register, bit, field in controls:
        wrong = {register: expected[register] ^ bit}
        if not mismatches(actual, wrong, case["masks"]):
            errors.append(f"scorer accepted a wrong {field} bit")
    return errors, qemu_difference


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check the same corpus on QEMU 750")
    parser.add_argument("--slice", choices=("all", "finite", "boundaries", "integer-state"), default="all")
    args = parser.parse_args()
    checks = runpy.run_path(str(SCORER))
    cases = []
    if args.slice == "integer-state":
        if args.qemu:
            parser.error("QEMU 750 differs on enabled destination and seeded FR cases")
        cases.extend(integer_state_cases())
    else:
        if args.slice != "boundaries":
            cases.extend(finite_case(*fields) for fields in product(OPS, range(2), range(4), (1, -1), range(4)))
        if args.slice != "finite":
            cases.extend(boundary_cases())
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    binary = args.binary.resolve()
    failures = 0
    qemu_differences = 0
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
            env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
            if args.slice == "integer-state":
                env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
            if route == "jit":
                env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
            command = [str(binary), "--config", str(prefs)]
            if route == "qemu":
                command = [sys.executable, str(QEMU), "--cpu", "750", "--hex", case["words"]]
            return command, env

        def score_one(item, _env, child, exc):
            if exc is not None:
                raise exc
            case, route = item
            errors = []
            if child.returncode:
                errors.append(f"exit={child.returncode}")
            qemu_difference = 0
            try:
                if route == "qemu":
                    actual = {int(reg): int(bits, 16) for reg, bits in
                              re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
                    if set(actual) != {4, 5, 6, 7}:
                        raise ValueError("missing QEMU terminal result")
                else:
                    actual = checks["actual_fields"](child.stderr)
                result_errors, qemu_difference = score(case, actual, checks["mismatches"], route)
                errors.extend(result_errors)
                errors.extend(checks["route_errors"](case, route, child.stderr) if route == "jit" else [])
            except ValueError as err:
                errors.append(str(err))
            return errors, qemu_difference, child.stdout, child.stderr

        for (case, route), (errors, qemu_difference, stdout, stderr) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            failures += bool(errors)
            qemu_differences += qemu_difference
            if errors:
                print(f"SCALAR-FP {case['name']} {route} FAIL: {', '.join(errors)}")
                print(case["words"], stdout, stderr, sep="\n")
    forms = 4 if args.slice == "integer-state" else 6
    print(f"SCALAR-FP forms={forms} cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    if args.qemu:
        print(f"SCALAR-FP QEMU known subnormal FPRF differences={qemu_differences}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
