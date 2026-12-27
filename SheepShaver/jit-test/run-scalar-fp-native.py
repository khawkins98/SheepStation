#!/usr/bin/env python3
"""Verify native AArch64 scalar FP lowering, rollback, FP-RA preservation, and 64-bit parity."""

import argparse
import os
from pathlib import Path
import re
import runpy
import struct
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool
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


def _prepare_prog(binary, prefs):
    def _prepare(req):
        words, site_pc, route, extra_env = req
        env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        env.update(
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
        return [str(binary), "--config", str(prefs)], env
    return _prepare


def _score_prog(req, _env, proc, exc):
    _, _, route, _ = req
    if exc is not None:
        raise RuntimeError(f"run failed route={route} exc={exc}")
    log = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    regs = CHECKS["actual_fields"](log)
    return regs, log


class BatchRunner:
    def __init__(self, binary, prefs):
        self.binary = binary
        self.prefs = prefs
        self.reqs = []
        self.checks = []

    def q(self, words, site_pc, *, route="jit", extra_env=None):
        idx = len(self.reqs)
        self.reqs.append((words, site_pc, route, extra_env))
        return idx

    def check(self, fn):
        self.checks.append(fn)

    def flush(self):
        jobs = conformance_pool.resolve_jobs()
        with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-native-pool-") as tmp:
            home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
            results = [
                outcome
                for _, outcome in conformance_pool.run_hex_batch(
                    self.reqs, _prepare_prog(self.binary, self.prefs), _score_prog,
                    binary=self.binary, prefs=self.prefs, home_pool=home_pool, jobs=jobs, timeout=30,
                )
            ]
        for fn in self.checks:
            fn(results)


def check_all_21_forms_and_rollback(runner):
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
        i_interp = runner.q(prog, site, route="interp")
        i_native = runner.q(prog, site, route="jit")
        i_rollback = runner.q(prog, site, route="jit", extra_env={"NS_JIT_SCALAR_FP": "0"})
        i_skip = runner.q(prog, site, route="jit", extra_env={"NS_JIT_SKIP_OPC": "59,63"})

        def _verify_21(res, name=name, word=word,
                       i_interp=i_interp, i_native=i_native,
                       i_rollback=i_rollback, i_skip=i_skip):
            interp, _ = res[i_interp]
            native, nlog = res[i_native]
            rollback, rlog = res[i_rollback]
            skip, slog = res[i_skip]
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

        runner.check(_verify_21)
        count += 1
    return count


def check_chained_ra_and_cold_trampoline(runner):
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
        i_interp = runner.q(prog, site, route="interp")
        i_native = runner.q(prog, site, route="jit")

        def _verify_chain(res, label=label, i_interp=i_interp, i_native=i_native):
            interp, _ = res[i_interp]
            native, nlog = res[i_native]
            if "FALLBACK->inline-interp" in nlog:
                raise AssertionError(f"{label}: unexpected fallback inside chained native FP block\n{nlog}")
            for r in (4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29):
                if interp[r] != native[r]:
                    raise AssertionError(
                        f"{label}: GPR{r} mismatch interp={interp[r]:08x} native={native[r]:08x}"
                    )

        runner.check(_verify_chain)
        count += 1
    return count


def dump_arm64_words(log):
    """Extract emitted AArch64 instruction words from [JIT-DUMP-ARM64] block."""
    words = []
    in_dump = False
    for line in log.splitlines():
        if "[JIT-DUMP-ARM64]" in line:
            in_dump = True
            continue
        if in_dump:
            m = re.match(r"^\s+\+[0-9a-fA-F]{4}:(.*)$", line)
            if not m:
                in_dump = False
                continue
            words.extend(int(tok, 16) for tok in m.group(1).split())
    return words


def count_fpscr_bfi(words):
    """Count BFI W3, W*, #12, #5 (FPRF) and #12, #4 (FPCC) stores into FPSCR."""
    fprf = sum(1 for w in words if (w & 0xFFFFFC1F) == 0x33141003)
    fpcc = sum(1 for w in words if (w & 0xFFFFFC1F) == 0x33140C03)
    return fprf, fpcc


def check_dead_fprf_ool_and_barriers(runner):
    """Verify dead-FPRF elision, OOL cold stubs, FPRF[C] preservation across fcmpu/fcmpo,
    live FPRF across memory ops/branches/mffs/mcrfs/block-exit, direct-dest aliasing,
    and exact-binary32 fmadds tracking vs interpreter and NS_JIT_SCALAR_FP_FAST=0."""
    checks = 0

    def verify_prog(label, setup, body, readback, *, check_fast_shrink=False,
                    expect_fprf_bfi=None, expect_fpcc_bfi=None,
                    extra_regs=(4, 5, 6, 7), extra_env=None):
        nonlocal checks
        site = START + 4 * len(setup)
        prog = [*setup, *body, *readback]
        i_interp = runner.q(prog, site, route="interp")
        i_fast = runner.q(prog, site, route="jit", extra_env=extra_env)
        slow_env = dict(extra_env or {})
        slow_env["NS_JIT_SCALAR_FP_FAST"] = "0"
        i_slow = runner.q(prog, site, route="jit", extra_env=slow_env)

        def _verify_fast(res, label=label, i_interp=i_interp, i_fast=i_fast, i_slow=i_slow,
                         check_fast_shrink=check_fast_shrink,
                         expect_fprf_bfi=expect_fprf_bfi, expect_fpcc_bfi=expect_fpcc_bfi,
                         extra_regs=extra_regs):
            interp, _ = res[i_interp]
            fast, flog = res[i_fast]
            slow, slog = res[i_slow]
            for r in extra_regs:
                if not (interp[r] == fast[r] == slow[r]):
                    raise AssertionError(
                        f"{label}: GPR{r} mismatch interp={interp[r]:08x} "
                        f"fast={fast[r]:08x} fast0={slow[r]:08x}"
                    )
            fwords = dump_arm64_words(flog)
            swords = dump_arm64_words(slog)
            if check_fast_shrink and not (0 < len(fwords) < len(swords)):
                raise AssertionError(
                    f"{label}: expected fast codegen < NS_JIT_SCALAR_FP_FAST=0 "
                    f"(fast={len(fwords)} words, fast0={len(swords)} words)"
                )
            fprf_n, fpcc_n = count_fpscr_bfi(fwords)
            if expect_fprf_bfi is not None and fprf_n != expect_fprf_bfi:
                raise AssertionError(
                    f"{label}: expected {expect_fprf_bfi} FPRF BFI insns, got {fprf_n}\n{flog}"
                )
            if expect_fpcc_bfi is not None and fpcc_n != expect_fpcc_bfi:
                raise AssertionError(
                    f"{label}: expected {expect_fpcc_bfi} FPCC BFI insns, got {fpcc_n}\n{flog}"
                )

        runner.check(_verify_fast)
        checks += 1

    # 1. Dead-FPRF interior chain (4 double ops: first 3 dead, last 1 live before block exit).
    # Each live op has 2 FPRF BFI insns (normal + +/-0.0 cold), dead op has 0 -> total 2!
    setup = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, d2u(1.5), LOAD32),
        *MOVES["load_fpr"](2, d2u(-2.25), LOAD32),
        *MOVES["load_fpr"](3, d2u(3.125), LOAD32),
        *MOVES["load_fpr"](4, d2u(0.75), LOAD32),
        0x48000008, 0x60000000,
    ]
    body_chain = [
        enc_a(63, 5, 1, 2, 0, 21),   # fadd   f5, f1, f2 (dead FPRF, distinct dest)
        enc_a(63, 6, 5, 3, 4, 29),   # fmadd  f6, f5, f4, f3 (dead FPRF, direct addend)
        enc_a(63, 6, 6, 2, 3, 28),   # fmsub  f6, f6, f3, f2 (dead FPRF, dest==srcA alias)
        enc_a(63, 7, 6, 1, 4, 31),   # fnmadd f7, f6, f4, f1 (LIVE FPRF at block exit)
        0x48000008, 0x60000000,
    ]
    rb_f7 = [
        *MOVES["save_fpr"](7, 4, 0x180),
        0xFFE0048E, 0xDBE10188, 0x80C1018C,  # mffs -> r6
        0x7CE00026,                          # mfcr r7
    ]
    verify_prog("dead-fprf-double-chain", setup, body_chain, rb_f7,
                check_fast_shrink=True, expect_fprf_bfi=2)

    # 2. FPRF MUST stay LIVE across a memory op (lwz between two fadd ops -> both emit FPRF = 4 BFIs).
    body_mem_barrier = [
        enc_a(63, 5, 1, 2, 0, 21),   # fadd f5, f1, f2 (LIVE across lwz!)
        0x81210180,                  # lwz  r9, 0x180(r1) (potential DSI barrier)
        enc_a(63, 7, 5, 3, 0, 21),   # fadd f7, f5, f3 (LIVE at block exit)
        0x48000008, 0x60000000,
    ]
    verify_prog("fprf-live-across-mem", setup, body_mem_barrier, rb_f7,
                expect_fprf_bfi=4)

    # 3. FPRF MUST stay LIVE across a conditional branch.
    body_br_barrier = [
        0x2C000000,                  # cmpwi cr0, r0, 0
        enc_a(63, 5, 1, 2, 0, 21),   # fadd f5, f1, f2 (LIVE across bc!)
        0x40820008,                  # bne  +8
        enc_a(63, 7, 5, 3, 0, 21),   # fadd f7, f5, f3
        0x48000008, 0x60000000,
    ]
    # With same-page EBB on, fadd f5 keeps FPRF live across bne (2 BFIs) and fadd f7
    # after bne is in the same block (2 BFIs -> 4 total); EBB=0 stops at bne (2 BFIs).
    verify_prog("fprf-live-across-branch", setup, body_br_barrier, rb_f7,
                expect_fprf_bfi=4)
    verify_prog("fprf-live-across-branch-ebb0", setup, body_br_barrier, rb_f7,
                expect_fprf_bfi=2, extra_env={"NS_JIT_SAME_PAGE_EBB": "0"})

    # 4. fcmpu/fcmpo preserves bit 16 (FPRF[C]):
    #    -0.0 + -0.0 -> FPRF=0x12 (C=1) -> fcmpu -> mffs MUST see C=1!
    #    +1.5 + +1.5 -> FPRF=0x04 (C=0) -> fcmpu -> mffs MUST see C=0!
    for tag, seed_bits in (("negzero-C1", SIGN), ("posnorm-C0", d2u(1.5))):
        s_fcmp = [
            mtfsfi(0, 0), mtfsfi(7, 0),
            *MOVES["load_fpr"](1, seed_bits, LOAD32),
            *MOVES["load_fpr"](2, d2u(2.0), LOAD32),
            *MOVES["load_fpr"](3, d2u(-3.0), LOAD32),
            0x48000008, 0x60000000,
        ]
        # fadd -> fcmpu -> fcmpo -> mffs: fadd MUST keep FPRF (C bit survives!),
        # first fcmpu's FPCC is killed by second fcmpo (1 FPCC BFI total),
        # fadd has 2 FPRF BFIs (normal + zero).
        b_fcmp = [
            enc_a(63, 7, 1, 1, 0, 21),          # fadd  f7, f1, f1
            enc_x(63, 2 << 2, 2, 3, 0),         # fcmpu cr2, f2, f3 (FPCC dead -> killed by fcmpo!)
            enc_x(63, 3 << 2, 3, 2, 32),        # fcmpo cr3, f3, f2 (FPCC live, preserves C!)
            0xFFE0048E,                         # mffs  f31 (blocks kill)
            0xDBE10188, 0x80C1018C,             # stfd/lwz r6 = FPSCR
            0x7CE00026,                         # mfcr r7
            *MOVES["save_fpr"](7, 4, 0x180),
        ]
        verify_prog(f"fcmp-preserve-C-{tag}", s_fcmp, b_fcmp, [],
                    expect_fprf_bfi=2, expect_fpcc_bfi=1)

        # fcmpu followed by fadd: fadd overwrites all 5 bits -> fcmpu skips FPCC (0 FPCC BFIs)!
        b_fcmp_kill = [
            enc_x(63, 2 << 2, 2, 3, 0),         # fcmpu cr2, f2, f3 (FPCC dead -> killed by fadd!)
            enc_a(63, 7, 1, 1, 0, 21),          # fadd  f7, f1, f1 (live at exit)
            0x48000008, 0x60000000,
        ]
        verify_prog(f"fcmp-killed-by-fadd-{tag}", s_fcmp, b_fcmp_kill, rb_f7,
                    expect_fprf_bfi=2, expect_fpcc_bfi=0)

    # 5. Live FPRF at block exit across all 9 FP classes + mcrfs observation.
    fp_class_cases = [
        ("pos-norm",  d2u(2.0),  d2u(1.5)),
        ("neg-norm",  d2u(-2.0), d2u(-1.5)),
        ("pos-zero",  d2u(1.0),  d2u(-1.0)),
        ("neg-zero",  SIGN,      SIGN),
        ("pos-inf",   INF,       d2u(1.0)),
        ("neg-inf",   INF | SIGN, d2u(-1.0)),
        ("pos-subn",  SUBN_F64,  SUBN_F64),
        ("neg-subn",  SUBN_F64 | SIGN, SUBN_F64 | SIGN),
        ("nan",       QNAN_A,    SNAN_B),
    ]
    for cname, a_bits, b_bits in fp_class_cases:
        s_cls = [
            mtfsfi(0, 0), mtfsfi(7, 0),
            *MOVES["load_fpr"](1, a_bits, LOAD32),
            *MOVES["load_fpr"](2, b_bits, LOAD32),
            0x48000008, 0x60000000,
        ]
        # fadd -> mcrfs cr5, 4 (reads FPSCR bits 16..19 = FPRF[FL..FU]) -> mffs
        b_cls = [
            enc_a(63, 7, 1, 2, 0, 21),          # fadd f7, f1, f2 (LIVE before mcrfs!)
            enc_x(63, 5 << 2, 4 << 2, 0, 64),   # mcrfs cr5, 4
            0xFFE0048E, 0xDBE10188, 0x80C1018C, # mffs -> r6
            0x7CE00026,                         # mfcr r7
            *MOVES["save_fpr"](7, 4, 0x180),
        ]
        verify_prog(f"fprf-class-{cname}", s_cls, b_cls, [], expect_fprf_bfi=2)

    # 6. Direct-destination aliasing (distinct, dest==A, dest==B, dest==C) on special inputs
    #    and all 4 rounding modes + NI=1.
    for fpscr_lo in (0, 1, 2, 3, 4, 7):
        s_alias = [
            mtfsfi(0, 0), mtfsfi(7, fpscr_lo),
            *MOVES["load_fpr"](1, QNAN_A, LOAD32),
            *MOVES["load_fpr"](2, SNAN_B, LOAD32),
            *MOVES["load_fpr"](3, INF, LOAD32),
            *MOVES["load_fpr"](4, SIGN, LOAD32),
            *MOVES["load_fpr"](5, SUBN_F64, LOAD32),
            *MOVES["load_fpr"](6, d2u(1.75), LOAD32),
            0x48000008, 0x60000000,
        ]
        b_alias = [
            enc_a(63, 10, 6, 4, 5, 29),   # fmadd  f10, f6, f5, f4 (distinct dest -> subnormal/NI!)
            enc_a(63, 11, 1, 2, 3, 31),   # fnmadd f11, f1, f3, f2 (distinct dest -> NaN precedence!)
            enc_a(63, 6,  6, 5, 4, 28),   # fmsub  f6,  f6, f4, f5 (dest==A alias -> subnormal!)
            enc_a(63, 2,  3, 2, 4, 30),   # fnmsub f2,  f3, f4, f2 (dest==B alias -> Inf*0 + SNaN!)
            enc_a(63, 1,  5, 1, 1, 29),   # fmadd  f1,  f5, f1, f1 (dest==B==C alias -> QNaN!)
            0x48000008, 0x60000000,
        ]
        rb_alias = [
            *MOVES["save_fpr"](10, 4, 0x180),
            *MOVES["save_fpr"](11, 8, 0x188),
            *MOVES["save_fpr"](6, 10, 0x190),
            *MOVES["save_fpr"](2, 12, 0x198),
            *MOVES["save_fpr"](1, 14, 0x1a0),
            0xFFE0048E, 0xDBE101a8, 0x80C101ac, # r6 = FPSCR
            0x7CE00026,                         # r7 = CR
        ]
        verify_prog(f"alias-special-rn{fpscr_lo}", s_alias, b_alias, rb_alias,
                    extra_regs=(4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15))

    # 7. Exact-binary32 tracking for fmadds/fmsubs/fnmadds/fnmsubs:
    #    (a) Inputs proven binary32 from lfs/fadds/frsp/fmr/fabs/fneg/fsel drop FCMPs
    #        yet still preserve SNaN/Inf/subnormal/RN/NI parity!
    #    (b) Input overwritten by lfd (1.0 + 2^-52) clears exact-f32 bit so slow_c still runs!
    f32_vals = [
        struct.unpack(">I", struct.pack(">f", 1.5))[0],
        struct.unpack(">I", struct.pack(">f", -2.25))[0],
        struct.unpack(">I", struct.pack(">f", 3.5))[0],
        0x7F800001,  # binary32 SNaN
        0x7F800000,  # binary32 +Inf
        0x00000001,  # binary32 min subnormal
        0x80000000,  # -0.0f
    ]
    s_f32 = [mtfsfi(0, 0), mtfsfi(7, 0)]
    for idx, w in enumerate(f32_vals):
        s_f32 += [*LOAD32(w), 0x90610200 + idx * 4]  # stw r3, 0x200+idx*4(r1)
    # Also store a non-binary32 double (1.0 + 2^-52) at 0x240(r1) for lfd clear test.
    non_f32 = d2u(1.0) + 1
    s_f32 += [*LOAD32((non_f32 >> 32) & 0xFFFFFFFF), 0x90610240,
              *LOAD32(non_f32 & 0xFFFFFFFF), 0x90610244,
              0x48000008, 0x60000000]
    b_f32 = [
        0xC0210200,                       # lfs f1, 0x200(r1) (1.5f)
        0xC0410204,                       # lfs f2, 0x204(r1) (-2.25f)
        0xC0610208,                       # lfs f3, 0x208(r1) (3.5f)
        0xC081020C,                       # lfs f4, 0x20c(r1) (SNaN)
        0xC0A10210,                       # lfs f5, 0x210(r1) (+Inf)
        0xC0C10214,                       # lfs f6, 0x214(r1) (subnormal)
        0xC0E10218,                       # lfs f7, 0x218(r1) (-0.0f)
        enc_x(63, 8, 0, 1, 72),           # fmr  f8, f1  (propagates exact-f32)
        enc_x(63, 9, 0, 2, 264),          # fabs f9, f2  (propagates exact-f32)
        enc_a(59, 10, 8, 9, 3, 29),       # fmadds  f10, f8, f3, f9  (all 3 proven f32!)
        enc_a(59, 11, 4, 1, 2, 30),       # fnmsubs f11, f4, f2, f1  (proven f32 SNaN -> slow_c!)
        enc_a(59, 12, 5, 7, 6, 28),       # fmsubs  f12, f5, f6, f7  (proven f32 Inf/subn/-0 -> slow_c!)
        0xC9010240,                       # lfd f8, 0x240(r1) (1.0 + 2^-52: CLEARS exact-f32!)
        enc_a(59, 13, 8, 2, 3, 29),       # fmadds  f13, f8, f3, f2  (non-f32 -> MUST take slow_c!)
        0x48000008, 0x60000000,
    ]
    rb_f32 = [
        *MOVES["save_fpr"](10, 4, 0x280),
        *MOVES["save_fpr"](11, 8, 0x288),
        *MOVES["save_fpr"](12, 10, 0x290),
        *MOVES["save_fpr"](13, 12, 0x298),
        0xFFE0048E, 0xDBE102a0, 0x80C102a4, # r6 = FPSCR
        0x7CE00026,                         # r7 = CR
    ]
    verify_prog("fmadds-exact-f32-tracking", s_f32, b_f32, rb_f32,
                check_fast_shrink=True,
                extra_regs=(4, 5, 6, 7, 8, 9, 10, 11, 12, 13))

    return checks


