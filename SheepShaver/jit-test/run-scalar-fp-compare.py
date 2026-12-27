#!/usr/bin/env python3
"""Check scalar FP comparisons, condition fields and invalid causes."""

import argparse
from itertools import product
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
if str(here) not in sys.path:
    sys.path.insert(0, str(here))
import conformance_pool  # noqa: E402
moves = runpy.run_path(str(here / "run-scalar-fp-moves.py"))
checks = runpy.run_path(str(here / "run-merge-unpack-alias.py"))
load_word = runpy.run_path(str(here / "run-scalar-fp-conversions.py"))["load_r3"]
snan = moves["SNAN"]
qnan = moves["QNAN"]
sign = moves["SIGN"]
inf = moves["INFINITY"]
FX, FEX, VX = 0x80000000, 0x40000000, 0x20000000
VXSNAN, VXVC = 0x01000000, 0x00080000
OLD_CAUSES = (0, VXSNAN, VXVC, VXSNAN | VXVC, FX | VXSNAN | VXVC)
samples = (
    (0, sign, 2, False),
    (sign, sign, 2, True),
    (1 | sign, 1, 8, False),
    (inf, 0x3FF0000000000000, 4, False),
    (sign | inf, inf, 8, False),
    (qnan, 0, 1, False),
    (0, snan, 1, False),
    (snan, qnan, 1, False),
    (qnan, qnan, 1, True),
    (snan, snan, 1, True),
)

def mtfsfi(field, nibble):
    return 0xFC00010C | field << 23 | nibble << 12

def fixture(ordered, field, ve, sample, exceptions, old):
    a, b, cc, overlap = sample
    cr_seed = 0xA5C39E71
    fs_seed = 0x1007B003 | (0x80 if ve else 0) | old
    setup = [*load_word(cr_seed), 0x7C6FF120,
             mtfsfi(0, (fs_seed >> 28) & 15), mtfsfi(1, (old >> 24) & 15),
             mtfsfi(2, (old >> 20) & 15), mtfsfi(3, (fs_seed >> 16) & 15),
             mtfsfi(4, 0xB), mtfsfi(6, 8 if ve else 0), mtfsfi(7, 3)]
    setup.extend(moves["load_fpr"](2, a, load_word))
    if not overlap:
        setup.extend(moves["load_fpr"](3, b, load_word))
    setup.extend((0x48000008, 0x60000000))
    target = 0xFC000000 | field << 23 | 2 << 16 | (2 if overlap else 3) << 11 | (32 if ordered else 0) << 1
    readback = [*moves["save_fpr"](2, 4, 0x130),
                0xFFE0048E, 0xDBE10138, 0x80C1013C, 0x7CE00026]
    cr_shift = (7 - field) * 4
    expected = {4: a >> 32, 5: a & 0xFFFFFFFF, 6: (fs_seed & ~0xF000) | cc << 12,
                7: (cr_seed & ~(0xF << cr_shift)) | cc << cr_shift}
    if not overlap:
        readback.extend(moves["save_fpr"](3, 8, 0x140))
        expected.update({8: b >> 32, 9: b & 0xFFFFFFFF})
    if exceptions:
        cause = 0
        if snan in (a, b):
            cause = 0x01000000
            if ordered and not ve:
                cause |= 0x00080000
        elif ordered and qnan in (a, b):
            cause = 0x00080000
        if cause & ~old:
            expected[6] |= FX
        if (cause | old) & (VXSNAN | VXVC):
            expected[6] |= VX | cause
            if ve:
                expected[6] |= FEX
    return {
        "name": f"fcmp{'o' if ordered else 'u'}-cr{field}-ve{ve}-old{old:08x}-{a:016x}-{b:016x}",
        "target": target,
        "target_pc": 0x10004000 + 4 * len(setup),
        "default_bridge": bool(exceptions),
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
        "cr_bit": 1 << cr_shift,
        "qemu_vxvc_difference": ordered and ve and snan in (a, b),
    }

def prepare_execute(case, route, binary, prefs, exceptions):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    command = [str(binary), "--config", str(prefs)]
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if exceptions and route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "qemu":
        command = [sys.executable, str(here / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    return command, env


def score_execute(case, route, result, *, collect_output=False):
    errors = [f"exit={result.returncode}"] if result.returncode else []
    qemu_vxvc_difference = False
    qemu_fi_difference = False
    try:
        expected = case["expected"].copy()
        if route == "qemu":
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", result.stdout)}
            if set(actual) != {4, 5, 6, 7}:
                raise ValueError("missing QEMU terminal result")
            expected = {reg: value for reg, value in expected.items() if reg < 8}
            # fcmpo sets VXSNAN and preserves VXVC with VE set. QEMU
            # 750 sets both. Keep exact matching on all other bits.
            qemu_vxvc_difference = case["qemu_vxvc_difference"] and bool(actual[6] & VXVC)
            if qemu_vxvc_difference:
                expected[6] |= VXVC
            # A seed-only control reads back FI=1 in the same program.
            # QEMU clears it after the compare, whereas the PEM preserves FI.
            qemu_fi_difference = bool(expected[6] & 0x20000) and not (actual[6] & 0x20000)
            if qemu_fi_difference:
                expected[6] &= ~0x20000
        else:
            actual = checks["actual_fields"](result.stderr)
        errors.extend(checks["mismatches"](actual, expected))
        if route == "jit":
            errors.extend(checks["route_errors"](case, route, result.stderr))
        if not errors:
            for reg, bit in ((5, 1), (6, 0x1000), (6, 0x20000), (6, 0x40000),
                             (6, FX), (7, case["cr_bit"])):
                if not checks["mismatches"](actual, {reg: expected[reg] ^ bit}):
                    errors.append(f"scorer accepted a wrong GPR{reg} bit")
    except ValueError as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (
            f"SCALAR-FP-COMPARE {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], result.stdout, result.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, qemu_vxvc_difference, qemu_fi_difference, output
    return not errors, qemu_vxvc_difference, qemu_fi_difference


def execute(case, route, binary, prefs, exceptions, home=None, *, collect_output=False):
    command, env = prepare_execute(case, route, binary, prefs, exceptions)
    env["HOME"] = str(home if home is not None else prefs.parent)
    result = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_execute(case, route, result, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=here.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check selected state on QEMU 750")
    parser.add_argument("--exceptions", action="store_true", help="require the exception-enabled NewSheep build")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    prior = OLD_CAUSES if args.exceptions and not args.qemu else (0,)
    cases = [fixture(ordered, field, ve, sample, args.exceptions or args.qemu, old)
             for ordered, field, ve, sample, old
             in product((False, True), range(8), (False, True), samples, prior)]
    failures = 0
    qemu_vxvc_differences = qemu_fi_differences = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-compare-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_execute(case, route, binary, prefs, args.exceptions)

        def score_one(item, _env, result, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_execute(case, route, result, collect_output=True)

        for _, (success, vxvc_diff, fi_diff, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            failures += not success
            qemu_vxvc_differences += vxvc_diff
            qemu_fi_differences += fi_diff
    print(f"SCALAR-FP-COMPARE cases={len(cases)} runs={len(cases)*len(routes)} failures={failures} "
          f"qemu-VXVC-differences={qemu_vxvc_differences} qemu-FI-differences={qemu_fi_differences}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
