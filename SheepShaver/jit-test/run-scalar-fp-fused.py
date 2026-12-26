#!/usr/bin/env python3
"""Check ordinary and special scalar fused arithmetic against PowerPC rules."""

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
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
OPS = {"fmadd": 29, "fmsub": 28, "fnmadd": 31, "fnmsub": 30}
START = 0x10004000
SIGN = 1 << 63
CR1 = 0x0F000000
CR_SEED = 0xA5C39E71
FPSCR_MASK = 0x1001F003
INEXACT_STATUS = 0x82020000
DISTINCT = (0, 1, 2, 3)


def fpr_bits(value, precision, *, allow_binary64_inputs=False):
    """Encode an input representable at the target width (or binary64 when requested)."""
    if value == "-zero":
        return SIGN
    encoded = struct.pack(">d", float(value))
    assert Fraction(struct.unpack(">d", encoded)[0]) == value
    if precision == 24 and not allow_binary64_inputs:
        assert Fraction(struct.unpack(">f", struct.pack(">f", float(value)))[0]) == value
    return int.from_bytes(encoded, "big")


def round_normal(value, precision, mode):
    """Encode one rounding of a nonzero rational (normal or binary32 subnormal)."""
    magnitude = abs(value)
    exponent = magnitude.numerator.bit_length() - magnitude.denominator.bit_length()
    if magnitude < Fraction(2) ** exponent:
        exponent -= 1
    minimum, maximum = (-126, 127) if precision == 24 else (-1022, 1023)
    if exponent < minimum:
        assert precision == 24, (value, precision, mode)
        step_exp = minimum - (precision - 1)  # 2^-149 for binary32
        units = magnitude * Fraction(2) ** (-step_exp)
        significand, remainder = divmod(units.numerator, units.denominator)
        if mode == 0:
            halfway = units.denominator
            increment = 2 * remainder > halfway or (2 * remainder == halfway and significand & 1)
        else:
            increment = remainder and ((mode == 2 and value > 0) or (mode == 3 and value < 0))
        significand += bool(increment)
        if significand == 0:
            return SIGN if value < 0 else 0
        if significand == (1 << (precision - 1)):
            return (SIGN if value < 0 else 0) | (minimum + 1023) << 52
        # Widened binary32 subnormal in a binary64 FPR.
        sub_exp = significand.bit_length() - 1
        frac = (significand - (1 << sub_exp)) << (52 - sub_exp)
        return (SIGN if value < 0 else 0) | (step_exp + sub_exp + 1023) << 52 | frac
    units = magnitude * Fraction(2) ** (precision - 1 - exponent)
    significand, remainder = divmod(units.numerator, units.denominator)
    if mode == 0:
        halfway = units.denominator
        increment = 2 * remainder > halfway or (2 * remainder == halfway and significand & 1)
    else:
        increment = remainder and ((mode == 2 and value > 0) or (mode == 3 and value < 0))
    significand += bool(increment)
    if significand == (1 << precision):
        significand >>= 1
        exponent += 1
    assert minimum <= exponent <= maximum, (value, precision, mode)
    fraction = (significand - (1 << (precision - 1))) << (53 - precision)
    return (SIGN if value < 0 else 0) | (exponent + 1023) << 52 | fraction


def exact_result(op, a, b, c, precision, mode):
    # Operand B is the addend, and both zeros carry an architectural sign.
    subtract = op.endswith("sub")
    sign_a, sign_b, sign_c = (v == "-zero" or v < 0 for v in (a, b, c))
    lhs, addend, rhs = (Fraction(0) if v == "-zero" else Fraction(v) for v in (a, b, c))
    exact = lhs * rhs + (-addend if subtract else addend)
    if exact:
        bits = round_normal(exact, precision, mode)
    else:
        product_sign = sign_a ^ sign_c
        addend_sign = sign_b ^ subtract
        # When signs differ, exact addition or cancellation produces -0
        # only when rounding toward negative infinity (PEM §3.3.2).
        negative_zero = product_sign if product_sign == addend_sign else mode == 3
        bits = SIGN if negative_zero else 0
    # Compare the rounded magnitude before optional negation with the
    # exact rational sum to derive FI and XX without sampling host flags.
    rounded = struct.unpack(">d", bits.to_bytes(8, "big"))[0]
    inexact = Fraction(rounded) != exact
    return (bits ^ SIGN if op.startswith("fn") else bits), inexact


