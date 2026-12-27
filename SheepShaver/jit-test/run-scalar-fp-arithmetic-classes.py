#!/usr/bin/env python3
"""Score scalar arithmetic result classes on both sides of the binary32 boundary."""

import argparse
from collections import Counter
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
START = 0x10004000
CR_SEED = 0xA5C39E71
CR1 = 0x0F000000
FPSCR_MASK = 0x1001F003
MIN_NORMAL = Fraction(2) ** -126
MIN_SUBNORMAL = Fraction(2) ** -149
OPS = {"add": 21, "sub": 20, "mul": 25, "div": 18,
       "madd": 29, "msub": 28, "nmadd": 31, "nmsub": 30}
PROFILES = {
    "single-subnormal": (59, MIN_SUBNORMAL),
    "single-normal": (59, MIN_NORMAL),
    "double-same-value": (63, MIN_SUBNORMAL),
}


def fpr_bits(value, single):
    packed = struct.pack(">d", float(value))
    assert Fraction(struct.unpack(">d", packed)[0]) == value
    if single:
        single_value = struct.unpack(">f", struct.pack(">f", float(value)))[0]
        assert Fraction(single_value) == value
    return int.from_bytes(packed, "big")


def operands(op, result):
    # Use exact ratios, cancellation, and multiply by one. Every source
    # remains representable as binary32 even when the result is subnormal.
    if op == "mul":
        return MIN_NORMAL, result / MIN_NORMAL
    if op == "div":
        return MIN_NORMAL, MIN_NORMAL / result
    delta = -result if op.startswith("n") else result
    left = -MIN_NORMAL if delta < 0 else MIN_NORMAL
    right = left if op.endswith("sub") else -left
    if op in ("add", "sub"):
        return left + delta, right
    return left + delta, right, Fraction(1)


def fixture(op, profile, mode, negative, record, load, save, load_word):
    opcode, magnitude = PROFILES[profile]
    result = -magnitude if negative else magnitude
    setup = [*load_word(CR_SEED), 0x7C6FF120,  # mtcrf 255,r3
             0xFC00110C, 0xFF80010C | mode << 12]  # seed OX, set RN
    for register, operand in enumerate(operands(op, result), 2):
        setup.extend(load(register, fpr_bits(operand, opcode == 59), load_word))
    setup.extend((0x48000008, 0x60000000))  # enter the exact target's JIT block
    rhs_shift = 6 if op == "mul" else 11
    target = opcode << 26 | 1 << 21 | 2 << 16 | 3 << rhs_shift | OPS[op] << 1 | record
    if op not in ("mul", "div", "add", "sub"):
        target |= 4 << 6
    readback = (*save(1, 4, 0x130), 0xFFE0048E, 0xDBE10138, 0x80C1013C, 0x7CE00026)
    result_bits = fpr_bits(result, opcode == 59)
    fprf = 0x08 if negative else 0x04
    if profile == "single-subnormal":
        fprf |= 0x10
    return {
        "name": f"f{op}{'s' if opcode == 59 else ''}-rc{record}-rn{mode}-{profile}-negative{negative}",
        "target": target,
        "target_pc": START + 4 * len(setup),
        "default_bridge": bool(record),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": {4: result_bits >> 32, 5: result_bits & 0xFFFFFFFF, 6: 0x10000000 | mode | fprf << 12},
        "record": record,
        "binary32_subnormal": profile == "single-subnormal",
    }


# Destination, left source, right source: the five partitions of three
# register roles. Noncommutative cases distinguish the two source fields.
REGISTER_LAYOUTS = {
    "distinct": (1, 2, 3),
    "dest-left": (2, 2, 3),
    "dest-right": (3, 2, 3),
    "shared-source": (1, 2, 2),
    "all-equal": (2, 2, 2),
}


