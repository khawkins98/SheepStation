#!/usr/bin/env python3
"""Verify native AArch64 scalar FP lowering, rollback, FP-RA preservation, and 64-bit parity."""

import argparse
import os
from pathlib import Path
import re
import runpy
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
LOAD32 = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))

START = 0x10004000
SIGN = 1 << 63
INF = 0x7FF0000000000000
QNAN_A = 0xFFF8000200000001
SNAN_B = 0x7FF0008000000004
SUBN_F32 = 0x36A0000000000000  # 2^-149 (binary32 min subnormal)
SUBN_F64 = 0x0000000000000001  # 2^-1074 (binary64 min subnormal)


def d2u(val):
    return int.from_bytes(struct.pack(">d", val), "big")


def enc_a(opc, fd, fa, fb, fc, xo, rc=0):
    return (opc << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (fc << 6) | (xo << 1) | rc


def enc_x(opc, fd, fa, fb, xo, rc=0):
    return (opc << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (xo << 1) | rc


def mtfsfi(field, nibble):
    return 0xFC00010C | (field << 23) | (nibble << 12)


def run_prog(binary, prefs, home, words, site_pc, *, route="jit", extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env.update(
            NS_TEST_JIT="1",
            NS_JIT_DEBUG_PC=f"{site_pc:08x}",
            NS_JIT_DUMP_ARM64=f"{site_pc:08x}",
        )
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=30)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    regs = CHECKS["actual_fields"](log)
    return regs, log


def check_all_21_forms_and_rollback(binary, prefs, home):
    """Verify every one of the 21 lowered forms emits native ARM64, bridges on NS_JIT_SCALAR_FP=0,
    and matches interpreter + NS_JIT_SKIP_OPC=59,63 bit-for-bit on FPR, FPSCR, and CR."""
    forms = [
        ("fadds",   enc_a(59, 1, 2, 3, 0, 21)),
        ("fsubs",   enc_a(59, 1, 2, 3, 0, 20)),
        ("fmuls",   enc_a(59, 1, 2, 0, 4, 25)),
        ("fdivs",   enc_a(59, 1, 2, 3, 0, 18)),
        ("fmadds",  enc_a(59, 1, 2, 3, 4, 29)),
        ("fmsubs",  enc_a(59, 1, 2, 3, 4, 28)),
        ("fnmadds", enc_a(59, 1, 2, 3, 4, 31)),
        ("fnmsubs", enc_a(59, 1, 2, 3, 4, 30)),
        ("fadd",    enc_a(63, 1, 2, 3, 0, 21)),
        ("fsub",    enc_a(63, 1, 2, 3, 0, 20)),
        ("fmul",    enc_a(63, 1, 2, 0, 4, 25)),
        ("fdiv",    enc_a(63, 1, 2, 3, 0, 18)),
        ("fmadd",   enc_a(63, 1, 2, 3, 4, 29)),
        ("fmsub",   enc_a(63, 1, 2, 3, 4, 28)),
        ("fnmadd",  enc_a(63, 1, 2, 3, 4, 31)),
        ("fnmsub",  enc_a(63, 1, 2, 3, 4, 30)),
        ("frsp",    enc_x(63, 1, 0, 3, 12)),
        ("fctiw",   enc_x(63, 1, 0, 3, 14)),
        ("fctiwz",  enc_x(63, 1, 0, 3, 15)),
        ("fcmpu",   enc_x(63, 5 << 2, 2, 3, 0)),
        ("fcmpo",   enc_x(63, 6 << 2, 2, 3, 32)),
    ]
    count = 0
    for name, word in forms:
        setup = [
            *LOAD32(0xA5C39E71), 0x7C6FF120,  # mtcrf 255,r3
            mtfsfi(0, 1), mtfsfi(4, 0xB), mtfsfi(7, 0),
            *MOVES["load_fpr"](1, d2u(9.5), LOAD32),
            *MOVES["load_fpr"](2, d2u(1.75), LOAD32),
            *MOVES["load_fpr"](3, d2u(-2.25), LOAD32),
            *MOVES["load_fpr"](4, d2u(3.5), LOAD32),
            0x48000008, 0x60000000,
        ]
        site = START + 4 * len(setup)
        readback = [
            *MOVES["save_fpr"](1, 4, 0x180),
            0xFFE0048E, 0xDBE10188, 0x80C1018C,  # mffs -> r6
            0x7CE00026,                          # mfcr r7
        ]
        prog = [*setup, word, *readback]
        interp, _ = run_prog(binary, prefs, home, prog, site, route="interp")
        native, nlog = run_prog(binary, prefs, home, prog, site, route="jit")
        rollback, rlog = run_prog(binary, prefs, home, prog, site, route="jit",
                                  extra_env={"NS_JIT_SCALAR_FP": "0"})
        skip, slog = run_prog(binary, prefs, home, prog, site, route="jit",
                              extra_env={"NS_JIT_SKIP_OPC": "59,63"})
        if f"FALLBACK->inline-interp at +0 op={word:08x}" in nlog:
            raise AssertionError(f"{name}: expected native emission, saw fallback\n{nlog}")
        if "[JIT-DUMP-ARM64]" not in nlog:
            raise AssertionError(f"{name}: missing ARM64 dump\n{nlog}")
        if f"FALLBACK->inline-interp at +0 op={word:08x}" not in rlog:
            raise AssertionError(f"{name}: NS_JIT_SCALAR_FP=0 did not force fallback\n{rlog}")
        if f"FALLBACK->inline-interp at +0 op={word:08x}" not in slog:
            raise AssertionError(f"{name}: NS_JIT_SKIP_OPC=59,63 did not force fallback\n{slog}")
        for r in (4, 5, 6, 7):
            if not (interp[r] == native[r] == rollback[r] == skip[r]):
                raise AssertionError(
                    f"{name}: GPR{r} mismatch interp={interp[r]:08x} native={native[r]:08x} "
                    f"rollback={rollback[r]:08x} skip={skip[r]:08x}"
                )
        count += 1
    return count


def check_chained_ra_and_cold_trampoline(binary, prefs, home):
    """Exercise >8 live FPRs across a single JIT block with normal, +/-0, subnormal, Inf, NaN,
    non-binary32 fused-single inputs, NI mode, and integer lazy CR0, verifying exact 64-bit
    FPR/FPSCR/CR parity (including cold-trampoline preservation of V16..V23)."""
    cases = [
        ("rn0-ni0-specials", 0),
        ("rn1-ni0-specials", 1),
        ("rn2-ni0-specials", 2),
        ("rn3-ni0-specials", 3),
        ("rn0-ni1-flush",    4),
        ("rn3-ni1-flush",    7),
    ]
    count = 0
    for label, fpscr_lo in cases:
        setup = [
            *LOAD32(0x12345678), 0x7C6FF120,
            mtfsfi(0, 0), mtfsfi(7, fpscr_lo),
            # Seed 10 live FPRs (>8 FP RA slots) including normal, -0.0, NaN, Inf, non-f32, subnormal.
            *MOVES["load_fpr"](1, d2u(1.25), LOAD32),
            *MOVES["load_fpr"](2, d2u(-3.5), LOAD32),
            *MOVES["load_fpr"](3, d2u(2.0), LOAD32),
            *MOVES["load_fpr"](4, SIGN, LOAD32),                  # -0.0
            *MOVES["load_fpr"](5, QNAN_A, LOAD32),                # quiet NaN with low payload bits
            *MOVES["load_fpr"](6, SNAN_B, LOAD32),                # signaling NaN
            *MOVES["load_fpr"](7, INF, LOAD32),                   # +Inf
            *MOVES["load_fpr"](8, d2u(1.0) + 1, LOAD32),          # non-exact binary32 (1 + 2^-52)
            *MOVES["load_fpr"](9, SUBN_F32, LOAD32),              # binary32 min subnormal
            *MOVES["load_fpr"](10, SUBN_F64, LOAD32),             # binary64 min subnormal
            0x39000005,                                           # li r8, 5
            0x48000008, 0x60000000,
        ]
        site = START + 4 * len(setup)
        body = [
            # Set lazy CR0 before FP ops to prove lazy_flush_cr0() preserves CR0!
            0x7D084215,                                           # add. r8, r8, r8 (CR0=GT)
            enc_a(59, 11, 1, 2, 3, 29),                           # fmadds f11, f1, f3, f2 (hot normal)
            enc_a(59, 12, 4, 4, 0, 21),                           # fadds  f12, f4, f4 (-0 + -0 -> inline -0)
            # Trigger cold trampoline while f1..f12 are cached in FP RA (V16..V23)!
            enc_a(59, 13, 5, 6, 0, 21),                           # fadds  f13, f5, f6 (NaN payload & precedence)
            enc_a(59, 14, 8, 1, 3, 30),                           # fnmsubs f14, f8, f3, f1 (non-binary32 slow path)
            enc_a(63, 15, 7, 4, 1, 29),                           # fmadd  f15, f7, f1, f4 (+Inf * 1.25 + -0)
            enc_a(59, 16, 9, 0, 1, 25),                           # fmuls  f16, f9, f1 (binary32 subnormal / NI)
            enc_a(63, 17, 10, 0, 1, 25),                          # fmul   f17, f10, f1 (binary64 subnormal / NI)
            # Reuse earlier cached FPRs f1, f2, f3, f11, f12 AFTER cold calls to prove V16..V23 survived!
            enc_a(63, 11, 11, 2, 3, 28),                          # fmsub  f11, f11, f3, f2 (dest==srcA alias)
            enc_x(63, 18, 0, 11, 12),                             # frsp   f18, f11
            enc_x(63, 19, 0, 11, 15),                             # fctiwz f19, f11 (negative int32 -> 64-bit sign-ext)
            enc_x(63, 20, 0, 7, 14),                              # fctiw  f20, f7  (+Inf -> 0x000000007fffffff)
            enc_x(63, 21, 0, 5, 15),                              # fctiwz f21, f5  (NaN -> 0x0000000080000000)
            enc_x(63, 3 << 2, 11, 12, 0),                         # fcmpu  cr3, f11, f12
            enc_x(63, 4 << 2, 5, 1, 32),                          # fcmpo  cr4, f5, f1 (unordered -> FU=1)
        ]
        # Fold all output FPRs into r4..r15 by hashing their 64-bit words + FPSCR + CR.
        readback = [
            0xFFE0048E, 0xDBE10200, 0x80C10204,                   # r6 = FPSCR
            0x7CE00026,                                           # r7 = CR
            *MOVES["save_fpr"](11, 10, 0x208),
            *MOVES["save_fpr"](13, 12, 0x210),
            *MOVES["save_fpr"](19, 14, 0x218),
            *MOVES["save_fpr"](20, 16, 0x220),
            *MOVES["save_fpr"](21, 18, 0x228),
            *MOVES["save_fpr"](14, 20, 0x230),
            *MOVES["save_fpr"](16, 22, 0x238),
            *MOVES["save_fpr"](17, 24, 0x240),
            *MOVES["save_fpr"](18, 26, 0x248),
            *MOVES["save_fpr"](12, 28, 0x250),
            *MOVES["save_fpr"](15, 4, 0x258),
        ]
        prog = [*setup, *body, 0x48000008, 0x60000000, *readback]
        interp, _ = run_prog(binary, prefs, home, prog, site, route="interp")
        native, nlog = run_prog(binary, prefs, home, prog, site, route="jit")
        if "FALLBACK->inline-interp" in nlog:
            raise AssertionError(f"{label}: unexpected fallback inside chained native FP block\n{nlog}")
        for r in (4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29):
            if interp[r] != native[r]:
                raise AssertionError(
                    f"{label}: GPR{r} mismatch interp={interp[r]:08x} native={native[r]:08x}"
                )
        count += 1
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-native-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home = Path(d) / "home"
        home.mkdir()
        n_forms = check_all_21_forms_and_rollback(binary, prefs, home)
        n_chains = check_chained_ra_and_cold_trampoline(binary, prefs, home)
    print(f"SCALAR-FP-NATIVE forms={n_forms} chains={n_chains} failures=0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
