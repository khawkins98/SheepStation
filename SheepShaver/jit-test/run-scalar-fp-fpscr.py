#!/usr/bin/env python3
"""Independently score scalar FPSCR and CR1 state."""

import argparse
from itertools import product
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
m = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
checker = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
load = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
CR = 0xA5C39E71
FX, FEX, VX = 0x80000000, 0x40000000, 0x20000000
INVALID = 0x01F80700
STICKY_CAUSES = 0x1FF80700
RESERVED = 0x00000800
SEEDS = (0, 0x9BD7047B, 0x18A00510)
SOURCE = 0xF52AE683


def summaries(value):
    value &= ~(FEX | VX | RESERVED)
    if value & INVALID:
        value |= VX
    if (value >> 22) & (value & 0xF8):
        value |= FEX
    return value


def nibble(field):
    return 4 * (7 - field)


def seed_fpscr(raw_seed):
    return [*load(CR), 0x7C6FF120, *m["load_fpr"](28, raw_seed, load),
            0xFC00058E | 255 << 17 | 28 << 11,
            0xFFC0048E, *m["save_fpr"](30, 8, 0x260)]


def fixture(op, operand, rc, raw_seed):
    seed = summaries(raw_seed)
    value, cr = seed, CR
    prefix = seed_fpscr(raw_seed)
    expected = {}
    if op == "mffs":
        word = 0xFC40048E | rc
        expected[5] = seed
    elif op == "mcrfs":
        dest, source = operand
        word = 0xFC000080 | dest << 23 | source << 18
        shift = nibble(dest)
        cr = (CR & ~(15 << shift)) | (((seed >> nibble(source)) & 15) << shift)
        value &= ~((15 << nibble(source)) & (FX | STICKY_CAUSES))
    elif op in ("mtfsb0", "mtfsb1"):
        bit = 1 << (31 - operand)
        word = (0xFC00004C if op == "mtfsb1" else 0xFC00008C) | operand << 21 | rc
        if op == "mtfsb1":
            value |= bit
            if bit & STICKY_CAUSES and not (seed & bit):
                value |= FX
        else:
            value &= ~bit
    else:
        if op == "mtfsfi":
            field, field_value = operand
            mask = 15 << nibble(field)
            source = field_value << nibble(field)
            word = 0xFC00010C | field << 23 | field_value << 12 | rc
        else:
            prefix.extend(m["load_fpr"](2, SOURCE, load))
            mask = sum(15 << nibble(field) for field in range(8) if operand & (128 >> field))
            source = SOURCE
            word = 0xFC00158E | operand << 17 | rc
        value = (seed & ~mask) | (source & mask)
    value = summaries(value)
    if rc:
        cr = (CR & ~0x0F000000) | ((value >> 4) & 0x0F000000)
    expected.update({6: value, 7: cr, 9: seed})
    if op != "mffs":
        prefix.extend((*load(0x12345678), 0x7C651B78))
        expected[5] = 0x12345678
    prefix.extend((0x48000008, 0x60000000))
    suffix = [0xFFE0048E, *m["save_fpr"](31, 10, 0x268), 0x80C1026C, 0x7CE00026]
    if op == "mffs":
        suffix.extend(m["save_fpr"](2, 4, 0x270))
    elif op == "mtfsf":
        suffix.extend(m["save_fpr"](2, 12, 0x280))
        expected.update({12: 0, 13: SOURCE})
    default_bridge = (
        bool(rc)
        or op == "mcrfs"
        or (op == "mtfsb1" and operand == 29)
        or (op == "mtfsfi" and operand[0] == 7 and bool(operand[1] & 4))
    )
    return {
        "name": f"{op}-{operand}-rc{rc}-seed{raw_seed:08x}",
        "target": word,
        "target_pc": 0x10004000 + 4 * len(prefix),
        "default_bridge": default_bridge,
        "expected": expected,
        "words": " ".join(f"{part:08x}" for part in (*prefix, word, *suffix)),
    }


def cases():
    for seed in SEEDS:
        for rc in (0, 1):
            yield fixture("mffs", 0, rc, seed)
            for op, bit in product(("mtfsb0", "mtfsb1"), range(32)):
                if bit == 20:  # Reserved FPSCR bit.
                    continue
                yield fixture(op, bit, rc, seed)
            for field, value in product(range(8), (0, 5, 15)):
                yield fixture("mtfsfi", (field, value & (7 if field == 5 else 15)), rc, seed)
            for mask in range(256):
                yield fixture("mtfsf", mask, rc, seed)
        for dest, source in product(range(8), repeat=2):
            yield fixture("mcrfs", (dest, source), 0, seed)

    # Check every cause with its trap enable set. Compare the first write
    # with a repeat after FX has been cleared and a repeat with FX set.
    for bit, rc in product(range(32), (0, 1)):
        cause = 1 << (31 - bit)
        if cause & STICKY_CAUSES:
            for seed in (0xF8, 0xF8 | cause, 0xF8 | cause | FX):
                yield fixture("mtfsb1", bit, rc, seed)


