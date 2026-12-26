#!/usr/bin/env python3
"""Check the signed-zero result of MPC7400 non-IEEE scalar arithmetic."""

import argparse
from fractions import Fraction
from itertools import product
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]

SIGN = FUSED["SIGN"]
NI = 4
OPS = {"fadd": 21, "fsub": 20, "fmul": 25, "fdiv": 18, **FUSED["OPS"], "frsp": 12}


def near_zero_round(value, unit, mode):
    """Round the magnitude to the target spacing around the subnormal range."""
    magnitude = abs(value)
    whole, remainder = divmod(magnitude / unit, 1)
    if mode == 0:
        increment = remainder > Fraction(1, 2) or (remainder == Fraction(1, 2) and whole & 1)
    else:
        increment = remainder and ((mode == 2 and value > 0) or (mode == 3 and value < 0))
    return (whole + bool(increment)) * unit


def widened_bits(magnitude, negative):
    encoded = struct.pack(">d", float(magnitude))
    assert Fraction(struct.unpack(">d", encoded)[0]) == magnitude
    return int.from_bytes(encoded, "big") | (SIGN if negative else 0)


def samples(precision, sign, minimum, unit):
    next_normal = minimum + unit
    yield "fadd", "min-subnormal", (sign * next_normal, -sign * minimum, 0), sign * unit
    yield "fsub", "min-subnormal", (sign * next_normal, sign * minimum, 0), sign * unit
    yield "fmul", "half-min-normal", (sign * minimum, 0, Fraction(1, 2)), sign * minimum / 2
    yield "fdiv", "half-min-normal", (sign * minimum, 2, 0), sign * minimum / 2
    for op in FUSED["OPS"]:
        left = -sign * minimum if op.startswith("fn") else sign * minimum
        yield op, "half-min-normal", (left, 0, Fraction(1, 2)), sign * minimum / 2
    yield "fmul", "min-normal", (sign * minimum, 0, 1), sign * minimum
    for label, factor in (
        ("normal-boundary-midpoint", 1 - Fraction(2) ** -precision),
        ("zero-boundary-midpoint", Fraction(2) ** -precision),
    ):
        exact = sign * minimum * factor
        yield "fmul", label, (sign * minimum, 0, factor), exact
        if precision == 24:
            yield "frsp", label, (0, exact, 0), exact
    if precision == 24:
        yield "frsp", "half-min-normal", (0, sign * minimum / 2, 0), sign * minimum / 2
        yield "frsp", "min-normal", (0, sign * minimum, 0), sign * minimum


def fixture(op, label, precision, source, exact, minimum, unit, mode, ni, record, *, nan_bits=None, exceptions=False):
    rn_ni = mode | (NI if ni else 0)
    setup = [*LOAD(FUSED["CR_SEED"]), 0x7C6FF120,
             0xFC00110C, 0xFF80010C | rn_ni << 12]
    setup.extend((0xFFE0048E, *MOVES["save_fpr"](31, 14, 0x1B0)))
    operands = {
        "frsp": (3,),
        "fmul": (2, 4),
        **{fused: (2, 3, 4) for fused in FUSED["OPS"]},
    }.get(op, (2, 3))
    sources = {reg: FUSED["fpr_bits"](source[reg - 2], 53 if op == "frsp" else precision)
               for reg in operands}
    if nan_bits is not None:
        sources[2] = nan_bits
    for register, value in sources.items():
        setup.extend(MOVES["load_fpr"](register, value, LOAD))
    setup.extend((0x48000008, 0x60000000))
    primary = 63 if op == "frsp" or precision == 53 else 59
    target = primary << 26 | 1 << 21 | OPS[op] << 1 | record
    for reg, shift in ((2, 16), (3, 11), (4, 6)):
        if reg in sources:
            target |= reg << shift
    magnitude = near_zero_round(exact, unit, mode)
    if ni and 0 < magnitude < minimum:
        magnitude = 0
    result = nan_bits if nan_bits is not None else widened_bits(magnitude, exact < 0)
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188,
                0x80C1018C, 0x7CE00026]
    # Status meanings beyond the RN/NI controls are implementation-defined
    # in NI mode. CR1 still copies the real summary in each record form.
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: rn_ni, 15: rn_ni}
    for reg, value in sources.items():
        index = reg - 2
        gpr = 8 + 2 * index
        readback.extend(MOVES["save_fpr"](reg, gpr, 0x190 + 8 * index))
        expected[gpr], expected[gpr + 1] = value >> 32, value & 0xFFFFFFFF
    form = op + ("s" if precision == 24 and op != "frsp" else "")
    return {
        "name": f"{form}-{label}-sign{'-' if exact < 0 else '+'}-ni{int(ni)}-rn{mode}-rc{record}",
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": bool(record or exceptions),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "record": record,
    }


def programs(exceptions=False):
    for precision, sign in product((24, 53), (1, -1)):
        exponent = -126 if precision == 24 else -1022
        minimum = Fraction(2) ** exponent
        unit = minimum * Fraction(2) ** (1 - precision)
        for (op, label, sources, exact), mode, ni, record in product(
                samples(precision, sign, minimum, unit), range(4), (False, True), (0, 1)):
            yield fixture(op, label, precision, sources, exact, minimum, unit, mode, ni, record, exceptions=exceptions)

    # A binary32 conversion drops bit zero of this quiet NaN. The NI
    # subnormal rule leaves the opcode-59 NaN result's FPR payload intact.
    for negative, mode, ni, record in product((False, True), range(4), (False, True), (0, 1)):
        bits = 0x7FF8000000000001 | (SIGN if negative else 0)
        minimum = Fraction(2) ** -126
        yield fixture("fadd", f"nan-payload-{'negative' if negative else 'positive'}",
                      24, (0, 1, 0), 0, minimum, minimum / 2**23,
                      mode, ni, record, nan_bits=bits, exceptions=exceptions)


def prepare_run(case, route, binary, prefs, exceptions):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    if exceptions:
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    return [str(binary), "--config", str(prefs)], env


def score_run(case, route, child, *, collect_output=False):
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        actual = CHECKS["actual_fields"](child.stderr)
        expected = case["expected"].copy()
        cr = FUSED["CR_SEED"]
        if case["record"]:
            cr = (cr & ~FUSED["CR1"]) | ((actual[6] >> 4) & FUSED["CR1"])
        expected[7] = cr
        masks = {6: 7, 15: 7}
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            for register, bit in ((4, 0x80000000), (5, 1), (6, NI), (15, NI), (7, 0x01000000)):
                wrong = {register: expected[register] ^ bit}
                if not CHECKS["mismatches"](actual, wrong, masks):
                    errors.append(f"accepted wrong GPR{register} expectation")
    except ValueError as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (f"SCALAR-FP-NI {case['name']} {route}: {', '.join(errors)}",)
        if not collect_output:
            print(output[0])
    if collect_output:
        return not errors, output
    return not errors


def run(case, route, binary, prefs, exceptions, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs, exceptions)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_run(case, route, child, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--exceptions", action="store_true", help="require the exception-enabled build")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs()
    cases = list(programs(args.exceptions))
    routes = ("interpreter", "jit")
    binary = args.binary.resolve()
    failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-ni-") as directory:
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
            return score_run(case, route, child, collect_output=True)

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
            failures += not ok
    print(f"SCALAR-FP-NI cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
