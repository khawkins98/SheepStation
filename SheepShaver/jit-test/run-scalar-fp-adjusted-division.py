#!/usr/bin/env python3
"""Check fdiv[s] after enabled range adjustment against an exact quotient."""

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
FUSED = runpy.run_path(str(HERE / "run-scalar-fp-fused.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
LOAD = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
FX, FEX, VX, OX, UX, ZX, XX, FR, FI = (1 << bit for bit in (31, 30, 29, 28, 27, 26, 25, 18, 17))
OE, UE = 0x40, 0x20
MASK = FX | FEX | VX | OX | UX | ZX | XX | FR | FI | 0x1F000 | OE | UE | 3


def samples(width):
    exponent = 100 if width == 24 else 700
    unit = Fraction(2) ** (1 - width)
    for over, e in ((True, exponent), (False, -exponent)):
        scale = Fraction(2) ** e
        yield "fraction", over, Fraction(5, 4) * scale, Fraction(3, 2) / scale
        yield "exact", over, scale, 1 / scale
        yield "normalize-down", over, scale, (1 + unit) / scale
        yield "negative-divisor", over, scale, -(1 + unit) / scale
    maximum_exponent = 127 if width == 24 else 1023
    maximum = (2 - unit) * Fraction(2) ** maximum_exponent
    tiny = unit * Fraction(2) ** (1 - maximum_exponent)
    yield "limits", True, maximum, tiny
    yield "limits", False, tiny, maximum


def fixture(case, width, sign, mode, rc, crosscheck):
    label, overflow, dividend, divisor = case
    dividend *= sign
    enable, cause = (OE, OX) if overflow else (UE, UX)
    adjustment = 192 if width == 24 else 1536
    exact = dividend / divisor * Fraction(2) ** (-adjustment if overflow else adjustment)
    rounded = FUSED["round_normal"](exact, width, mode)
    rounded_fraction = Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0])
    status = FX | FEX | cause | enable | mode | ((0x08 if exact < 0 else 0x04) << 12)
    if rounded_fraction != exact:
        status |= XX | FI
    if abs(rounded_fraction) > abs(exact):
        status |= FR
    cr = FUSED["CR_SEED"]
    if rc:
        cr = (cr & ~FUSED["CR1"]) | ((status >> 4) & FUSED["CR1"])
    seed = 0 if crosscheck or mode in (1, 2) else FR | FI
    setup = [*LOAD(FUSED["CR_SEED"]), 0x7C6FF120, 0xFC00010C,
             0xFD80010C | ((seed >> 16) << 12),
             0xFF00010C | (enable >> 4) << 12, 0xFF80010C | mode << 12,
             0xFFE0048E, *MOVES["save_fpr"](31, 20, 0x1D8)]
    operands = tuple(FUSED["fpr_bits"](value, width) for value in (dividend, divisor))
    for register, bits in enumerate(operands, 2):
        setup.extend(MOVES["load_fpr"](register, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    primary = 59 if width == 24 else 63
    target = primary << 26 | 1 << 21 | 2 << 16 | 3 << 11 | 18 << 1 | rc
    expected = {4: rounded >> 32, 5: rounded & 0xFFFFFFFF, 6: status, 7: cr, 21: seed | enable | mode}
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(operands):
        high = 12 + 2 * index
        readback.extend(MOVES["save_fpr"](2 + index, high, 0x190 + 8 * index))
        expected[high], expected[high + 1] = bits >> 32, bits & 0xFFFFFFFF
    return {
        "name": f"fdiv-{width}-{label}-over{int(overflow)}-sign{sign}-rn{mode}-rc{rc}",
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
    }


def run(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(prefs.parent), NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    if route != "qemu":
        env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    command = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    errors = [f"exit={child.returncode}"] if child.returncode else []
    try:
        expected = case["expected"].copy()
        mask = MASK
        mutations = [(5, 1), (6, FI), (7, 0x01000000)]
        if route == "qemu":
            # The QEMU comparison scores destination and selected state.
            mask &= ~FR
            actual = {int(reg): int(value, 16) for reg, value in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            expected = {reg: value for reg, value in expected.items() if reg < 8}
        else:
            actual = CHECKS["actual_fields"](child.stderr)
            mutations.extend(((6, FR), (21, FR)))
        expected[6] &= mask
        masks = {6: mask, 21: MASK}
        errors.extend(CHECKS["mismatches"](actual, expected, masks))
        if route == "jit":
            errors.extend(CHECKS["route_errors"](case, route, child.stderr))
        if not errors:
            for reg, bit in mutations:
                if not CHECKS["mismatches"](actual, {reg: expected[reg] ^ bit}, masks):
                    errors.append(f"accepted wrong GPR{reg} expectation")
    except ValueError as error:
        errors.append(str(error))
    if errors:
        print(f"SCALAR-FP-ADJUSTED-DIVISION {case['name']} {route}: {', '.join(errors)}")
    return not errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    args = parser.parse_args()
    modes = (0, 1) if args.qemu else range(4)
    records = (1,) if args.qemu else (0, 1)
    cases = [fixture(sample, width, sign, mode, rc, args.qemu)
             for width in (24, 53)
             for sample, sign, mode, rc in product(samples(width), (1, -1), modes, records)
             if not args.qemu or sample[0] not in ("limits", "negative-divisor")]
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-adjusted-division-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(not run(case, route, args.binary.resolve(), prefs) for case, route in product(cases, routes))
    print(f"SCALAR-FP-ADJUSTED-DIVISION cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