def distinct_samples(op, precision):
    step = Fraction(2) ** (1 - precision)
    offset = Fraction(2) ** (-60 if precision == 24 else -110)
    addend_sign = -1 if op.endswith("sub") else 1
    for sign, (label, delta) in product((1, -1), (("below", -offset), ("tie", 0), ("above", offset))):
        yield f"midpoint-{label}-sign{sign}", (sign * Fraction(3, 2), sign * delta * addend_sign, 1 + step)
    # Binary64 rounds the intermediate product to one before an unfused add.
    # The exact fused value is minus one square of the source step.
    yield "fused-cancellation", (1 + step, -addend_sign, 1 - step)
    yield "exact-cancellation", (1, -addend_sign, 1)
    yield "max-exponent-input", ((2 - step) * 2**127, 0, 1)
    yield "subnormal-input", (Fraction(2) ** -149, 0, 1 << 24)
    yield "opposed-zero", ("-zero", "-zero" if addend_sign < 0 else 0, 1)
    yield "negative-zero", ("-zero", "-zero" if addend_sign > 0 else 0, 1)


def non_binary32_single_samples(op):
    """Non-binary32 inputs to opcode-59 fused ops that expose binary64->binary32 double rounding."""
    addend_sign = -1 if op.endswith("sub") else 1
    # a = 1 + 2^-24 is the exact midpoint between 1.0f (even) and 1.0f + 2^-23 (odd).
    # Adding +2^-80 pushes above midpoint -> single-rounds to 1.0f + 2^-23 (0x3f800001),
    # whereas (float)fma(a, 1, 2^-80) double-rounds to 1.0f (0x3f800000).
    yield "double-tie-above-even", (1 + Fraction(2) ** -24, addend_sign * Fraction(2) ** -80, 1)
    yield "double-tie-above-even-neg", (-(1 + Fraction(2) ** -24), -addend_sign * Fraction(2) ** -80, 1)
    # a = 1 + 3*2^-24 is the midpoint between 1 + 2^-23 (odd) and 1 + 2^-22 (even).
    # Subtracting 2^-80 pushes below midpoint -> single-rounds to 1 + 2^-23 (0x3f800001),
    # whereas double rounding gives 1 + 2^-22 (0x3f800002).
    yield "double-tie-below-odd", (1 + 3 * Fraction(2) ** -24, -addend_sign * Fraction(2) ** -80, 1)
    # Binary32 subnormal midpoint: (2^-149 + 2^-150) * 1 - 2^-200 -> 2^-149, not 2^-148.
    yield "double-subn-tie-below", (Fraction(2) ** -149 + Fraction(2) ** -150, -addend_sign * Fraction(2) ** -200, 1)
    # Product underflows binary64 (2^-1000 * 2^-1000) while addend is at binary32 midpoint.
    yield "double-tiny-prod-tie-above", (Fraction(2) ** -1000, addend_sign * (1 + Fraction(2) ** -24), Fraction(2) ** -1000)
    # Exact cancellation on non-binary32 operands (tests -0.0 under FE_DOWNWARD).
    yield "double-exact-cancel", (1 + Fraction(2) ** -30, -addend_sign * (1 + Fraction(2) ** -30), 1)


