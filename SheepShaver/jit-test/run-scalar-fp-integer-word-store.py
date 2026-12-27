#!/usr/bin/env python3
"""Score stfiwx raw low-word stores, indexed addressing, and availability."""

import argparse
from itertools import product
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
START = 0x10004000
CR_SEED = 0xA5C39E71
CANARY_BEFORE, CANARY_AFTER = 0x5A910211, 0x33445566
SAMPLES = (
    0x1234567889ABCDEF, 0x8000000000000000, 0x0000000080000000,
    0x3FF8123456789ABC, 0x7FF0123456789ABC, 0xFFF8123456789ABC,
)
LAYOUTS = ("separate", "zero-base", "equal")
MSR_ON, MSR_OFF = 0x3000, 0x1000
MSR_WRITE, ISYNC = 0x7E800124, 0x4C00012C


def fixture(raw, rn, layout, helpers, gate=None):
    load, load_fpr, save_fpr = helpers
    setup = [*load(CR_SEED), 0x7C6FF120,  # mtcrf 255,r3
             0xFC00110C, 0xFF80010C | rn << 12,  # seed OX and RN
             *load(CANARY_BEFORE), 0x906101FC,
             *load(0xAA112233), 0x90610200,
             *load(CANARY_AFTER), 0x90610204,
             0x39410180, 0x39600080]  # r10 = r1+0x180, r11 = 0x80
    base, index, before_base = 10, 11, 1
    base_delta, index_value = 0x180, 0x80
    index_readback = 0x7D685B78  # or r8,r11,r11
    if layout == "zero-base":
        setup.extend((0x39610200, *load(0xBAD0C0DE), 0x7C601B78))
        base, index_value = 0, 0x200
        index_readback = 31 << 26 | 8 << 21 | 1 << 16 | 11 << 11 | 40 << 1
    elif layout == "equal":
        setup.extend((0x39410200,
                      21 << 26 | 10 << 21 | 10 << 16 | 31 << 11 | 1 << 6 | 31 << 1,
                      31 << 26 | 10 << 21 | 21 << 16 | 10 << 11 | 444 << 1))
        index, before_base, base_delta = base, 21, 0
    if gate is not None:
        # The zero SPRG3 is deliberate. This fixture witnesses the gate
        # report at the tested PC with delivery unresolved.
        setup.extend((0x3A800000, 0x7E9343A6, 0x3A800000 | MSR_ON, MSR_WRITE, ISYNC))
    setup.extend(load_fpr(2, raw, load))  # lfd gives the full source encoding.
    if gate is False:
        setup.extend((0x3A800000 | MSR_OFF, MSR_WRITE, ISYNC))
    setup.extend((0x48000008, 0x60000000))
    target = 31 << 26 | 2 << 21 | base << 16 | index << 11 | 983 << 1
    target_pc = START + 4 * len(setup)
    readback = [0x3A800000 | MSR_ON, MSR_WRITE, ISYNC] if gate is False else []
    readback.extend((0x80810200, 0x80A10204, 0xFFE0048E, 0xDBE10228, 0x80C1022C,
                     0x7CE00026, index_readback, 0x81E101FC,
                     31 << 26 | 14 << 21 | before_base << 16 | 10 << 11 | 40 << 1))
    readback.extend(save_fpr(2, 18, 0x230))
    return {
        "name": f"{layout}-rn{rn}-{raw:016x}-gate{gate}",
        "target": target,
        "target_pc": target_pc,
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": {4: raw & 0xFFFFFFFF, 5: CANARY_AFTER, 6: 0x10000000 | rn,
                     7: CR_SEED, 8: index_value, 14: base_delta, 15: CANARY_BEFORE,
                     18: raw >> 32, 19: raw & 0xFFFFFFFF},
        "reports": gate is False,
    }


def prepare_run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1", NS_FP_GATE="1",
               NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    command = [str(binary), "--config", str(prefs)]
    if route == "jit":
        env["NS_TEST_JIT"] = "1"
    if route in ("7400", "750"):
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", route,
                   "--hex", case["words"]]
    return command, env


def score_run(case, route, child, checks, *, collect_output=False):
    errors = [f"exit={child.returncode}"] if child.returncode else []
    expected = case["expected"]
    try:
        if route in ("7400", "750"):
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            expected = {reg: expected[reg] for reg in range(4, 8)}
        else:
            actual = checks["actual_fields"](child.stderr)
            reports = [line for line in child.stderr.splitlines() if "[FP-GATE] UNRESOLVED" in line]
            if len(reports) != int(case["reports"]) or (
                    reports and not re.search(rf"\bpc=(?:0x)?{case['target_pc']:08x}\b", reports[0])):
                errors.append(f"unexpected availability reports {reports!r}")
            errors.extend(checks["route_errors"](case, route, child.stderr))
        errors.extend(checks["mismatches"](actual, expected))
        if not errors:
            for reg in expected:
                if not checks["mismatches"](actual, {reg: expected[reg] ^ 1}):
                    errors.append(f"scorer accepted a wrong GPR{reg} bit")
    except ValueError as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (
            f"STFIWX {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], child.stdout, child.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, output
    return not errors


def run(case, route, binary, prefs, checks, home=None, *, collect_output=False):
    command, env = prepare_run(case, route, binary, prefs)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_run(case, route, child, checks, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check QEMU's 7400 and 750 models")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    moves = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
    checks = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
    load = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
    helpers = load, moves["load_fpr"], moves["save_fpr"]
    registers = product(SAMPLES, (0, 3) if args.qemu else range(4), LAYOUTS)
    cases = [fixture(raw, rn, layout, helpers) for raw, rn, layout in registers]
    if not args.qemu:
        for layout, gate in product(LAYOUTS, (True, False)):
            cases.append(fixture(SAMPLES[0], 0, layout, helpers, gate=gate))
    routes = ("7400", "750") if args.qemu else ("interpreter", "jit")
    binary = args.binary.resolve()
    failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-scalar-stfiwx-") as directory:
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

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            failures += not ok
    print(f"STFIWX cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