def overlap_fixture(op, opcode, mode, negative, record, layout, load, save, load_word):
    dest, left, right = REGISTER_LAYOUTS[layout]
    a = Fraction(-3 if negative else 3, 4)
    b = a if left == right else Fraction(3, 2)
    result = {"add": a + b, "sub": a - b, "mul": a * b, "div": a / b}[op]
    result_bits = fpr_bits(result, opcode == 59)
    if not result and mode == 3:
        result_bits |= 1 << 63
    if not result:
        fprf = 0x12 if result_bits >> 63 else 0x02
    else:
        fprf = 0x08 if result < 0 else 0x04

    setup = [*load_word(CR_SEED), 0x7C6FF120, 0xFC00110C, 0xFF80010C | mode << 12]
    sources = {left: fpr_bits(a, opcode == 59), right: fpr_bits(b, opcode == 59)}
    for register, bits in sources.items():
        setup.extend(load(register, bits, load_word))
    if dest not in sources:
        setup.extend(load(dest, fpr_bits(Fraction(7), opcode == 59), load_word))
    setup.extend((0x48000008, 0x60000000))
    rhs_shift = 6 if op == "mul" else 11
    target = opcode << 26 | dest << 21 | left << 16 | right << rhs_shift | OPS[op] << 1 | record
    readback = [*save(dest, 4, 0x130), 0xFFE0048E, 0xDBE10138, 0x80C1013C, 0x7CE00026]
    expected = {4: result_bits >> 32, 5: result_bits & 0xFFFFFFFF, 6: 0x10000000 | mode | fprf << 12}
    for slot, (register, bits) in enumerate((reg, bits) for reg, bits in sources.items() if reg != dest):
        output = 8 + 2 * slot
        readback.extend(save(register, output, 0x140 + 8 * slot))
        expected[output] = bits >> 32
        expected[output + 1] = bits & 0xFFFFFFFF
    return {
        "name": f"f{op}{'s' if opcode == 59 else ''}-rc{record}-rn{mode}-{layout}-negative{negative}",
        "target": target,
        "target_pc": START + 4 * len(setup),
        "default_bridge": bool(record),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "record": record,
        "binary32_subnormal": False,
    }


NAN_OPERATIONS = ("add", "sub", "mul", "div")
NAN_STATUS_MASK = FPSCR_MASK | 0xE1000000  # FX, FEX, VX and VXSNAN


def nan_fixture(op, primary, record, destination, pattern, load, save, load_word, exceptions):
    # Use exactly representable binary32 NaN payloads in opcode 59.
    a_quiet = 0xFFF8000200000000 | int(primary == 63)
    b_quiet = 0x7FF8008000000000 | (4 if primary == 63 else 0)
    quiet = 1 << 51
    left, right, result, signaling = {
        "quiet-signaling": (a_quiet, b_quiet ^ quiet, a_quiet, True),
        "signaling-quiet": (a_quiet ^ quiet, b_quiet, a_quiet, True),
        "quiet-quiet": (a_quiet, b_quiet, a_quiet, False),
        "finite-signaling": (0x3FF0000000000000, b_quiet ^ quiet, b_quiet, True),
    }[pattern]
    setup = [*load_word(CR_SEED), 0x7C6FF120, 0xFC00110C]  # CR, OX, VE clear
    for register, bits in ((2, left), (3, right)):
        setup.extend(load(register, bits, load_word))
    setup.extend((0x48000008, 0x60000000))
    rhs_shift = 6 if op == "mul" else 11
    target = primary << 26 | destination << 21 | 2 << 16 | 3 << rhs_shift | OPS[op] << 1 | record
    readback = [*save(destination, 4, 0x130), 0xFFE0048E, 0xDBE10138, 0x80C1013C, 0x7CE00026]
    status = 0x10011000  # Seeded OX and the QNaN class
    if exceptions and signaling:
        status |= 0xA1000000  # FX, VX and VXSNAN
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status}
    for register, output, bits in ((2, 8, left), (3, 10, right)):
        if register != destination:
            readback.extend(save(register, output, 0x140 + 8 * (register - 2)))
            expected[output], expected[output + 1] = bits >> 32, bits & 0xFFFFFFFF
    return {
        "name": f"f{op}{'s' if primary == 59 else ''}-{pattern}-rc{record}-dest{destination}",
        "target": target,
        "target_pc": START + 4 * len(setup),
        "default_bridge": bool(record or exceptions),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "record": record,
        "binary32_subnormal": False,
        "exceptions": exceptions,
    }


