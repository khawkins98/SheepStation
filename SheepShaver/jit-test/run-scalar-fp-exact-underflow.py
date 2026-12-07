#!/usr/bin/env python3
"""Check the PowerPC enabled underflow rule for exact scalar results."""

import argparse
from fractions import Fraction
from itertools import product
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
SIGN, CR_SEED, CR1 = (FUSED[field] for field in ("SIGN", "CR_SEED", "CR1"))
FX, FEX, UX, UE = 0x80000000, 0x40000000, 0x08000000, 0x20
FPSCR_MASK = 0xFE07F023
SEED_MASK = FX | FEX | UX | UE | 3
OPS = {"fadd": 21, "fsub": 20, "fmul": 25, "fdiv": 18, **FUSED["OPS"]}
TWO = Fraction(2)


def signed_bits(value, negative):
    return FUSED["fpr_bits"](value, 53) | (SIGN if negative else 0)


def operands(op, precision, value, negative, record):
    if op == "frsp":
        word = 63 << 26 | 1 << 21 | 3 << 11 | 12 << 1 | record
        return word, (0, signed_bits(value, negative), 0)

    pre_negative = negative ^ op.startswith("fn")
    word = (59 if precision == 24 else 63) << 26 | 1 << 21 | 2 << 16
    word |= OPS[op] << 1 | record
    a = signed_bits(value, pre_negative)
    if op == "fmul":
        word |= 4 << 6
        return word, (signed_bits(value * 2, pre_negative), 0, signed_bits(TWO**-1, False))
    if op == "fdiv":
        word |= 3 << 11
        return word, (signed_bits(value * 2, pre_negative), signed_bits(TWO, False), 0)
    if op in FUSED["OPS"]:
        word |= 3 << 11 | 4 << 6
        return word, (signed_bits(value * 2, pre_negative),
                      signed_bits(0, pre_negative ^ op.endswith("sub")),
                      signed_bits(TWO**-1, False))
    word |= 3 << 11
    return word, (a, signed_bits(0, pre_negative ^ (op == "fsub")), 0)


def fixture(op, precision, label, value, tiny, negative, mode, record, enable, sticky, fx_seed):
    word, inputs = operands(op, precision, value, negative, record)
    setup = [
        *LOAD(CR_SEED), 0x7C6FF120,
        0xFC80010C | (0x8000 if sticky else 0),
        0xFC00010C | (0x8000 if fx_seed else 0),
        0xFF00010C | (0x2000 if enable else 0),
        0xFF80010C | mode << 12,
    ]
    for reg, bits in enumerate(inputs, 2):
        setup.extend(MOVES["load_fpr"](reg, bits, LOAD))
    setup.extend((0xFFE0048E, *MOVES["save_fpr"](31, 10, 0x198), 0x48000008, 0x60000000))
    adjusted = enable and tiny
    output = value * TWO ** (192 if precision == 24 else 1536) if adjusted else value
    result = signed_bits(output, negative)
    fprf = (0x08 if negative else 0x04) if value else (0x12 if negative else 0x02)
    if tiny and not adjusted:
        fprf |= 0x10
    seed = mode | (UE if enable else 0)
    if sticky:
        seed |= UX | (FEX if enable else 0)
    if fx_seed:
        seed |= FX
    status = seed | (fprf << 12)
    if adjusted:
        status |= UX | FEX
        if not sticky:
            status |= FX
    cr = (CR_SEED & ~CR1) | ((status >> 4) & CR1) if record else CR_SEED
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 11: seed}
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(inputs):
        low_gpr = 12 + 2 * index
        readback.extend(MOVES["save_fpr"](2 + index, low_gpr, 0x1A0 + 8 * index))
        expected[low_gpr], expected[low_gpr + 1] = bits >> 32, bits & 0xFFFFFFFF
    name = f"{op}-{precision}-{label}-neg{int(negative)}-rn{mode}-rc{record}-ue{int(enable)}"
    return dict(name=f"{name}-ux{int(sticky)}-fx{int(fx_seed)}", target=word,
                target_pc=FUSED["START"] + 4 * len(setup), default_bridge=True, expected=expected,
                words=" ".join(f"{part:08x}" for part in (*setup, word, *readback)))


def cases(qemu):
    widths = [(op, width) for op, width in product(OPS, (24, 53))] + [("frsp", 24)]
    for (op, width), negative, mode, record in product(
            widths, (False, True), (0, 3) if qemu else range(4), (1,) if qemu else (0, 1)):
        minimum_normal = TWO ** (-126 if width == 24 else -1022)
        minimum_subnormal = minimum_normal / TWO ** (width - 1)
        profiles = (
            ("zero", 0, False),
            ("normal-boundary", minimum_normal, False),
            ("min-subnormal", minimum_subnormal, True),
            ("max-subnormal", minimum_normal - minimum_subnormal, True),
        )
        for (label, value, tiny), enable in product(profiles, (False, True)):
            # QEMU 750 reports the widened FPR class for unadjusted binary32
            # subnormals. Keep the architecture-based check on both local routes.
            if qemu and tiny and width == 24 and not enable:
                continue
            yield fixture(op, width, label, value, tiny, negative, mode, record, enable, False, False)
            if not qemu and tiny and enable:
                for fx_seed in (False, True):
                    yield fixture(op, width, label, value, tiny, negative, mode, record, enable, True, fx_seed)


def run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    expected = case["expected"]
    argv = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        argv = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
        expected = {register: value for register, value in expected.items() if register < 8}
    else:
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    child = subprocess.run(argv, env=env, text=True, capture_output=True, timeout=30)
    errors = [f"exit={child.returncode}"] if child.returncode else []
    masks = {6: FPSCR_MASK, 11: SEED_MASK}
    try:
        if route == "qemu":
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
        else:
            actual = CHECKS["actual_fields"](child.stderr)
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            for register, bit in ((5, 1), (6, FX), (7, 0x01000000), (11, UX)):
                if register in expected and not CHECKS["mismatches"](
                        actual, {register: expected[register] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{register} expectation")
    except ValueError as failure:
        errors.append(str(failure))
    if errors:
        print(f"SCALAR-FP-EXACT-UNDERFLOW {case['name']} {route}: {', '.join(errors)}")
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check selected QEMU 750 cases")
    args = parser.parse_args()
    binary = args.binary.resolve()
    programs = tuple(cases(args.qemu))
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-exact-underflow-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(run(case, route, binary, prefs) for case, route in product(programs, routes))
    print(f"SCALAR-FP-EXACT-UNDERFLOW cases={len(programs)} runs={len(programs)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
