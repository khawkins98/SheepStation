#!/usr/bin/env python3
"""Check adjusted add, subtract and multiply with rational arithmetic."""

import argparse
from fractions import Fraction
from itertools import product
from pathlib import Path
import runpy
import struct
import tempfile

HERE = Path(__file__).resolve().parent
CHECKS = runpy.run_path(str(HERE / "run-scalar-fp-fused-double-adjusted.py"))
FUSED, MOVES, LOAD = (CHECKS[key] for key in ("FUSED", "MOVES", "LOAD"))
FR, FI, FX, FEX, OX, UX, XX = (CHECKS[key] for key in ("FR", "FI", "FX", "FEX", "OX", "UX", "XX"))
OE, UE = CHECKS["OE"], CHECKS["UE"]
OPS = {"fadd": 21, "fsub": 20, "fmul": 25}


def profiles(width):
    limit = 127 if width == 24 else 1023
    step = Fraction(2) ** (1 - width)
    top = Fraction(2) ** limit
    normal = Fraction(2) ** (1 - limit)
    for op, sign in (("fadd", 1), ("fsub", -1)):
        yield op, "exact-overflow", True, top, sign * top, 2 * top
        for units in (1, 3):
            a, b = Fraction(3, 2) * top, (Fraction(3, 2) + units * step) * top
            yield op, f"overflow-tie-{units}", True, a, sign * b, a + b
        # Cancellation of normal operands yields an exact target-width subnormal.
        delta = normal * step
        yield op, "exact-tiny-cancellation", False, normal + delta, -sign * normal, delta
    split = 100 if width == 24 else 700
    for overflow, exponent in ((True, split), (False, -split)):
        x = Fraction(2) ** exponent
        y = x * (1 + step)
        yield "fmul", "exact", overflow, x, x, x * x
        yield "fmul", "inexact", overflow, y, y, y * y
    maximum, minimum = (2 - step) * top, normal * step
    yield "fmul", "maximum", True, maximum, maximum, maximum * maximum
    yield "fmul", "minimum", False, minimum, minimum, minimum * minimum


def fixture(profile, width, sign, rn, record, qemu):
    op, label, overflow, a, b, exact = profile
    a *= sign
    if op != "fmul":
        b *= sign
    enable, cause = (OE, OX) if overflow else (UE, UX)
    adjustment = 192 if width == 24 else 1536
    exact *= sign * Fraction(2) ** (-adjustment if overflow else adjustment)
    rounded = FUSED["round_normal"](exact, width, rn)
    value = Fraction(struct.unpack(">d", rounded.to_bytes(8, "big"))[0])
    status = FX | FEX | cause | enable | rn | ((0x08 if sign < 0 else 0x04) << 12)
    if value != exact:
        status |= XX | FI
    if abs(value) > abs(exact):
        status |= FR
    cr = FUSED["CR_SEED"]
    if record:
        cr = (cr & ~FUSED["CR1"]) | ((status >> 4) & FUSED["CR1"])
    seed = 0 if qemu or rn in (1, 2) else FR | FI
    setup = [*LOAD(FUSED["CR_SEED"]), 0x7C6FF120, 0xFC00010C,
             0xFD80010C | (seed >> 16) << 12,
             0xFF00010C | (enable >> 4) << 12, 0xFF80010C | rn << 12,
             0xFFE0048E, *MOVES["save_fpr"](31, 20, 0x1D8)]
    operands = tuple(FUSED["fpr_bits"](value, width) for value in (a, b))
    for register, bits in enumerate(operands, 2):
        setup.extend(MOVES["load_fpr"](register, bits, LOAD))
    setup.extend((0x48000008, 0x60000000))
    primary = 59 if width == 24 else 63
    operand_shift = 6 if op == "fmul" else 11
    target = primary << 26 | 1 << 21 | 2 << 16 | 3 << operand_shift | OPS[op] << 1 | record
    expected = {4: rounded >> 32, 5: rounded & 0xFFFFFFFF, 6: status, 7: cr, 21: seed | enable | rn}
    readback = [*MOVES["save_fpr"](1, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    for index, bits in enumerate(operands):
        high = 12 + 2 * index
        readback.extend(MOVES["save_fpr"](index + 2, high, 0x190 + 8 * index))
        expected[high], expected[high + 1] = bits >> 32, bits & 0xFFFFFFFF
    return {
        "name": f"{op}-{width}-{label}-over{int(overflow)}-sign{sign}-rn{rn}-rc{record}",
        "target": target,
        "target_pc": FUSED["START"] + 4 * len(setup),
        "default_bridge": True,
        "words": " ".join(f"{word:08x}" for word in (*setup, target, *readback)),
        "expected": expected,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    args = parser.parse_args()
    modes = (0, 1) if args.qemu else range(4)
    records = (1,) if args.qemu else (0, 1)
    cases = [fixture(profile, width, sign, rn, rc, args.qemu)
             for width in (24, 53)
             for profile, sign, rn, rc in product(profiles(width), (1, -1), modes, records)
             if not args.qemu or profile[1] not in ("minimum", "maximum")]
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-adjusted-nonfused-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(not CHECKS["run"](case, route, args.binary.resolve(), prefs)
                       for case, route in product(cases, routes))
    print(f"SCALAR-FP-ADJUSTED-NONFUSED cases={len(cases)} runs={len(cases) * len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