def arithmetic_fx_cases():
    ox, ux, zx, xx = (1 << bit for bit in (28, 27, 26, 25))
    fi = 1 << 17
    # The fused products have exponents ±1400. Enabled range exceptions
    # adjust them by ∓1536, producing finite, normal results. Squaring
    # (1 + 2^-52) leaves an extra low bit beyond the result precision.
    profiles = (
        ("fmadd-overflow", 29, 0x6BB0000000000000, 0, 0x6BB0000000000000,
         0x3770000000000000, 0x40, ox, ox, 0x4000),
        ("fmadd-overflow-inexact", 29, 0x6BB0000000000001, 0, 0x6BB0000000000001,
         0x3770000000000002, 0x40, ox, ox | xx, 0x4000 | fi),
        ("fmadd-underflow", 29, 0x1430000000000000, 0, 0x1430000000000000,
         0x4870000000000000, 0x20, ux, ux, 0x4000),
        ("fdiv-zero", 18, 0x3FF0000000000000, 0, 0,
         0x7FF0000000000000, 0, zx, zx, 0x5000),
    )
    for name, xo, a, b, c, result, enable, primary, raised, result_flags in profiles:
        # Leave FX clear on a repeated cause, preserve it when explicitly
        # set, and isolate a newly raised XX alongside an existing OX.
        seeds = (0, primary, primary | FX) if raised == primary else (0, primary, raised, raised | FX)
        for old, rc in product(seeds, (0, 1)):
            seed = summaries(old | enable)
            status = summaries(seed | raised | result_flags)
            if raised & ~seed:
                status |= FX
            cr = (CR & ~0x0F000000) | ((status >> 4) & 0x0F000000) if rc else CR
            prefix = seed_fpscr(old | enable)
            for register, bits in ((3, a), (4, b), (5, c)):
                prefix.extend(m["load_fpr"](register, bits, load))
            prefix.extend((0x48000008, 0x60000000))
            word = 0xFC000000 | 2 << 21 | 3 << 16 | 4 << 11 | xo << 1 | rc
            if xo == 29:
                word |= 5 << 6
            suffix = [*m["save_fpr"](2, 4, 0x270), 0xFFE0048E,
                      *m["save_fpr"](31, 10, 0x268), 0x80C1026C, 0x7CE00026]
            yield {
                "name": f"{name}-rc{rc}-seed{old:08x}",
                "target": word,
                "target_pc": 0x10004000 + 4 * len(prefix),
                "default_bridge": True,
                "expected": {4: result >> 32, 5: result & 0xFFFFFFFF, 6: status, 7: cr, 9: seed},
                "words": " ".join(f"{part:08x}" for part in (*prefix, word, *suffix)),
            }


def prepare_run(case, route, binary, prefs, exceptions):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_TEST_HEX=case["words"], NS_USE_JIT="0", NS_TEST_DUMP="1")
    if exceptions:
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    return [str(binary), "--config", str(prefs)], env


def score_run(case, route, result, *, collect_output=False):
    errors = [f"exit={result.returncode}"] if result.returncode else []
    try:
        actual = checker["actual_fields"](result.stderr)
        expected = case["expected"]
        errors.extend(checker["mismatches"](actual, expected))
        if route == "jit":
            errors.extend(checker["route_errors"](case, route, result.stderr))
        if not errors:
            for register, expected_word in expected.items():
                if not checker["mismatches"](actual, {register: expected_word ^ 1}):
                    errors.append(f"scorer accepted a wrong GPR{register} bit")
    except ValueError as exc:
        errors.append(str(exc))
    output = ()
    if errors:
        output = (
            f"FPSCR-STATE {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], result.stdout, result.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, output
    return not errors


def run(case, route, binary, prefs, exceptions, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs, exceptions)
    env["HOME"] = str(home if home is not None else prefs.parent)
    result = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_run(case, route, result, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--exceptions", action="store_true", help="require an exception-enabled binary")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs()
    programs = list(cases())
    if args.exceptions:
        programs.extend(arithmetic_fx_cases())
    routes = ("interpreter", "jit")
    failures = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-fpscr-state-") as directory:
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
            return score_run(case, route, result, collect_output=True)

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(programs, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            failures += not ok
    print(f"FPSCR-STATE cases={len(programs)} runs={len(programs)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