def fixture(op, precision, record, mode, groups, label, inputs, helpers, exceptions=False, *, allow_binary64_inputs=False):
    load_word, load_fpr, save_fpr = helpers
    fd, fa, fb, fc = (group + 1 for group in groups)
    sources = {fa: inputs[0], fb: inputs[1], fc: inputs[2]}
    a, b, c = sources[fa], sources[fb], sources[fc]
    result, inexact = exact_result(op, a, b, c, precision, mode)
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF}
    negative = bool(result & SIGN)
    if result & (SIGN - 1):
        exp = (result >> 52) & 0x7FF
        is_subnormal = (exp == 0) or (precision == 24 and exp < 1023 - 126)
        fprf = (0x08 if negative else 0x04) | (0x10 if is_subnormal else 0)
    else:
        fprf = 0x12 if negative else 0x02
    expected[6] = 0x10000000 | fprf << 12 | mode
    setup = [*load_word(CR_SEED), 0x7C6FF120,  # mtcrf 255,r3
             0xFC00110C, 0xFF80010C | mode << 12]  # seed OX, set RN
    source_bits = {reg: fpr_bits(value, precision, allow_binary64_inputs=allow_binary64_inputs) for reg, value in sources.items()}
    for register, value in sorted(source_bits.items()):
        setup.extend(load_fpr(register, value, load_word))
    setup.extend((0x48000008, 0x60000000))
    opcode = 59 if precision == 24 else 63
    target = opcode << 26 | fd << 21 | fa << 16 | fb << 11 | fc << 6 | OPS[op] << 1 | record
    readback = [*save_fpr(fd, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    for index, (register, value) in enumerate(sorted(source_bits.items())):
        if register == fd:
            continue
        gpr = 8 + 2 * index
        readback.extend(save_fpr(register, gpr, 0x190 + 8 * index))
        expected[gpr], expected[gpr + 1] = value >> 32, value & 0xFFFFFFFF
    layout = "".join(map(str, groups))
    return {
        "name": f"{op}{'s' if precision == 24 else ''}-rc{record}-rn{mode}-{layout}-{label}",
        "target": target,
        "target_pc": START + 4 * len(setup),
        "default_bridge": bool(record or exceptions),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "record": record,
        "inexact": inexact,
    }


def cases_for_run(moves, helpers, qemu, exceptions=False):
    layouts = tuple(moves["equality_layouts"](4))
    for op, precision, record, mode in product(OPS, (24, 53), (0, 1), range(4)):
        for label, inputs in distinct_samples(op, precision):
            if not qemu or label in ("midpoint-below-sign1", "midpoint-above-sign-1", "fused-cancellation", "opposed-zero"):
                yield fixture(op, precision, record, mode, DISTINCT, label, inputs, helpers, exceptions)
        if precision == 24:
            for label, inputs in non_binary32_single_samples(op):
                if not qemu or label in ("double-tie-above-even", "double-tie-below-odd"):
                    yield fixture(op, precision, record, mode, DISTINCT, label, inputs, helpers, exceptions,
                                  allow_binary64_inputs=True)
        group_values = (Fraction(5, 4), Fraction(-3, 2), Fraction(1, 2), Fraction(2))
        for groups in layouts:
            if qemu and groups != (0, 0, 0, 0):
                continue
            inputs = tuple(group_values[group] for group in groups[1:])
            yield fixture(op, precision, record, mode, groups, "register-layout", inputs, helpers, exceptions)


# PEM §§3.3.1.7, 3.3.6.1.1, 4.2.2.2 and IBM Book I §4.4.1.
INFINITY = 0x7FF0000000000000
QUIET = 1 << 51
VXSNAN, VXISI, VXIMZ = 0x01000000, 0x00800000, 0x00100000
FX = 0x80000000
FR_FI = 0x00060000
VE = 0x80
SPECIAL_MASK = 0xFFF9F083


def special_samples(op, precision):
    # IBM Book I §4.3.2 requires representable operands for single forms.
    # For double, use distinct low payload bits to catch accidental narrowing.
    low_bit = int(precision == 53)
    snan = INFINITY | 0x20000000 | low_bit
    quiet_a = SIGN | INFINITY | QUIET | 0x40000000 | low_bit
    quiet_b = INFINITY | QUIET | 0x80000000 | (low_bit << 2)
    one = 0x3FF0000000000000
    for pos, nan in product(range(3), (snan, snan | SIGN, quiet_a, quiet_b)):
        values = [one] * 3
        values[pos] = nan
        yield f"nan-{pos}-{nan:016x}", tuple(values), True
    yield "quiet-A-signaling-B", (quiet_a, snan, one), False
    yield "quiet-A-quiet-C", (quiet_a, one, quiet_b), False
    yield "quiet-B-quiet-C", (one, quiet_a, quiet_b), False
    yield "three-nans", (quiet_b, snan | SIGN, quiet_a), False
    yield "zero-first-product", (0, one, INFINITY), True
    yield "zero-second-product", (SIGN | INFINITY, one, SIGN), False
    yield "mixed-product-quiet", (0, quiet_a, INFINITY), True
    yield "mixed-product-signaling", (SIGN | INFINITY, snan | SIGN, 0), True
    inf_addend = INFINITY ^ (SIGN if op.endswith("add") else 0)
    yield "opposing-infinities", (INFINITY, inf_addend, one), True
    yield "same-sign-infinities", (INFINITY, inf_addend ^ SIGN, one), False
    yield "infinite-product", (one, one, SIGN | INFINITY), False
    yield "infinite-addend", (one, SIGN | INFINITY, one), False


def special_result(op, operands):
    a, b, c = operands
    magnitudes = tuple(bits & ~SIGN for bits in operands)
    a_mag, b_mag, c_mag = magnitudes
    invalid_product = (a_mag, c_mag) in ((0, INFINITY), (INFINITY, 0))
    causes = VXIMZ if invalid_product else 0
    nans = [bits for bits, magnitude in zip(operands, magnitudes) if magnitude > INFINITY]
    if nans:
        if any(not bits & QUIET for bits in nans):
            causes |= VXSNAN
        return nans[0] | QUIET, causes
    product_sign = (a ^ c) & SIGN
    addend_sign = (b & SIGN) ^ (SIGN if op.endswith("sub") else 0)
    infinite_product = INFINITY in (a_mag, c_mag)
    if invalid_product:
        return INFINITY | QUIET, causes
    if infinite_product and b_mag == INFINITY and product_sign != addend_sign:
        return INFINITY | QUIET, VXISI
    direct_sign = product_sign if infinite_product else addend_sign
    return INFINITY | (direct_sign ^ (SIGN if op.startswith("fn") else 0)), 0


def special_fixture(op, precision, rc, ve, label, inputs, alias, sticky, helpers, exceptions):
    load_word, load_fpr, save_fpr = helpers
    fd = 1 if alias == 0 else 1 + alias
    initial = 0x4000000000000000 if not alias else inputs[alias - 1]
    result, causes = special_result(op, inputs)
    status = 0x10000000 | (VE if ve else 0) | sticky  # OX, VE and sticky causes
    if (result & ~SIGN) > INFINITY:
        fprf = 0x11000
    else:
        fprf = 0x9000 if result & SIGN else 0x5000
    if exceptions:
        if causes & ~sticky:
            status |= FX
        if causes | (sticky & ~FX):
            status |= 0x20000000 | causes  # VX
            if ve:
                status |= 0x40000000  # FEX
        if ve and causes:
            result, fprf = initial, 0x4000
    status |= fprf
    cr = (CR_SEED & ~CR1) | ((status >> 4) & CR1) if rc else CR_SEED
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr}
    setup = [*load_word(CR_SEED), 0x7C6FF120,
             0xFC00110C | ((sticky >> 28) & 8) << 12, 0xFD80610C, 0xFE00410C,
             0xFF00010C | ((VE >> 4) << 12 if ve else 0), 0xFF80010C]
    if sticky:
        setup.extend((0xFC80010C | ((sticky >> 24) & 0xF) << 12,
                      0xFD00010C | ((sticky >> 20) & 0xF) << 12))
    if not alias:
        setup.extend(load_fpr(fd, initial, load_word))
    for register, bits in enumerate(inputs, start=2):
        setup.extend(load_fpr(register, bits, load_word))
    setup.extend((0x48000008, 0x60000000))
    target = ((59 if precision == 24 else 63) << 26 | fd << 21 |
              2 << 16 | 3 << 11 | 4 << 6 | OPS[op] << 1 | rc)
    readback = [*save_fpr(fd, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(inputs):
        if 2 + index == fd:
            continue
        gpr = 8 + 2 * index
        readback.extend(save_fpr(2 + index, gpr, 0x190 + 8 * index))
        expected[gpr], expected[gpr + 1] = bits >> 32, bits & 0xFFFFFFFF
    return {
        "name": f"{op}-{precision}-{label}-rc{rc}-ve{int(ve)}-alias{alias}-sticky{sticky:08x}",
        "target": target,
        "target_pc": START + 4 * len(setup),
        "default_bridge": bool(rc or exceptions),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "fpscr_mask": SPECIAL_MASK | (FR_FI if exceptions else 0),
    }


def special_cases(helpers, exceptions):
    for op, precision, record, ve in product(OPS, (24, 53), (0, 1), (False, True)):
        for label, inputs, check_aliases in special_samples(op, precision):
            aliases = range(4) if exceptions and ve and check_aliases else (0,)
            if exceptions and label.startswith("mixed-product"):
                sticky_values = (0, VXSNAN, VXIMZ, VXSNAN | VXIMZ)
            elif exceptions and ve and label in ("quiet-B-quiet-C", "infinite-addend"):
                # Old invalid causes contribute to FEX without suppressing
                # the result of a currently valid operation.
                sticky_values = (0, VXIMZ, FX, VXIMZ | FX)
            else:
                sticky_values = (0,)
            for alias, sticky in product(aliases, sticky_values):
                yield special_fixture(op, precision, record, ve, label, inputs, alias,
                                      sticky, helpers, exceptions)


def prepare_run(case, route, binary, prefs, exceptions):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    if exceptions and route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    command = [str(binary), "--config", str(prefs)]
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    return command, env


def score_run(case, route, child, checks, exceptions, *, collect_output=False):
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        expected = case["expected"].copy()
        if route == "qemu":
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            if set(actual) != {4, 5, 6, 7}:
                raise ValueError("missing QEMU terminal result")
            expected = {reg: value for reg, value in expected.items() if reg < 8}
        else:
            actual = checks["actual_fields"](child.stderr)
        if "fpscr_mask" in case:
            masks = {6: case["fpscr_mask"]}
        else:
            expected[7] = CR_SEED
            if case["record"]:
                expected[7] = (CR_SEED & ~CR1) | ((actual[6] >> 4) & CR1)
            masks = {6: FPSCR_MASK}
            if exceptions:
                masks[6] |= INEXACT_STATUS
                if case["inexact"]:
                    expected[6] |= INEXACT_STATUS
        errors.extend(checks["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(checks["route_errors"](case, route, child.stderr))
        if not errors:
            for reg, bit in ((5, 1), (6, 0x10000), (7, 0x01000000)):
                if not checks["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"scorer accepted a wrong GPR{reg} bit")
    except (KeyError, ValueError) as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (
            f"SCALAR-FP-FUSED {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], child.stdout, child.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, output
    return not errors


def run(case, route, binary, prefs, checks, exceptions, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs, exceptions)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_run(case, route, child, checks, exceptions, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check selected values on QEMU 750")
    parser.add_argument("--exceptions", action="store_true",
                        help="score FX, XX and FI on an exception-enabled build or QEMU")
    parser.add_argument("--special", action="store_true", help="run only NaN and infinity cases")
    args = parser.parse_args()
    if args.qemu and args.special:
        parser.error("QEMU 750 differs from the architecture on selected special-state cases")
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    moves = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
    checks = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
    load_word = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
    helpers = load_word, moves["load_fpr"], moves["save_fpr"]
    cases = [] if args.special else list(cases_for_run(moves, helpers, args.qemu, args.exceptions))
    if not args.qemu:
        cases.extend(special_cases(helpers, args.exceptions))
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    failures = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-fused-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_run(case, route, binary, prefs, args.exceptions)

        def score_one(item, _env, child, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_run(case, route, child, checks, args.exceptions, collect_output=True)

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            failures += not ok
    print(f"SCALAR-FP-FUSED cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