def hot_prefix_len(words):
    """Count AArch64 words up to and including the block-body epilogue RET
    (skipping any earlier entry-poll RET by taking the final RET before cold tails,
    or the first epilogue LDP x27,x28 / RET sequence)."""
    # Match LDP x27, x28, [sp], #16 (0xA8C173FB) followed by RET (0xD65F03C0) within 8 words.
    for idx, w in enumerate(words):
        if w == 0xA8C173FB:
            for j in range(idx + 1, min(idx + 9, len(words))):
                if words[j] == 0xD65F03C0:
                    return j + 1
    return len(words)


def check_dead_fprf_nan_only(runner):
    """Verify GO #1 (NS_JIT_SCALAR_FP_NAN_ONLY): hoisted FPSCR[NI]==0 check,
    FPSCR[NI]==1 subnormal flush-to-signed-zero parity, reused-PC NI flip,
    64-bit NaN payload precedence (double & single, distinct & aliased),
    live XER[CA] + lazy CR0 safety before FCMP, and hot-insn-count shrink."""
    checks = 0
    snan_c = 0xFFF0000000000055

    # 1. FPSCR[NI]==1 vs NI==0 subnormal parity on dead-FPRF double & single chains
    #    (positive & negative subnormals in both binary64 and binary32).
    for fpscr_lo in (0, 3, 4, 7):
        s_ni = [
            mtfsfi(0, 0), mtfsfi(7, fpscr_lo),
            *MOVES["load_fpr"](1, SUBN_F64, LOAD32),          # +2^-1074
            *MOVES["load_fpr"](2, SUBN_F64 | SIGN, LOAD32),   # -2^-1074
            *MOVES["load_fpr"](3, d2u(0.5), LOAD32),          # 0.5
            *MOVES["load_fpr"](4, SUBN_F32, LOAD32),          # +2^-149
            *MOVES["load_fpr"](5, SUBN_F32 | SIGN, LOAD32),   # -2^-149
            *MOVES["load_fpr"](6, d2u(1.0), LOAD32),          # 1.0
            *MOVES["load_fpr"](7, SIGN, LOAD32),              # -0.0
            0x48000008, 0x60000000,
        ]
        b_ni = [
            # All interior ops have dead FPRF -> armed for GO #1 when NI==0, must flush when NI==1!
            enc_a(63, 10, 1, 1, 0, 21),       # fadd   f10, f1, f1  (+subn f64)
            enc_a(63, 11, 2, 2, 0, 21),       # fadd   f11, f2, f2  (-subn f64)
            enc_a(63, 12, 1, 7, 6, 29),       # fmadd  f12, f1, f6, f7 (+subn f64)
            enc_a(63, 13, 2, 7, 6, 29),       # fmadd  f13, f2, f6, f7 (-subn f64)
            enc_a(59, 14, 4, 4, 0, 21),       # fadds  f14, f4, f4  (+subn f32)
            enc_a(59, 15, 5, 5, 0, 21),       # fadds  f15, f5, f5  (-subn f32)
            enc_a(59, 16, 4, 7, 6, 29),       # fmadds f16, f4, f6, f7 (+subn f32)
            enc_x(63, 17, 0, 5, 12),          # frsp   f17, f5      (-subn f32)
            enc_a(63, 18, 6, 3, 0, 21),       # fadd   f18, f6, f3  (live FPRF at exit)
            0x48000008, 0x60000000,
        ]
        rb_ni = [
            *MOVES["save_fpr"](10, 8,  0x180),
            *MOVES["save_fpr"](11, 10, 0x188),
            *MOVES["save_fpr"](12, 12, 0x190),
            *MOVES["save_fpr"](13, 14, 0x198),
            *MOVES["save_fpr"](14, 16, 0x1a0),
            *MOVES["save_fpr"](15, 18, 0x1a8),
            *MOVES["save_fpr"](16, 20, 0x1b0),
            *MOVES["save_fpr"](17, 22, 0x1b8),
            *MOVES["save_fpr"](18, 4,  0x1c0),
            0xFFE0048E, 0xDBE101c8, 0x80C101cc,  # r6 = FPSCR
            0x7CE00026,                          # r7 = CR
        ]
        site = START + 4 * len(s_ni)
        prog = [*s_ni, *b_ni, *rb_ni]
        i_interp = runner.q(prog, site, route="interp")
        i_nan1 = runner.q(prog, site, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "1"})
        i_nan0 = runner.q(prog, site, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "0"})

        def _verify_ni(res, fpscr_lo=fpscr_lo, i_interp=i_interp, i_nan1=i_nan1, i_nan0=i_nan0):
            interp, _ = res[i_interp]
            nan1, _ = res[i_nan1]
            nan0, _ = res[i_nan0]
            for r in (4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23):
                if not (interp[r] == nan1[r] == nan0[r]):
                    raise AssertionError(
                        f"ni-subn-fpscr{fpscr_lo}: GPR{r} mismatch "
                        f"interp={interp[r]:08x} nan1={nan1[r]:08x} nan0={nan0[r]:08x}"
                    )
            if fpscr_lo & 4:
                if nan1[8] != 0 or nan1[9] != 0 or nan1[10] != 0x80000000 or nan1[11] != 0:
                    raise AssertionError(f"ni1 double subn not flushed: +={nan1[8]:08x}{nan1[9]:08x} -={nan1[10]:08x}{nan1[11]:08x}")
                if nan1[16] != 0 or nan1[17] != 0 or nan1[18] != 0x80000000 or nan1[19] != 0:
                    raise AssertionError(f"ni1 single subn not flushed: +={nan1[16]:08x}{nan1[17]:08x} -={nan1[18]:08x}{nan1[19]:08x}")

        runner.check(_verify_ni)
        checks += 1

    # 2. Reuse the same subroutine across mtfsfi NI changes in both directions.
    #    Subroutine at START+4 executes dead-FPRF subnormal fadd + live fadd + blr.
    sub = [
        enc_a(63, 10, 1, 1, 0, 21),           # fadd f10, f1, f1 (dead FPRF -> subn or +0)
        enc_a(63, 11, 2, 2, 0, 21),           # fadd f11, f2, f2 (live FPRF)
        0x4E800020,                           # blr
    ]
    prefix = [
        0x4800001C, *sub, *sub,               # skip two identical bodies at distinct PCs
        0x7D4802A6,                           # mflr r10 (save harness LR)
        *MOVES["load_fpr"](1, SUBN_F64, LOAD32),
        *MOVES["load_fpr"](2, d2u(1.0), LOAD32),
    ]
    # After the second miss, re-enter in IEEE mode. A compile-time hint
    # alone would reinstall the failing specialization. The last case then
    # checks that another PC still specializes and takes its own first miss.
    for modes, second_site, expected_cold in (
        ((0, 4, 0), None, 1),
        ((4, 0, 4), None, 0),
        ((0, 4, 4, 4), None, 2),
        ((0, 4, 0, 4, 0, 4, 0), None, 2),
        ((0, 4, 0, 4, 0, 4, 0, 4), 6, 3),
    ):
        sub_prog = prefix.copy()
        for i, fpscr_lo in enumerate(modes):
            dst_r, off = 14 + 2 * i, 0x180 + 8 * i
            sub_prog += [mtfsfi(7, fpscr_lo)]
            target = 4 if second_site is not None and i >= second_site else 1
            rel = 4 * (target - len(sub_prog))
            sub_prog += [
                0x48000001 | (rel & 0x03FFFFFC),  # bl subroutine
                *MOVES["save_fpr"](10, dst_r, off),
            ]
        sub_prog += [0x7D4803A6]                  # mtlr r10
        i_interp_s = runner.q(sub_prog, START + 4, route="interp")
        i_nan1_s = runner.q(sub_prog, START + 4, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "1"})
        i_census = runner.q(sub_prog, START + 4, route="jit",
                            extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "1", "NS_JIT_EXIT_CENSUS": "1"})

        def _verify_sub(res, modes=modes, expected_cold=expected_cold,
                        i_interp_s=i_interp_s, i_nan1_s=i_nan1_s, i_census=i_census):
            interp_s, _ = res[i_interp_s]
            nan1_s, _ = res[i_nan1_s]
            for i, mode in enumerate(modes):
                r = 14 + 2 * i
                expected = 0 if mode & 4 else 2 * SUBN_F64
                for label, regs in (("interp", interp_s), ("jit", nan1_s)):
                    value = (regs[r] << 32) | regs[r + 1]
                    if value != expected:
                        raise AssertionError(f"{label} call {i} modes={modes}: {value:#x} != {expected:#x}")
            _, log = res[i_census]
            cold = re.search(r"\[JIT-EXIT-CENSUS\] causes .*?fp_ni_cold=(\d+)", log)
            actual_cold = int(cold[1]) if cold else None
            if actual_cold != expected_cold:
                raise AssertionError(f"modes={modes}: expected {expected_cold} NI bailouts, got {actual_cold}")

        runner.check(_verify_sub)
        checks += 1

    # 3. 64-bit NaN payload precedence (low 29 bits!) on dead-FPRF double AND single ops,
    #    distinct AND aliased (dest==A, dest==B, dest==C), PLUS live XER[CA] and lazy CR0
    #    immediately before FCMP.
    s_nan = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, QNAN_A, LOAD32),
        *MOVES["load_fpr"](2, SNAN_B, LOAD32),
        *MOVES["load_fpr"](3, snan_c, LOAD32),
        *MOVES["load_fpr"](4, d2u(1.5), LOAD32),
        *MOVES["load_fpr"](5, QNAN_A, LOAD32),
        *MOVES["load_fpr"](6, SNAN_B, LOAD32),
        *MOVES["load_fpr"](7, snan_c, LOAD32),
        *LOAD32(0xFFFFFFFF),                  # r3 = 0xFFFFFFFF
        0x39000001,                           # li r8, 1
        0x39200000,                           # li r9, 0
        0x48000008, 0x60000000,
    ]
    b_nan = [
        # Set BOTH live XER[CA]=1 (addc) and lazy CR0 (add.) right before dead-FPRF FCMP!
        0x7D034014,                           # addc r8, r3, r8 (r8=0, CA=1!)
        0x7D234215,                           # add. r9, r3, r8 (r9=0xFFFFFFFF, CR0=LT, keeps CA=1!)
        # Single dead-FPRF NaN payload preservation BEFORE FCVT D(hD),S0 (distinct & aliased!)
        enc_a(59, 10, 1, 2, 0, 21),           # fadds  f10, f1, f2 (QNAN_A wins, low bits intact)
        enc_a(59, 11, 4, 2, 0, 21),           # fadds  f11, f4, f2 (SNAN_B quieted, low bits intact)
        enc_a(59, 5,  5, 6, 0, 21),           # fadds  f5,  f5, f6 (dest==A alias! must keep QNAN_A)
        enc_a(59, 6,  4, 6, 0, 21),           # fadds  f6,  f4, f6 (dest==B alias! must keep SNAN_B)
        enc_a(59, 7,  4, 4, 7, 29),           # fmadds f7,  f4, f7, f4 (dest==C alias! must keep snan_c)
        # Double dead-FPRF NaN payload preservation (distinct & aliased)
        enc_a(63, 12, 4, 3, 2, 31),           # fnmadd f12, f4, f2, f3 (frB=snan_c beats frC=SNAN_B!)
        enc_a(63, 13, 1, 2, 3, 29),           # fmadd  f13, f1, f3, f2 (frA=QNAN_A wins)
        enc_a(63, 14, 4, 4, 0, 21),           # fadd   f14, f4, f4 (live FPRF at exit)
        # Consume XER[CA] via adde r8, r8, r8 (must be 1 if CA survived FCMP!) and mfcr r7.
        0x7D084114,                           # adde   r8, r8, r8
        0x7CE00026,                           # mfcr   r7
        0x48000008, 0x60000000,
    ]
    rb_nan = [
        *MOVES["save_fpr"](10, 10, 0x180),
        *MOVES["save_fpr"](11, 12, 0x188),
        *MOVES["save_fpr"](5,  14, 0x190),
        *MOVES["save_fpr"](6,  16, 0x198),
        *MOVES["save_fpr"](7,  18, 0x1a0),
        *MOVES["save_fpr"](12, 20, 0x1a8),
        *MOVES["save_fpr"](13, 22, 0x1b0),
        *MOVES["save_fpr"](14, 4,  0x1b8),
        0xFFE0048E, 0xDBE101c0, 0x80C101c4,   # r6 = FPSCR
    ]
    site_nan = START + 4 * len(s_nan)
    prog_nan = [*s_nan, *b_nan, *rb_nan]
    i_interp_n = runner.q(prog_nan, site_nan, route="interp")
    i_nan1_n = runner.q(prog_nan, site_nan, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "1"})
    i_nan0_n = runner.q(prog_nan, site_nan, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "0"})

    def _verify_nan(res, i_interp_n=i_interp_n, i_nan1_n=i_nan1_n, i_nan0_n=i_nan0_n):
        interp_n, _ = res[i_interp_n]
        nan1_n, _ = res[i_nan1_n]
        nan0_n, _ = res[i_nan0_n]
        for r in (4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23):
            if not (interp_n[r] == nan1_n[r] == nan0_n[r]):
                raise AssertionError(
                    f"nan-payload-ca-cr0: GPR{r} mismatch "
                    f"interp={interp_n[r]:08x} nan1={nan1_n[r]:08x} nan0={nan0_n[r]:08x}"
                )
        if nan1_n[8] != 1:
            raise AssertionError(f"live XER[CA] clobbered before FCMP: r8={nan1_n[8]:08x}")

    runner.check(_verify_nan)
    checks += 1

    # 4. Hot-insn-count & encoding assertion (double chain AND single chain) +
    #    exact NS_JIT_SCALAR_FP_NAN_ONLY=0 rollback check.
    s_hot = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, d2u(1.5), LOAD32),
        *MOVES["load_fpr"](2, d2u(-2.25), LOAD32),
        *MOVES["load_fpr"](3, d2u(3.125), LOAD32),
        *MOVES["load_fpr"](4, d2u(0.75), LOAD32),
        0x48000008, 0x60000000,
    ]
    hot_chains = [
        ("double-hot-chain", [
            enc_a(63, 5, 1, 2, 0, 21),   # fadd   (dead FPRF -> FCMP D; B.VS)
            enc_a(63, 6, 5, 3, 4, 29),   # fmadd  (dead FPRF -> FCMP D; B.VS)
            enc_a(63, 6, 6, 2, 3, 28),   # fmsub  (dead FPRF -> FCMP D; B.VS)
            enc_a(63, 7, 6, 1, 4, 31),   # fnmadd (live FPRF -> FMOV X0, Dn)
            0x48000008, 0x60000000,
        ], False),
        ("single-hot-chain", [
            enc_a(59, 5, 1, 2, 0, 21),   # fadds  (dead FPRF -> FCMP S0; B.VS)
            enc_a(59, 6, 5, 3, 0, 20),   # fsubs  (dead FPRF -> FCMP S0; B.VS)
            enc_x(63, 6, 0, 6, 12),      # frsp   (dead FPRF -> FCMP S0; B.VS)
            enc_a(59, 7, 6, 4, 0, 21),   # fadds  (live FPRF -> FMOV W0, S0)
            0x48000008, 0x60000000,
        ], True),
    ]
    rb_hot = [
        *MOVES["save_fpr"](7, 4, 0x180),
        0xFFE0048E, 0xDBE10188, 0x80C1018C,
        0x7CE00026,
    ]
    site_hot = START + 4 * len(s_hot)
    for label, body_h, is_single in hot_chains:
        prog_h = [*s_hot, *body_h, *rb_hot]
        i_interp_h = runner.q(prog_h, site_hot, route="interp")
        i_r1 = runner.q(prog_h, site_hot, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "1"})
        i_r0 = runner.q(prog_h, site_hot, route="jit", extra_env={"NS_JIT_SCALAR_FP_NAN_ONLY": "0"})

        def _verify_hot(res, label=label, is_single=is_single,
                        i_interp_h=i_interp_h, i_r1=i_r1, i_r0=i_r0):
            interp_h, _ = res[i_interp_h]
            r1, log1 = res[i_r1]
            r0, log0 = res[i_r0]
            for r in (4, 5, 6, 7):
                if not (interp_h[r] == r1[r] == r0[r]):
                    raise AssertionError(f"{label}: GPR{r} mismatch interp={interp_h[r]:08x} r1={r1[r]:08x} r0={r0[r]:08x}")
            w1 = dump_arm64_words(log1)
            w0 = dump_arm64_words(log0)
            h1 = hot_prefix_len(w1)
            h0 = hot_prefix_len(w0)
            if h0 - h1 != 7:
                raise AssertionError(f"{label}: expected hot shrink of 7 insns, got h0={h0} h1={h1} (delta={h0 - h1})")
            bvs_1 = sum(1 for w in w1[:h1] if (w & 0xFF00001F) == 0x54000006)
            bvs_0 = sum(1 for w in w0[:h0] if (w & 0xFF00001F) == 0x54000006)
            ni_tbnz_1 = sum(1 for w in w1[:h1] if (w & 0xFFF8001F) == 0x37100010)
            ni_tbnz_0 = sum(1 for w in w0[:h0] if (w & 0xFFF8001F) == 0x37100010)
            if is_single:
                fmov_1 = sum(1 for w in w1[:h1] if (w & 0xFFFFFC1F) == 0x1E260000)
                fmov_0 = sum(1 for w in w0[:h0] if (w & 0xFFFFFC1F) == 0x1E260000)
            else:
                fmov_1 = sum(1 for w in w1[:h1] if (w & 0xFFFFFC1F) == 0x9E660000)
                fmov_0 = sum(1 for w in w0[:h0] if (w & 0xFFFFFC1F) == 0x9E660000)
            if not (bvs_1 == 3 and bvs_0 == 0 and ni_tbnz_1 == 1 and ni_tbnz_0 == 0 and fmov_1 == 1 and fmov_0 == 4):
                raise AssertionError(
                    f"{label}: encoding mismatch bvs=({bvs_1},{bvs_0}) ni_tbnz=({ni_tbnz_1},{ni_tbnz_0}) "
                    f"fmov=({fmov_1},{fmov_0})"
                )

        runner.check(_verify_hot)
        checks += 1

    return checks


