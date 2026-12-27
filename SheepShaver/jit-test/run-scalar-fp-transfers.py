#!/usr/bin/env python3
"""Check scalar FP transfers at exact operand encodings and route boundaries."""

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
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
FORMS = {
    "lfs": (48, 0), "lfsu": (49, 0), "lfsx": (31, 535), "lfsux": (31, 567),
    "lfd": (50, 0), "lfdu": (51, 0), "lfdx": (31, 599), "lfdux": (31, 631),
    "stfs": (52, 0), "stfsu": (53, 0), "stfsx": (31, 663), "stfsux": (31, 695),
    "stfd": (54, 0), "stfdu": (55, 0), "stfdx": (31, 727), "stfdux": (31, 759),
}
SINGLE = (0, 0x80000000, 0x3FC12345, 1, 0x807FFFFF,
          0x7F800000, 0xFF800000, 0x7F812345, 0xFFC12345)
DOUBLE = (0, 0x8000000000000000, 0x3FF8123456789ABC, 1, 0x800FFFFFFFFFFFFF,
          0x7FF0000000000000, 0xFFF0000000000000, 0x7FF0123456789ABC, 0xFFF8123456789ABC)
CR_SEED = 0xA5C39E71
MEMORY_LOW = 0x33445566
MEMORY_HIGH = 0xAA112233


def widen(word):
    sign = (word >> 31) << 63
    exponent = (word >> 23) & 255
    fraction = word & 0x7FFFFF
    if exponent == 255:
        return sign | 0x7FF0000000000000 | fraction << 29
    if exponent:
        return sign | (exponent + 896) << 52 | fraction << 29
    if not fraction:
        return sign
    highest = fraction.bit_length() - 1
    return sign | (highest + 874) << 52 | (fraction - (1 << highest)) << (52 - highest)


def fixture(op, mode, raw, address="regular", source=None, *, check_index=False):
    opcode, xo = FORMS[op]
    store = op.startswith("st")
    single = "fs" in op
    value = (widen(raw) if single else raw) if source is None else source
    high, low = (raw, MEMORY_LOW) if single else (raw >> 32, raw & 0xFFFFFFFF)
    original_high = MEMORY_HIGH if store else high
    original_low = MEMORY_LOW if store else low
    setup = [*LOAD(CR_SEED), 0x7C6FF120, 0xFC00110C, 0xFF80010C | mode << 12,
             *LOAD(original_high), 0x90610200,
             *LOAD(original_low), 0x90610204,
             *LOAD(0x5A910211), 0x906101FC,
             *LOAD(0xF1DAA2BC), 0x90610208]
    base, index, displacement = 10, 11, 0x80
    update = "u" in op
    check_base = 1
    expected_base = 0x200 if update else 0x180
    if address == "negative-displacement":
        assert not xo
        setup.extend((0x39410280, 0x39600080))  # r10 = r1 + 0x280
        displacement = -0x80
        if not update:
            expected_base = 0x280
    elif address == "indexed-equal":
        assert xo
        setup.extend((
            0x39410200,                               # r10 = r1 + 0x200
            21 << 26 | 10 << 21 | 10 << 16 | 31 << 11 | 1 << 6 | 31 << 1,
            31 << 26 | 10 << 21 | 20 << 16 | 10 << 11 | 444 << 1,
        ))                                            # r10 /= 2, save old r10
        index = base
        if not update:
            check_base, expected_base = 20, 0
    elif address == "indexed-zero-base":
        assert xo and not update
        setup.extend((
            0x39410180, 0x39610200,                    # r11 = full indexed EA
            *LOAD(0xBAD0C0DE),
            31 << 26 | 3 << 21 | 3 << 11 | 444 << 1,   # nonzero r0 is ignored
        ))
        base = 0
    else:
        setup.extend((0x39410180, 0x39600080))
    if store:
        setup.extend(MOVES["load_fpr"](2, value, LOAD))
    setup.extend((0x48000008, 0x60000000))
    target = opcode << 26 | 2 << 21 | base << 16
    target |= index << 11 | xo << 1 if xo else displacement & 0xFFFF
    readback = [0x80810200, 0x80A10204] if store else list(MOVES["save_fpr"](2, 4, 0x220))
    readback.extend((0xFFE0048E, 0xDBE10228, 0x80C1022C, 0x7CE00026))
    readback.extend((0x81810200, 0x81A10204,
                     31 << 26 | 14 << 21 | check_base << 16 | 10 << 11 | 40 << 1,
                     0x81E101FC, 0x82010208))
    if store:
        readback.extend(MOVES["save_fpr"](2, 18, 0x230))
    expected = {6: 0x10000000 | mode, 7: CR_SEED, 12: high, 13: low,
                14: expected_base, 15: 0x5A910211, 16: 0xF1DAA2BC}
    if store:
        expected.update({4: high, 5: low, 18: value >> 32, 19: value & 0xFFFFFFFF})
    else:
        expected.update({4: value >> 32, 5: value & 0xFFFFFFFF})
    # A distinct rB stays unchanged even when rA takes the updated address.
    # For RA=0, the effective base is zero and the physical r0 is preserved.
    if check_index and xo and index != base:
        if address == "indexed-zero-base":
            readback.extend((31 << 26 | 20 << 21 | 1 << 16 | 11 << 11 | 40 << 1,
                             31 << 26 | 21 << 16 | 444 << 1))
            expected.update({20: 0x200, 21: 0xBAD0C0DE})
        else:
            readback.append(31 << 26 | 11 << 21 | 20 << 16 | 11 << 11 | 444 << 1)
            expected[20] = 0x80
    return {
        "name": f"{op}-rn{mode}-{value:x}-{address}",
        "target": target,
        "target_pc": 0x10004000 + len(setup) * 4,
        "default_bridge": False,
        "skip_env": "NS_JIT_SKIP_XO" if xo else "NS_JIT_SKIP_OPC",
        "skip_tag": "XO31 sub-opcodes" if xo else "opcodes",
        "skip_value": xo if xo else opcode,
        "expected": expected,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
    }