def prepare_run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    command = [str(binary), "--config", str(prefs)]
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if case.get("exceptions"):
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    return command, env


def score_run(case, route, child, checks, *, collect_output=False):
    errors = [f"exit={child.returncode}"] if child.returncode else []
    qemu_difference = False
    try:
        if route == "qemu":
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            if set(actual) != {4, 5, 6, 7}:
                raise ValueError("missing QEMU terminal result")
        else:
            actual = checks["actual_fields"](child.stderr)
        expected = case["expected"].copy()
        expected[7] = CR_SEED
        if case["record"]:
            status = expected[6] if case.get("exceptions") else actual[6]
            expected[7] = (CR_SEED & ~CR1) | ((status >> 4) & CR1)
        if route == "qemu" and case["binary32_subnormal"]:
            # PEM §3.3.4 scores the binary32 result. QEMU 750 classifies
            # the widened value, which has the same sign and normal class.
            qemu_difference = (actual[6] ^ expected[6]) & 0x0001F000 == 0x10000
            if qemu_difference:
                expected[6] ^= 0x10000
        masks = {6: NAN_STATUS_MASK if case.get("exceptions") else FPSCR_MASK}
        errors.extend(checks["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(checks["route_errors"](case, route, child.stderr))
        if not errors:
            controls = [(5, 1), (6, 0x10000), (7, 0x01000000)]
            controls.extend((reg, 1) for reg in expected if reg >= 8)
            for reg, bit in controls:
                if not checks["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"scorer accepted a wrong GPR{reg} bit")
    except ValueError as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (
            f"SCALAR-FP-CLASS {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], child.stdout, child.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, qemu_difference, output
    return not errors, qemu_difference


def run(case, route, binary, prefs, checks, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_run(case, route, child, checks, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check results and state on QEMU 750")
    parser.add_argument("--nan-exceptions", action="store_true",
                        help="check NaN result and status on an exception-enabled binary")
    args = parser.parse_args()
    if args.qemu and args.nan_exceptions:
        parser.error("the maintained QEMU run covers result classes")
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    checks = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
    helpers = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
    load = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
    cases = [] if args.nan_exceptions else [
        fixture(*fields, helpers["load_fpr"], helpers["save_fpr"], load)
        for fields in product(OPS, PROFILES, range(4), (False, True), range(2))
    ]
    if not args.qemu:
        cases.extend(
            nan_fixture(*fields, helpers["load_fpr"], helpers["save_fpr"], load, args.nan_exceptions)
            for fields in product(NAN_OPERATIONS, (59, 63), (0, 1), (1, 2, 3),
                                  ("quiet-signaling", "signaling-quiet", "quiet-quiet", "finite-signaling"))
        )
    if not args.qemu and not args.nan_exceptions:
        cases.extend(
            overlap_fixture(*fields, helpers["load_fpr"], helpers["save_fpr"], load)
            for fields in product(NAN_OPERATIONS, (59, 63), range(4), (False, True), range(2), REGISTER_LAYOUTS)
        )
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    counts = Counter()
    failures = 0
    qemu_differences = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-classes-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_run(case, route, binary, prefs)

        def score_one(item, _env, child, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_run(case, route, child, checks, collect_output=True)

        for (_, route), (success, qemu_difference, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            counts[route] += 1
            failures += not success
            qemu_differences += qemu_difference
    print(f"SCALAR-FP-CLASS cases={len(cases)} runs={sum(counts.values())} "
          f"failures={failures} qemu-class-differences={qemu_differences}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