def check_native_fpscr_ops(runner):
    """Verify native Rc=0 FPSCR control ops (mffs, mtfsf, mtfsfi, mtfsb0, mtfsb1):
    non-block-breaking emission, NS_JIT_NATIVE_FPSCR_OPS=0 rollback, all 4 RN
    transitions synced to host FPCR (verified via rounding-sensitive fadd/fctiw),
    FM mask + derived VX/FEX + sticky FX rules, mid-block NI=1 cold exit with
    dirty GPR/FPR/XER.CA flush and icount parity, and dead_fprf interactions."""
    checks = 0

    def mtfsf(fm, fb, rc=0):
        return 0xFC00058E | ((fm & 0xFF) << 17) | ((fb & 31) << 11) | rc

    def mffs(fd, rc=0):
        return 0xFC00048E | ((fd & 31) << 21) | rc

    def mtfsb0(bit, rc=0):
        return 0xFC00008C | ((bit & 31) << 21) | rc

    def mtfsb1(bit, rc=0):
        return 0xFC00004C | ((bit & 31) << 21) | rc

    # 1. Per-op rollback check: each of the 5 Rc=0 ops compiles natively by default
    #    (no fallback, non-block-breaking) and bridges on NS_JIT_NATIVE_FPSCR_OPS=0.
    ops = [
        ("mffs",   mffs(10)),
        ("mtfsf",  mtfsf(0xFF, 2)),
        ("mtfsfi", mtfsfi(7, 2)),
        ("mtfsb0", mtfsb0(31)),
        ("mtfsb1", mtfsb1(3)),
    ]
    for name, word in ops:
        setup = [
            mtfsfi(0, 0), mtfsfi(7, 1),
            *MOVES["load_fpr"](2, 0x0000000084000082, LOAD32),  # OX + VE + RN=2
            *MOVES["load_fpr"](10, d2u(9.0), LOAD32),
            0x48000008, 0x60000000,
        ]
        site = START + 4 * len(setup)
        body = [
            word,
            0x3900002A,  # li r8, 42 (stays in same block when native!)
        ]
        readback = [
            *MOVES["save_fpr"](10, 4, 0x200),
            mffs(31), 0xDBE10208, 0x80C1020C,  # r6 = FPSCR
            0x7CE00026,                        # r7 = CR
        ]
        prog = [*setup, *body, *readback]
        i_interp = runner.q(prog, site, route="interp")
        i_native = runner.q(prog, site, route="jit")
        i_rollback = runner.q(prog, site, route="jit", extra_env={"NS_JIT_NATIVE_FPSCR_OPS": "0"})

        def _verify_fpscr_op(res, name=name, word=word,
                             i_interp=i_interp, i_native=i_native, i_rollback=i_rollback):
            interp, _ = res[i_interp]
            native, nlog = res[i_native]
            rollback, rlog = res[i_rollback]
            if f"FALLBACK->inline-interp at +0 op={word:08x}" in nlog:
                raise AssertionError(f"{name}: expected native emission, saw fallback\n{nlog}")
            if "[JIT-FPSCR-OPS] enabled=1" not in nlog:
                raise AssertionError(f"{name}: missing [JIT-FPSCR-OPS] enabled=1 receipt\n{nlog}")
            if f"FALLBACK->inline-interp at +0 op={word:08x}" not in rlog:
                raise AssertionError(f"{name}: NS_JIT_NATIVE_FPSCR_OPS=0 did not force fallback\n{rlog}")
            if "[JIT-FPSCR-OPS] enabled=0" not in rlog:
                raise AssertionError(f"{name}: missing [JIT-FPSCR-OPS] enabled=0 receipt\n{rlog}")
            for r in (4, 5, 6, 7, 8):
                if not (interp[r] == native[r] == rollback[r]):
                    raise AssertionError(
                        f"{name}: GPR{r} mismatch interp={interp[r]:08x} "
                        f"native={native[r]:08x} rollback={rollback[r]:08x}"
                    )

        runner.check(_verify_fpscr_op)
        checks += 1

    # 2. Single-block RN-switching torture: CINEBENCH mffs/mtfsf save-restore plus
    #    mtfsf 1, mtfsfi 7, and mtfsb0/mtfsb1 switching across all 4 rounding modes
    #    (and unchanged-RN fast-path) with rounding-sensitive fadd and fctiw in ONE block.
    one_plus_half_ulp = d2u(1.0) + 1   # 1.0 + 2^-52
    tiny_pos = 0x3C90000000000000      # 2^-54 (< 0.5 ULP of 1.0; rounds up only in +Inf)
    tiny_neg = tiny_pos | SIGN         # -2^-54 (rounds down only in -Inf)
    s_rn = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, d2u(1.0), LOAD32),
        *MOVES["load_fpr"](2, tiny_pos, LOAD32),
        *MOVES["load_fpr"](3, tiny_neg, LOAD32),
        *MOVES["load_fpr"](4, d2u(1.5), LOAD32),
        *MOVES["load_fpr"](5, d2u(-1.5), LOAD32),
        *MOVES["load_fpr"](6, 0x0000000000000001, LOAD32),  # RN=1 (RZ)
        *MOVES["load_fpr"](7, 0x0000000000000002, LOAD32),  # RN=2 (+Inf)
        *MOVES["load_fpr"](8, 0x0000000000000003, LOAD32),  # RN=3 (-Inf)
        *MOVES["load_fpr"](9, one_plus_half_ulp, LOAD32),
        0x48000008, 0x60000000,
    ]
    site_rn = START + 4 * len(s_rn)
    b_rn = [
        mffs(10),                             # save initial FPSCR (RN=0)
        mtfsf(0x01, 6),                       # RN=0 -> RN=1 (RZ)
        enc_x(63, 11, 0, 4, 14),              # fctiw f11, +1.5 under RZ -> 1
        enc_x(63, 12, 0, 5, 14),              # fctiw f12, -1.5 under RZ -> -1
        mtfsf(0x01, 6),                       # RN=1 -> RN=1 (unchanged RN fast-path!)
        mtfsf(0x01, 7),                       # RN=1 -> RN=2 (+Inf)
        enc_a(63, 13, 1, 2, 0, 21),           # fadd f13, 1.0, +2^-54 under +Inf -> 1+2^-52
        mtfsf(0x01, 8),                       # RN=2 -> RN=3 (-Inf)
        enc_a(63, 14, 1, 3, 0, 21),           # fadd f14, 1.0, -2^-54 under -Inf -> 1-2^-53
        mtfsf(0xFF, 10),                      # restore saved FPSCR (RN=3 -> RN=0)
        enc_x(63, 15, 0, 4, 14),              # fctiw f15, +1.5 under RN=0 -> 2 (ties-to-even)
        mtfsfi(7, 2),                         # RN=0 -> RN=2 (+Inf) via mtfsfi
        enc_a(63, 16, 9, 2, 0, 21),           # fadd f16, 1+2^-52, +2^-54 under +Inf
        mtfsb1(31),                           # RN=2 -> RN=3 (-Inf) via mtfsb1
        enc_a(63, 17, 1, 3, 0, 21),           # fadd f17, 1.0, -2^-54 under -Inf
        mtfsb0(30),                           # RN=3 -> RN=1 (RZ) via mtfsb0
        enc_x(63, 18, 0, 4, 14),              # fctiw f18, +1.5 under RZ -> 1
        mtfsb0(31),                           # RN=1 -> RN=0 (RN) via mtfsb0
        0x48000008, 0x60000000,
    ]
    rb_rn = [
        *MOVES["save_fpr"](11, 4, 0x200),
        *MOVES["save_fpr"](12, 6, 0x208),
        *MOVES["save_fpr"](13, 8, 0x210),
        *MOVES["save_fpr"](14, 10, 0x218),
        *MOVES["save_fpr"](15, 12, 0x220),
        *MOVES["save_fpr"](16, 14, 0x228),
        *MOVES["save_fpr"](17, 16, 0x230),
        *MOVES["save_fpr"](18, 18, 0x238),
        mffs(31), 0xDBE10240, 0x82810244,     # r20 = FPSCR
    ]
    prog_rn = [*s_rn, *b_rn, *rb_rn]
    i_interp_rn = runner.q(prog_rn, site_rn, route="interp")
    i_native_rn = runner.q(prog_rn, site_rn, route="jit")

    def _verify_rn(res, i_interp_rn=i_interp_rn, i_native_rn=i_native_rn):
        interp, _ = res[i_interp_rn]
        native, nlog = res[i_native_rn]
        if "FALLBACK->inline-interp" in nlog:
            raise AssertionError(f"rn-switch-block: unexpected fallback in native FPSCR block\n{nlog}")
        for r in range(4, 21):
            if interp[r] != native[r]:
                raise AssertionError(
                    f"rn-switch-block: GPR{r} mismatch interp={interp[r]:08x} native={native[r]:08x}"
                )

    runner.check(_verify_rn)
    checks += 1

    # 3. Mid-block mtfsf NI=1 transition: verifies FpscrNiColdEntry cold exit flushes
    #    dirty GPRs, dirty FPRs, live XER.CA, updates FPSCR+FPCR, exits at pc+4, and
    #    runs the following subnormal op under NI=1 (plus NS_ICOUNT_EXACT=1 parity).
    for fm_val, tag in ((0x01, "fm01-ni1"), (0xFF, "fmff-ni1")):
        s_ni = [
            mtfsfi(0, 0), mtfsfi(7, 0),
            *MOVES["load_fpr"](1, SUBN_F64, LOAD32),
            *MOVES["load_fpr"](2, 0x0000000000000007, LOAD32),  # NI=1, RN=3 (-Inf)
            *MOVES["load_fpr"](3, d2u(3.25), LOAD32),
            *LOAD32(0xFFFFFFFF), 0x7C6A1B78,                    # mr r10, r3 (-1)
            0x39600005,                                         # li r11, 5
            0x48000008, 0x60000000,
        ]
        site_ni = START + 4 * len(s_ni)
        b_ni = [
            0x318A0001,                       # addic r12, r10, 1 (r12=0, live XER.CA=1!)
            0x396B0007,                       # addi  r11, r11, 7 (dirty GPR r11=12)
            enc_a(63, 4, 3, 3, 0, 21),        # fadd  f4, f3, f3  (dirty FPR f4=6.5)
            mtfsf(fm_val, 2),                 # sets NI=1, RN=3 -> MUST take cold exit at pc+4!
            enc_a(63, 5, 1, 1, 0, 21),        # fadd  f5, SUBN_F64, SUBN_F64 (under NI=1 -> +0.0!)
            0x7D8C5914,                       # adde  r12, r12, r11 (must see live CA=1 -> 13!)
            0x48000008, 0x60000000,
        ]
        rb_ni = [
            *MOVES["save_fpr"](4, 4, 0x200),
            *MOVES["save_fpr"](5, 6, 0x208),
            mffs(31), 0xDBE10210, 0x81010214, # r8 = FPSCR
            0x7D200026,                       # r9 = CR
        ]
        prog_ni = [*s_ni, *b_ni, *rb_ni]
        i_interp_ni = runner.q(prog_ni, site_ni, route="interp")
        i_native_ni = runner.q(prog_ni, site_ni, route="jit")
        i_ic_ni = runner.q(prog_ni, site_ni, route="jit", extra_env={"NS_ICOUNT_EXACT": "1"})

        def _verify_fpscr_ni(res, tag=tag, i_interp_ni=i_interp_ni, i_native_ni=i_native_ni, i_ic_ni=i_ic_ni):
            interp, _ = res[i_interp_ni]
            native, nlog = res[i_native_ni]
            ic_jit, _ = res[i_ic_ni]
            if "FALLBACK->inline-interp" in nlog:
                raise AssertionError(f"{tag}: unexpected fallback before NI=1 cold exit\n{nlog}")
            for r in (4, 5, 6, 7, 8, 9, 11, 12):
                if not (interp[r] == native[r] == ic_jit[r]):
                    raise AssertionError(
                        f"{tag}: GPR{r} mismatch interp={interp[r]:08x} "
                        f"native={native[r]:08x} icount={ic_jit[r]:08x}"
                    )

        runner.check(_verify_fpscr_ni)
        checks += 1

    # 4. dead_fprf interactions with mffs and mtfsf:
    #    (a) fadd; mffs; fadd -> first fadd MUST keep FPRF (4 BFIs total).
    #    (b) fadd; mtfsf 0x18, f3; fadd -> mtfsf 0x18 kills all 5 FPRF bits -> first fadd elides FPRF (2 BFIs).
    #    (c) fadd; mtfsf 0x01, f3 (NI=1); fadd -> conservative NI=1 barrier keeps first fadd FPRF (4 BFIs).
    #    (d) fadd; mtfsf 0x08, f3; mffs -> mtfsf 0x08 only overwrites FPCC, leaving FPRF.C live to mffs (2 BFIs on 1 fadd).
    s_df = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, SIGN, LOAD32),                # -0.0 -> fadd(-0,-0) gives FPRF=0x12 (C=1)
        *MOVES["load_fpr"](2, d2u(2.5), LOAD32),
        *MOVES["load_fpr"](3, 0x0000000000004007, LOAD32),  # FPCC=4, NI=1, RN=3
        0x48000008, 0x60000000,
    ]
    df_cases = [
        ("dead-fprf-mffs-reads", [
            enc_a(63, 5, 1, 1, 0, 21),        # fadd f5, -0, -0 (LIVE before mffs!)
            mffs(10),                         # reads FPRF=0x12
            enc_a(63, 7, 2, 2, 0, 21),        # fadd f7, 2.5, 2.5 (LIVE at exit)
            0x48000008, 0x60000000,
        ], 4),
        ("dead-fprf-mtfsf-0x18-kills", [
            enc_a(63, 5, 1, 1, 0, 21),        # fadd f5, -0, -0 (DEAD: killed by mtfsf 0x18!)
            mtfsf(0x18, 3),                   # overwrites all 5 FPRF bits
            enc_a(63, 7, 2, 2, 0, 21),        # fadd f7, 2.5, 2.5 (LIVE at exit)
            0x48000008, 0x60000000,
        ], 2),
        ("dead-fprf-mtfsf-0x01-ni-barrier", [
            enc_a(63, 5, 1, 1, 0, 21),        # fadd f5, -0, -0 (LIVE across mtfsf 0x01 NI exit!)
            mtfsf(0x01, 3),                   # takes NI=1 cold exit; FPRF=0x12 MUST survive!
            mffs(10),                         # reads FPSCR right after NI=1 exit
            enc_a(63, 7, 2, 2, 0, 21),        # fadd f7, 2.5, 2.5
            0x48000008, 0x60000000,
        ], 4),
        ("dead-fprf-mtfsf-0x08-preserves-C", [
            enc_a(63, 5, 1, 1, 0, 21),        # fadd f5, -0, -0 (FPRF.C=1 MUST survive mtfsf 0x08!)
            mtfsf(0x08, 3),                   # writes FPCC=4 only, preserves C=1
            mffs(10),                         # observes C=1 | FPCC=4 -> FPRF=0x14
            0x48000008, 0x60000000,
        ], 2),
    ]
    rb_df = [
        *MOVES["save_fpr"](10, 4, 0x200),
        mffs(31), 0xDBE10208, 0x80C1020C,     # r6 = FPSCR
    ]
    for label, body, expect_bfi in df_cases:
        site_df = START + 4 * len(s_df)
        prog_df = [*s_df, *body, *rb_df]
        i_interp_df = runner.q(prog_df, site_df, route="interp")
        i_native_df = runner.q(prog_df, site_df, route="jit")

        def _verify_df(res, label=label, expect_bfi=expect_bfi,
                       i_interp_df=i_interp_df, i_native_df=i_native_df):
            interp, _ = res[i_interp_df]
            native, nlog = res[i_native_df]
            for r in (4, 5, 6):
                if interp[r] != native[r]:
                    raise AssertionError(
                        f"{label}: GPR{r} mismatch interp={interp[r]:08x} native={native[r]:08x}"
                    )
            fprf_n, _ = count_fpscr_bfi(dump_arm64_words(nlog))
            if fprf_n != expect_bfi:
                raise AssertionError(
                    f"{label}: expected {expect_bfi} FPRF BFI insns, got {fprf_n}\n{nlog}"
                )

        runner.check(_verify_df)
        checks += 1

    # 5. Combined GO #1 (NS_JIT_SCALAR_FP_NAN_ONLY) + Promote 8A interop:
    #    (a) Block with dead-FPRF arithmetic (hoists NI==0 + FCMP; B.VS), then mid-block
    #        mtfsf 0x01 setting NI=1, followed by dead-FPRF + live subnormal fadd:
    #        cold_ni_exit MUST fire before the subnormal ops so they flush to +/-0.0!
    #    (b) CINEBENCH pattern: leading mffs + mtfsf 1 (NI=0, RN=1) followed by dead-FPRF
    #        arithmetic gets BOTH native FPSCR ops AND GO #1 NI==0 NaN-only hoisting.
    s_combo = [
        mtfsfi(0, 0), mtfsfi(7, 0),
        *MOVES["load_fpr"](1, SUBN_F64, LOAD32),
        *MOVES["load_fpr"](2, SUBN_F64 | SIGN, LOAD32),
        *MOVES["load_fpr"](3, d2u(1.75), LOAD32),
        *MOVES["load_fpr"](4, 0x0000000000000007, LOAD32),  # NI=1, RN=3
        *MOVES["load_fpr"](6, 0x0000000000000001, LOAD32),  # NI=0, RN=1 (RZ)
        0x48000008, 0x60000000,
    ]
    site_c1 = START + 4 * len(s_combo)
    b_c1 = [
        enc_a(63, 7, 3, 3, 0, 21),            # fadd f7, 1.75, 1.75 (dead FPRF -> GO #1 B.VS!)
        enc_a(63, 8, 7, 3, 0, 21),            # fadd f8, f7, 1.75 (live before mtfsf)
        mtfsf(0x01, 4),                       # sets NI=1, RN=3 -> MUST take cold_ni_exit at pc+4!
        enc_a(63, 9, 1, 1, 0, 21),            # fadd f9, +subn, +subn (NI=1 -> +0.0, even though dead FPRF!)
        enc_a(63, 10, 2, 2, 0, 21),           # fadd f10, -subn, -subn (NI=1 -> -0.0!)
        0x48000008, 0x60000000,
    ]
    rb_c1 = [
        *MOVES["save_fpr"](8, 4, 0x200),
        *MOVES["save_fpr"](9, 6, 0x208),
        *MOVES["save_fpr"](10, 8, 0x210),
        mffs(31), 0xDBE10218, 0x8141021C,     # r10 = FPSCR
    ]
    prog_c1 = [*s_combo, *b_c1, *rb_c1]
    i_interp_c1 = runner.q(prog_c1, site_c1, route="interp")
    i_jit_c1 = runner.q(prog_c1, site_c1, route="jit")

    def _verify_c1(res, i_interp_c1=i_interp_c1, i_jit_c1=i_jit_c1):
        interp_c1, _ = res[i_interp_c1]
        jit_c1, log_c1 = res[i_jit_c1]
        if "FALLBACK->inline-interp" in log_c1:
            raise AssertionError(f"go1-8a-ni-exit: unexpected fallback\n{log_c1}")
        w_c1 = dump_arm64_words(log_c1)
        h_c1 = hot_prefix_len(w_c1)
        ni_tbnz_c1 = sum(1 for w in w_c1[:h_c1] if (w & 0xFFF8001F) == 0x37100010)
        bvs_c1 = sum(1 for w in w_c1[:h_c1] if (w & 0xFF00001F) == 0x54000006)
        if ni_tbnz_c1 != 1 or bvs_c1 < 1:
            raise AssertionError(f"go1-8a-ni-exit: expected GO #1 hoist (ni_tbnz={ni_tbnz_c1}, bvs={bvs_c1})\n{log_c1}")
        if jit_c1[6] != 0 or jit_c1[7] != 0 or jit_c1[8] != 0x80000000 or jit_c1[9] != 0:
            raise AssertionError(f"go1-8a-ni-exit: subnormals did not flush to +/-0.0: {jit_c1}")
        for r in (4, 5, 6, 7, 8, 9, 10):
            if interp_c1[r] != jit_c1[r]:
                raise AssertionError(f"go1-8a-ni-exit: GPR{r} mismatch interp={interp_c1[r]:08x} jit={jit_c1[r]:08x}")

    runner.check(_verify_c1)
    checks += 1

    site_c2 = START + 4 * len(s_combo)
    b_c2 = [
        mffs(11),                             # save FPSCR (NI=0, RN=0)
        mtfsf(0x01, 6),                       # RN=1 (RZ), NI=0 (stays in block!)
        enc_a(63, 7, 3, 3, 0, 21),            # dead FPRF -> GO #1 B.VS!
        enc_a(63, 8, 7, 3, 0, 21),            # dead FPRF -> GO #1 B.VS!
        enc_a(63, 9, 8, 3, 0, 21),            # live at exit
        mtfsf(0xFF, 11),                      # restore FPSCR (RN=0)
        0x48000008, 0x60000000,
    ]
    rb_c2 = [
        *MOVES["save_fpr"](9, 4, 0x200),
        mffs(31), 0xDBE10208, 0x80C1020C,     # r6 = FPSCR
    ]
    prog_c2 = [*s_combo, *b_c2, *rb_c2]
    i_interp_c2 = runner.q(prog_c2, site_c2, route="interp")
    i_jit_c2 = runner.q(prog_c2, site_c2, route="jit")

    def _verify_c2(res, i_interp_c2=i_interp_c2, i_jit_c2=i_jit_c2):
        interp_c2, _ = res[i_interp_c2]
        jit_c2, log_c2 = res[i_jit_c2]
        if "FALLBACK->inline-interp" in log_c2:
            raise AssertionError(f"go1-8a-cinebench-block: unexpected fallback\n{log_c2}")
        w_c2 = dump_arm64_words(log_c2)
        h_c2 = hot_prefix_len(w_c2)
        ni_tbnz_c2 = sum(1 for w in w_c2[:h_c2] if (w & 0xFFF8001F) == 0x37100010)
        bvs_c2 = sum(1 for w in w_c2[:h_c2] if (w & 0xFF00001F) == 0x54000006)
        if ni_tbnz_c2 != 1 or bvs_c2 != 3:
            raise AssertionError(
                f"go1-8a-cinebench-block: expected GO #1 hoist across mffs/mtfsf "
                f"(ni_tbnz={ni_tbnz_c2}, bvs={bvs_c2})\n{log_c2}"
            )
        for r in (4, 5, 6):
            if interp_c2[r] != jit_c2[r]:
                raise AssertionError(f"go1-8a-cinebench-block: GPR{r} mismatch interp={interp_c2[r]:08x} jit={jit_c2[r]:08x}")

    runner.check(_verify_c2)
    checks += 1

    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-native-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        runner = BatchRunner(binary, prefs)
        n_forms = check_all_21_forms_and_rollback(runner)
        n_chains = check_chained_ra_and_cold_trampoline(runner)
        n_fast = check_dead_fprf_ool_and_barriers(runner)
        n_nan_only = check_dead_fprf_nan_only(runner)
        n_fpscr = check_native_fpscr_ops(runner)
        runner.flush()
    print(f"SCALAR-FP-NATIVE forms={n_forms} chains={n_chains} fast={n_fast} nan_only={n_nan_only} fpscr={n_fpscr} failures=0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