def prepare_execute(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    command = [str(binary), "--config", str(prefs)]
    if route in ("jit", "forced"):
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if route == "forced":
        env[case["skip_env"]] = str(case["skip_value"])
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    return command, env


def score_execute(case, route, child, *, collect_output=False):
    child.check_returncode()
    expected = case["expected"]
    if route == "qemu":
        regs = {int(reg): int(value,16) for reg,value in re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
        expected = {reg:value for reg,value in expected.items() if reg < 8}
    else:
        regs = CHECKS["actual_fields"](child.stderr)
    errors = CHECKS["mismatches"](regs, expected)
    if not errors:
        # Verify that the payload, seeded status and address checks can reject
        # different observations even when both engines agree on the execution.
        for register in (4, 6, 14, 20, 21):
            if register in expected:
                wrong = {**expected, register: expected[register] ^ 1}
                if not CHECKS["mismatches"](regs, wrong):
                    errors.append(f"accepted wrong GPR{register} expectation")
    if route in ("jit", "forced"):
        routed = {**case, "default_bridge": route == "forced"}
        errors.extend(CHECKS["route_errors"](routed, "jit", child.stderr))
    if route == "forced":
        prefix = f"[JIT] {case['skip_env']}: {case['skip_tag']} {case['skip_value']}"
        if not re.search(re.escape(prefix) + r"\s", child.stderr):
            errors.append("missing force arming receipt")
    output = ()
    if errors:
        output = (f"SCALAR-TRANSFER {case['name']} {route} FAIL: {', '.join(errors)}",)
        if not collect_output:
            print(output[0])
    if collect_output:
        return not errors, output
    return not errors


def execute(case, route, binary, prefs, home=None, *, collect_output=False):
    command, env = prepare_execute(case, route, binary, prefs)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30, check=True)
    return score_execute(case, route, child, collect_output=collect_output)


def finite_single_store_cases(qemu):
    # PEM D.7 selects FRS fields above exponent 896 and discards bits
    # when shifting the explicit leading bit at exponents 874 through 896.
    samples = (
        (0x3FF0000018000000, 0x3F800000),  # ordinary discarded fraction
        (0x3810000010000001, 0x00800000),  # lowest exponent on direct path
        (0x380FFFFFFFFFFFFF, 0x007FFFFF),  # largest shifted fraction
        (0x36A8000000000000, 0x00000001),  # lowest exponent on shift path
        (0x4810000000000000, 0x40800000),  # exponent beyond binary32 range
    )
    modes = (0, 3) if qemu else range(4)
    for op, mode, (src, dst), negative in product(
        ("stfs", "stfsu", "stfsx", "stfsux"), modes, samples, (False, True)
    ):
        if negative:
            src |= 1 << 63
            dst |= 1 << 31
        yield fixture(op, mode, dst, source=src, check_index=not qemu)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    args = parser.parse_args()
    cases = []
    for op in FORMS:
        samples = SINGLE if "fs" in op else DOUBLE
        if args.qemu:
            samples = samples[3:5] + samples[7:]
        for mode, raw in product((0, 3) if args.qemu else range(4), samples):
            cases.append(fixture(op, mode, raw, check_index=not args.qemu))
        alternate = ["indexed-equal"] if FORMS[op][1] else ["negative-displacement"]
        if FORMS[op][1] and "u" not in op:
            alternate.append("indexed-zero-base")
        negative_snan = 0xFF8123AB if "fs" in op else 0xFFF0123456789ABC
        for shape, mode in product(alternate, (0, 3)):
            cases.append(fixture(op, mode, negative_snan, shape, check_index=not args.qemu))
    cases.extend(finite_single_store_cases(args.qemu))
    routes = ("qemu",) if args.qemu else ("interpreter", "jit", "forced")
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    failures = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-transfer-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_execute(case, route, binary, prefs)

        def score_one(item, _env, child, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_execute(case, route, child, collect_output=True)

        for _, (ok, output) in conformance_pool.run_hex_batch(
            product(cases, routes), prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
            failures += not ok
    print(f"SCALAR-TRANSFER forms=16 cases={len(cases)} comparisons={len(cases)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
