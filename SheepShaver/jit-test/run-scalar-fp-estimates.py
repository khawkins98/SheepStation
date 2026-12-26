#!/usr/bin/env python3
"""Check scalar reciprocal estimates against architecture bounds and special values."""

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
moves = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
checks = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
load = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
CR = 0xA5C39E71
SIGN, INF, QUIET = 1 << 63, 0x7FF0000000000000, 1 << 51
# Low payload bits distinguish binary64 propagation from a conversion to single.
SNAN, QNAN = 0x7FF02468A0000001, 0xFFF82468A0000001
OX, UX, XX = 0x10000000, 0x08000000, 0x02000000
ZX, VXSNAN, VXSQRT = 0x04000000, 0x01000000, 0x00000200
STATUS = 0x1001F003
EXCEPTION = 0xA5000200


def fixture(op, mode, record, alias, label, source, expected, cause, number=None, enable=0,
            seed=OX, result_class=None):
    setup = [*load(CR), 0x7C6FF120, 0xFC00010C | ((seed >> 28) & 15) << 12,
             0xFC80010C | ((seed >> 24) & 15) << 12, 0xFE00410C,
             0xFE80010C | ((seed >> 8) & 15) << 12,
             0xFF00010C | (enable >> 4) << 12, 0xFF80010C | mode << 12,
             *moves["load_fpr"](2, source, load), *moves["load_fpr"](1, 0x4000000000000000, load),
             0x48000008, 0x60000000]
    target = ((59 << 26 | 24 << 1) if op == "fres" else (63 << 26 | 26 << 1))
    dest = 2 if alias else 1
    target |= dest << 21 | 2 << 11 | record
    readback = [*moves["save_fpr"](dest, 4, 0x230),
                0xFFE0048E, *moves["save_fpr"](31, 10, 0x238), 0x80C1023C, 0x7CE00026]
    if not alias:
        readback.extend(moves["save_fpr"](2, 8, 0x240))
    return dict(name=f"{op}-{label}-rn{mode}-rc{record}-alias{int(alias)}",
                op=op, mode=mode, record=record, alias=alias, expected=expected, enable=enable,
                cause=cause, source=source, number=number, target=target,
                seed=seed, result_class=result_class,
                target_pc=0x10004000 + 4*len(setup), default_bridge=True,
                words=" ".join(f"{part:08x}" for part in (*setup, target, *readback)))


def bits(number):
    return int.from_bytes(struct.pack(">d", float(number)), "big")


def exactly_single(value):
    try:
        narrowed = struct.unpack(">f", struct.pack(">f", value))[0]
    except OverflowError:
        return False
    return narrowed == value


def range_cases(qemu, enabled_cases):
    # Powers of two witness range handling without depending on estimate
    # mantissa tables. OE and UE keep the adjusted result in a double FPR.
    modes = (0, 3) if qemu else range(4)
    for rn, rc, alias, negative in product(modes, (0, 1), (False, True), (False, True)):
        sign = SIGN if negative else 0
        normal_class = 8 if negative else 4
        if not qemu:
            rounds_out = rn == (3 if negative else 2)
            overflow = INF if rn == 0 or rounds_out else 0x47EFFFFFE0000000
            overflow_class = ((9 if negative else 5) if overflow == INF else normal_class)
            for exponent in (-200, -140):
                yield fixture("fres", rn, rc, alias, f"overflow-{exponent}",
                              bits(Fraction(2)**exponent) | sign, overflow | sign, OX | XX,
                              seed=0, result_class=overflow_class)
            yield fixture("fres", rn, rc, alias, "exact-tiny-single-input",
                          bits(Fraction(2)**127) | sign, bits(Fraction(2)**-127) | sign, 0,
                          seed=0, result_class=normal_class | 0x10)
            tiny = bits(Fraction(2)**-149) if rounds_out else 0
            tiny_class = normal_class | 0x10 if rounds_out else (0x12 if negative else 2)
            yield fixture("fres", rn, rc, alias, "underflow", bits(Fraction(2)**200) | sign,
                          tiny | sign, UX | XX, seed=0, result_class=tiny_class)
        if enabled_cases:
            adjusted = [
                ("overflow-adjusted", -200, 8, OX, 0x40),
                ("underflow-adjusted", 200, -8, UX, 0x20),
                ("exact-subnormal-adjusted", 128, 64, UX, 0x20),
            ]
            if not qemu:
                adjusted.extend((
                    ("overflow-adjusted-single-input", -140, -52, OX, 0x40),
                    ("exact-subnormal-adjusted-single-input", 127, 65, UX, 0x20),
                ))
            for label, exponent, rebased, cause, enable in adjusted:
                yield fixture("fres", rn, rc, alias, label, bits(Fraction(2)**exponent) | sign,
                              bits(Fraction(2)**rebased) | sign, cause, enable=enable,
                              seed=0, result_class=normal_class)


