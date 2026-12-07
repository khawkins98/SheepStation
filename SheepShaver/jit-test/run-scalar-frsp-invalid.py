#!/usr/bin/env python3
"""Check frsp signaling NaN delivery and enabled result suppression."""

import argparse
from itertools import product
from pathlib import Path
import runpy
import sys
import tempfile

HERE = Path(__file__).resolve().parent
RANGE = runpy.run_path(str(HERE / "run-scalar-frsp-range.py"))
FUSED, MOVES, LOAD = (RANGE[name] for name in ("FUSED", "MOVES", "LOAD"))
SIGN, CR_SEED, CR1 = (RANGE[name] for name in ("SIGN", "CR_SEED", "CR1"))
FX, FEX, FI = (RANGE[name] for name in ("FX", "FEX", "FI"))
NI = RANGE["NI"]
VX, VXSNAN, VE, FR = 0x20000000, 0x01000000, 0x80, 0x40000
QUIET = 1 << 51
FPRF = 0x1F000
STATUS_MASK = 0xFF07F083
DESTINATION = 0x4000000000000000
NAN_PAYLOADS = (0x2468A0000001, 1)


def fixture(payload, signaling, negative, ve, alias, record, mode, sticky, fx_seed, prior_rounding, *, ni=False):
    nan = 0x7FF0000000000000 | payload | (0 if signaling else QUIET) | (SIGN if negative else 0)
    target_reg = 3 if alias else 1
    target = 63 << 26 | target_reg << 21 | 3 << 11 | 12 << 1 | record
    suppress = signaling and ve
    output = (nan if alias else DESTINATION) if suppress else (nan | QUIET) & ~((1 << 29) - 1)
    field7 = mode | (NI if ni else 0)
    seed = 0x4000 | field7 | (VE if ve else 0) | (FX if fx_seed else 0)
    if sticky:
        seed |= VX | VXSNAN | (FEX if ve else 0)
    if prior_rounding:
        seed |= FR | FI
    status = (seed & ~(FR | FI | FPRF)) | (0x4000 if suppress else 0x11000)
    if signaling:
        status |= VX | VXSNAN | (FEX if ve else 0)
        if not sticky:
            status |= FX
    cr = (CR_SEED & ~CR1) | ((status >> 4) & CR1) if record else CR_SEED
    expected = {4: output >> 32, 5: output & 0xFFFFFFFF, 6: status,
                7: cr, 11: seed}
    setup = [
        *LOAD(CR_SEED), 0x7C6FF120,
        0xFC80010C | (0x1000 if sticky else 0),
        0xFC00010C | (0x8000 if fx_seed else 0),
        0xFE00410C, 0xFD80010C | (0x6000 if prior_rounding else 0),
        0xFF00010C | (0x8000 if ve else 0), 0xFF80010C | field7 << 12,
        *MOVES["load_fpr"](3, nan, LOAD), *MOVES["load_fpr"](1, DESTINATION, LOAD),
        0xFFE0048E, *MOVES["save_fpr"](31, 10, 0x198), 0x48000008, 0x60000000,
    ]
    readback = [*MOVES["save_fpr"](target_reg, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    if not alias:
        readback.extend(MOVES["save_fpr"](3, 12, 0x1A0))
        expected[12], expected[13] = nan >> 32, nan & 0xFFFFFFFF
    name = (f"payload{payload:x}-snan{int(signaling)}-neg{int(negative)}-ve{int(ve)}"
            f"-same{int(alias)}-rc{record}-rn{mode}-sticky{int(sticky)}-fx{int(fx_seed)}")
    mask = STATUS_MASK | (NI if ni else 0)
    if ni:
        name += "-ni1"
    return dict(name=name, target=target, target_pc=FUSED["START"] + 4*len(setup),
                default_bridge=True, expected=expected, masks={6: mask, 11: mask},
                words=" ".join(f"{word:08x}" for word in (*setup, target, *readback)))


def cases(qemu):
    for payload, signaling, negative, ve, alias, record, mode in product(
            NAN_PAYLOADS, (False, True), (False, True), (False, True), (False, True),
            (1,) if qemu else (0, 1), (0,) if qemu else range(4)):
        # QEMU overwrites the enabled signaling destination and can retain FR.
        # Locally score both fields using a seeded FR and the manual oracle.
        if qemu and signaling and ve:
            continue
        # With NI and VE set, signaling NaNs suppress the write and quiet NaNs commit it.
        ni_settings = (False, True) if not qemu and ve else (False,)
        for ni in ni_settings:
            yield fixture(payload, signaling, negative, ve, alias, record, mode, False, False, not qemu, ni=ni)
            # Existing VXSNAN must still allow a later quiet NaN to write.
            if not qemu and (signaling or (ve and mode == 0)):
                for fx_seed in (False, True):
                    yield fixture(payload, signaling, negative, ve, alias, record, mode,
                                  True, fx_seed, True, ni=ni)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true")
    parser.add_argument("--cpu", choices=("750", "7400"), default="750")
    args = parser.parse_args()
    programs = tuple(cases(args.qemu))
    routes = ("qemu",) if args.qemu else ("interpreter", "jit")
    with tempfile.TemporaryDirectory(prefix="ss-scalar-frsp-invalid-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        failures = sum(RANGE["run"](case, route, args.binary.resolve(), prefs, args.cpu,
                                    "SCALAR-FRSP-INVALID")
                       for case, route in product(programs, routes))
    print(f"SCALAR-FRSP-INVALID cases={len(programs)} runs={len(programs)*len(routes)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