def cases(qemu, enabled_cases):
    for op, mode, record, alias in product(("fres", "frsqrte"), (0, 3) if qemu else range(4), (0, 1), (False, True)):
        special = [
            ("positive-zero", 0, INF, ZX), ("negative-zero", SIGN, SIGN | INF, ZX),
            ("positive-inf", INF, 0, 0),
            ("negative-inf", SIGN | INF, SIGN if op == "fres" else INF | QUIET, 0 if op == "fres" else VXSQRT),
            ("snan", SNAN, SNAN | QUIET, VXSNAN), ("qnan", QNAN, QNAN, 0),
        ]
        if op == "frsqrte":
            special.append(("negative-normal", 0xBFF0000000000000, INF | QUIET, VXSQRT))
        # QEMU differs on selected special results, enabled writes and single
        # subnormal FPRF. Its cross-check covers finite bounds and adjusted range.
        if not qemu:
            for label, source, expected, cause in special:
                yield fixture(op, mode, record, alias, label, source, expected, cause)
                if enabled_cases and cause:
                    enable = 0x10 if cause == ZX else 0x80
                    yield fixture(op, mode, record, alias, label+"-enabled", source, expected, cause, enable=enable)
                    yield fixture(op, mode, record, alias, label+"-repeat", source, expected, cause,
                                  enable=enable, seed=OX | cause)
        values = [Fraction(3), Fraction(5, 4), Fraction(2)**-120, Fraction(2)**120, Fraction(7, 2)]
        if op == "fres":
            if not qemu:
                values.extend((Fraction(2)**128, Fraction(2)**140))
            values.extend(-value for value in values[:])
        else:
            values.extend((Fraction(2)**-200, Fraction(2)**200, Fraction(2)**-1000, Fraction(2)**1000))
        for index, number in enumerate(values):
            source = bits(number)
            yield fixture(op, mode, record, alias, f"normal{index}", source, None, 0, number,
                          seed=0 if op == "frsqrte" else OX)
            if enabled_cases and op == "frsqrte" and index >= 5:
                yield fixture(op, mode, record, alias, f"wide-ze{index}", source, None, 0, number,
                              enable=0x10, seed=0)
    yield from range_cases(qemu, enabled_cases)


def score(case, actual, route, exceptions):
    observed = actual[4] << 32 | actual[5]
    expected = case["expected"]
    errors = []
    suppressed = bool(case["enable"] and case["cause"] & (ZX | VXSNAN | VXSQRT))
    if suppressed:
        expected = case["source"] if case["alias"] else 0x4000000000000000
    if expected is None:
        if observed & INF == INF or observed in (0, SIGN):
            errors.append(f"nonfinite or zero estimate {observed:016x}")
        else:
            y = Fraction(struct.unpack(">d", observed.to_bytes(8, "big"))[0])
            x = case["number"]
            if case["op"] == "fres":
                if abs(y*x - 1) > Fraction(1, 256):
                    errors.append("outside reciprocal bound")
            elif y <= 0 or not Fraction(31, 32)**2 <= y*y*x <= Fraction(33, 32)**2:
                errors.append("outside reciprocal-square-root bound")
            elif route != "qemu" and exactly_single(x) and not exactly_single(y):
                errors.append("square-root estimate is not representable in binary32")
        fprf = 8 if case["number"] < 0 else 4
        if case["op"] == "fres" and abs(case["number"]) > Fraction(2)**126:
            fprf |= 0x10
    else:
        if observed != expected:
            errors.append(f"result={observed:016x} expected={expected:016x}")
        sign = bool(expected & SIGN)
        if expected & INF == INF:
            fprf = 0x11 if expected & (INF - 1) & 0x000FFFFFFFFFFFFF else (9 if sign else 5)
        else:
            fprf = 0x12 if sign else 2
    if suppressed:
        fprf = 4
    if case["result_class"] is not None:
        fprf = case["result_class"]
    fpscr = case["seed"] | fprf << 12 | case["mode"] | case["enable"]
    mask = STATUS
    if case["op"] == "frsqrte" and case["number"] is not None:
        mask |= UX
    if exceptions:
        mask |= EXCEPTION | 0x40000090
        if case["number"] is not None:
            # The estimate's FI is undefined and the model may raise FX
            # through that inexact calculation.
            mask &= ~0x80000000
        cause = case["cause"]
        fpscr |= cause
        if cause & ~case["seed"]:
            fpscr |= 0x80000000
        if case["result_class"] is not None:
            mask |= UX | XX | 0x60
        if cause & (VXSNAN | VXSQRT):
            fpscr |= 0x20000000
        if case["enable"] and case["cause"]:
            fpscr |= 0x40000000
    cr = CR if not case["record"] else (CR & ~0x0F000000) | ((actual[6] >> 4) & 0x0F000000)
    registers = {6: fpscr, 7: cr}
    if route != "qemu" and not case["alias"]:
        registers[8], registers[9] = case["source"] >> 32, case["source"] & 0xFFFFFFFF
    return errors + checks["mismatches"](actual, registers, {6: mask})


def prepare_run(case, route, binary, prefs, exceptions):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_TEST_HEX=case["words"], NS_USE_JIT="0", NS_TEST_DUMP="1")
    command = [str(binary), "--config", str(prefs)]
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    if exceptions and route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    return command, env


def score_run(case, route, result, exceptions, *, collect_output=False):
    result.check_returncode()
    if route == "qemu":
        actual = {int(reg): int(bits,16) for reg,bits in re.findall(r"\br([4567])=([0-9a-f]{8})\b", result.stdout)}
    else:
        actual = checks["actual_fields"](result.stderr)
    errors = score(case, actual, route, exceptions or route == "qemu")
    if not errors:
        wrong_class = {**actual, 6: actual[6] ^ 0x1000}
        wrong_condition = {**actual, 7: actual[7] ^ 0x01000000}
        wrong_result = {**actual, 4: actual[4] ^ 0x80000000}
        if any(not score(case, wrong, route, exceptions or route == "qemu")
               for wrong in (wrong_class, wrong_condition, wrong_result)):
            errors.append("scorer accepted an incorrect result or state")
        if (route != "qemu" and case["op"] == "frsqrte" and case["number"] is not None
                and exactly_single(case["number"])):
            wider_result = {**actual, 5: actual[5] ^ 1}
            if not score(case, wider_result, route, exceptions):
                errors.append("scorer accepted an estimate outside binary32")
    if route == "jit":
        errors.extend(checks["route_errors"](case, route, result.stderr))
    output = ()
    if errors:
        output = (f"SCALAR-ESTIMATE {case['name']} {route} FAIL: {', '.join(errors)}",)
        if not collect_output:
            print(output[0])
    if collect_output:
        return not errors, output
    return not errors


def run(case, route, binary, prefs, exceptions, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs, exceptions)
    env["HOME"] = str(home if home is not None else prefs.parent)
    result = subprocess.run(command, capture_output=True, text=True, env=env, timeout=30, check=True)
    return score_run(case, route, result, exceptions, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    parser.add_argument("--exceptions", action="store_true")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    programs = list(cases(args.qemu, args.exceptions or args.qemu))
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    failures = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-estimate-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_run(case, route, binary, prefs, args.exceptions)

        def score_one(item, _env, result, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_run(case, route, result, args.exceptions, collect_output=True)

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(programs, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
            failures += not ok
    print(f"SCALAR-ESTIMATE cases={len(programs)} runs={len(programs)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
