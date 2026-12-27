#!/usr/bin/env python3
"""Differential & codegen gate for Item #7 (#36):
- Hardware FPSR.QC (bit 27) sticky VSCR[SAT] tracking (NS_JIT_ALTIVEC_SAT_QC=1 vs =0 vs interp)
- REV32-free vmsumuhm / vmsumshm
- Newly lowered vadd*s, vsub*s, vpk*s, vsum4sbs, vcmpequh., vcmpeqfp, vrefp, vexptefp, vlogefp
"""
import os
import re
import runpy
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool
GEN = runpy.run_path(str(ROOT / "jit-test/gen-altivec-vectors.py"))
BIN = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"
BASE_PC = 0x10004000
OFF = GEN["OFF"]


def H(w): return GEN["H"](w)
def vx(vd, va, vb, xo): return GEN["vx"](vd, va, vb, xo)
def va_op(vd, va, vb, vc, xo): return GEN["va"](vd, va, vb, vc, xo)
def li(rd, simm): return GEN["li"](rd, simm)
def lis(rd, simm): return GEN["lis"](rd, simm)
def ori(rd, uimm): return GEN["ori"](rd, uimm)
def lwz(rd, d, ra): return GEN["lwz"](rd, d, ra)
def stvx(vs, ra, rb): return GEN["stvx"](vs, ra, rb)
def mfvscr(vd): return GEN["mfvscr"](vd)
def mtcrf_all(rs): return GEN["mtcrf_all"](rs)
def mfcr(rd): return GEN["mfcr"](rd)
def branch_rel(off): return GEN["branch_rel"](off)


def load_words(vr, words):
    raw = []
    for w in words:
        raw.extend([(w >> 24) & 0xff, (w >> 16) & 0xff, (w >> 8) & 0xff, w & 0xff])
    return GEN["load_bytes"](vr, raw)


def store_read(vr, gpr_base, slot_off):
    return [li(3, slot_off), stvx(vr, 1, 3)] + [
        lwz(gpr_base + i, slot_off + 4 * i, 1) for i in range(4)
    ]


def read_vscr(gpr, slot_off):
    return [mfvscr(15), li(3, slot_off), stvx(15, 1, 3), lwz(gpr, slot_off + 12, 1)]


def prepare_prog(req):
    program, use_jit, sat_qc, fp_fast, dump_pc, debug_pc = req
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        NS_USE_JIT=str(use_jit),
        NS_TEST_JIT=str(use_jit),
        NS_TEST_DUMP="1",
        NS_TEST_HEX=" ".join(H(w) for w in program),
        NS_JIT_ALTIVEC_SAT_QC=str(sat_qc),
        NS_JIT_ALTIVEC_FP_FAST=str(fp_fast),
    )
    if dump_pc is not None:
        env["NS_JIT_DUMP_ARM64"] = f"{dump_pc:x}"
    if debug_pc is not None:
        env["NS_JIT_DEBUG_PC"] = f"{debug_pc:x}"
    return [str(BIN), "--config", str(PREFS)], env


def score_prog(req, _env, res, exc):
    _, use_jit, _, _, dump_pc, _ = req
    if exc is not None:
        raise SystemExit(f"exec error: {exc}")
    out = (res.stdout or "") + (res.stderr or "")
    if res.returncode != 0:
        raise SystemExit(f"exit={res.returncode}\n{out}")
    if use_jit and "reached_sentinel=1" not in out:
        raise SystemExit(f"JIT did not reach sentinel\n{out}")
    m = re.search(r"^REGDUMP:(.*)$", out, re.M)
    if not m:
        raise SystemExit(f"missing REGDUMP\n{out}")
    regs = {int(k): int(v, 16) for k, v in re.findall(r"GPR(\d+)=([0-9a-fA-F]+)", m.group(1))}
    words = []
    if dump_pc is not None:
        dm = re.search(rf"\[JIT-DUMP-ARM64\] ppc={dump_pc:08x}\.\.[^\n]*\n((?:  \+[^\n]*\n)+)", out)
        if dm:
            words = [int(t, 16) for t in re.sub(r"\+[0-9a-f]+:", "", dm.group(1)).split()]
    return regs, words, out


PENDING_PARITY = []


def check_parity(name, program, check_gprs, *, dump_pc=None, no_fallback_pc=None, expect=None, on_done=None):
    PENDING_PARITY.append((name, program, list(check_gprs), dump_pc, no_fallback_pc, expect, on_done))


def flush_parity():
    reqs = []
    for _name, program, _check_gprs, dump_pc, no_fallback_pc, _expect, _on_done in PENDING_PARITY:
        reqs.append((program, 0, 1, 1, None, None))
        reqs.append((program, 1, 1, 1, dump_pc, no_fallback_pc))
        reqs.append((program, 1, 0, 1, dump_pc, None))
    jobs = conformance_pool.resolve_jobs()
    with tempfile.TemporaryDirectory(prefix="altivec-sat-qc-pool-") as tmp:
        home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
        outcomes = [
            outcome
            for _, outcome in conformance_pool.run_hex_batch(
                reqs, prepare_prog, score_prog,
                binary=BIN, prefs=PREFS, home_pool=home_pool, jobs=jobs, timeout=30, cwd=ROOT,
            )
        ]
    for idx, (name, _program, check_gprs, _dump_pc, no_fallback_pc, expect, on_done) in enumerate(PENDING_PARITY):
        interp, _, _ = outcomes[3 * idx]
        qc1, words1, log1 = outcomes[3 * idx + 1]
        qc0, words0, _ = outcomes[3 * idx + 2]
        for g in check_gprs:
            if interp[g] != qc1[g] or interp[g] != qc0[g]:
                raise SystemExit(
                    f"{name}: GPR{g} mismatch interp={interp[g]:08x} qc1={qc1[g]:08x} qc0={qc0[g]:08x}"
                )
        if expect:
            for g, want in expect.items():
                if qc1[g] != want:
                    raise SystemExit(f"{name}: GPR{g} got={qc1[g]:08x} want={want:08x}")
        if no_fallback_pc is not None and "FALLBACK->inline-interp" in log1:
            raise SystemExit(f"{name}: unexpected interpreter fallback at {no_fallback_pc:08x}\n{log1}")
        if on_done is not None:
            on_done(words1, words0)
    PENDING_PARITY.clear()


def test_stale_qc_and_sticky():
    # Block 1 saturates (leaves HW FPSR.QC=1); mtvscr 0 clears guest VSCR[SAT]
    # without clearing HW FPSR.QC; Block 2 runs unsaturated ops -> MUST read SAT=0!
    prog = (
        GEN["nj_jit_entry"](0)
        + load_words(1, [0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff])
        + load_words(2, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
        + [branch_rel(4), vx(3, 1, 2, 832)]  # vaddshs saturates
        + read_vscr(5, OFF + 0x20)           # GPR5 must be 1
        + GEN["nj_jit_entry"](0)             # mtvscr 0 -> guest SAT=0, HW QC still 1!
        + load_words(1, [0x00010002, 0x00030004, 0x00050006, 0x00070008])
        + load_words(2, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
        + [
            branch_rel(4),
            vx(3, 1, 2, 832),   # vaddshs (unsat)
            vx(4, 1, 2, 1600),  # vsubuhs (unsat)
            vx(5, 1, 2, 206),   # vpkuwus (unsat: words <= 0xffff? wait 0x00010002 > 0xffff! use small words below)
        ]
    )
    # Use small in-range words for vpkuwus so block 2 is strictly unsaturated.
    prog = (
        GEN["nj_jit_entry"](0)
        + load_words(1, [0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff])
        + load_words(2, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
        + [branch_rel(4), vx(3, 1, 2, 832)]  # block 1: saturates
        + read_vscr(5, OFF + 0x20)           # GPR5 = 1
        + GEN["nj_jit_entry"](0)             # clear VSCR[SAT]=0 (HW QC still 1)
        + load_words(1, [0x00000010, 0x00000020, 0x00000030, 0x00000040])
        + load_words(2, [0x00000001, 0x00000002, 0x00000003, 0x00000004])
        + [
            branch_rel(4),
            vx(3, 1, 2, 832),   # vaddshs (unsat)
            vx(4, 1, 2, 1600),  # vsubuhs (unsat)
            vx(6, 1, 2, 206),   # vpkuwus (unsat)
            vx(7, 1, 2, 142),   # vpkuhus (unsat)
        ]
        + read_vscr(6, OFF + 0x30)           # GPR6 MUST be 0 (not leaked from block 1!)
        # Multi-op block: op1 saturates, op2 does NOT -> SAT must remain 1, NJ=1 preserved!
        + GEN["nj_jit_entry"](0x10000)
        + load_words(8, [0xffffffff, 0x00000000, 0x00000000, 0x00000000])
        + load_words(9, [0x00000001, 0x00000001, 0x00000001, 0x00000001])
        + [
            branch_rel(4),
            vx(10, 8, 9, 640),  # vadduws (saturates lane 0!)
            vx(11, 1, 2, 832),  # vaddshs (unsat)
        ]
        + read_vscr(7, OFF + 0x40)           # GPR7 MUST be 0x10001 (NJ=1 preserved, SAT=1)
        # Sticky SAT=1 preserved across an unsaturated block
        + [
            branch_rel(4),
            vx(11, 1, 2, 576),  # vadduhs (unsat)
        ]
        + read_vscr(8, OFF + 0x50)           # GPR8 MUST stay 0x10001
        + store_read(10, 9, OFF + 0x60)
    )
    check_parity(
        "stale-qc-and-sticky", prog, range(5, 13),
        expect={5: 1, 6: 0, 7: 0x10001, 8: 0x10001, 9: 0xffffffff},
    )


def test_qc_codegen_and_cr0():
    # Multi-op saturating block: verify MRS/AND/MSR FPSR once at entry, MRS/TBZ once
    # at exit, zero UMAXV, and CR0 preserved across arm + flush.
    prefix = (
        GEN["nj_jit_entry"](0)
        + load_words(1, [0x00010002, 0x00030004, 0x00050006, 0x00070008])
        + load_words(2, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
        + load_words(3, [0x00000010, 0x00000020, 0x00000030, 0x00000040])
        + [li(14, -5), li(15, 2), branch_rel(4)]
    )
    site = BASE_PC + 4 * len(prefix)
    body = [
        0x7DC00000 | (16 << 21) | (14 << 16) | (15 << 11) | (266 << 1) | 1,  # add. r16, r14, r15 (LT -> CR0=8)
        vx(4, 1, 2, 832),   # vaddshs
        vx(5, 1, 2, 1600),  # vsubuhs
        vx(6, 1, 3, 1544),  # vsum4ubs
        vx(7, 1, 3, 1800),  # vsum4sbs
        vx(8, 3, 2, 462),   # vpkswss
        vx(9, 3, 2, 206),   # vpkuwus
        vx(10, 3, 2, 142),  # vpkuhus
        mfcr(5),
        branch_rel(4),
    ]
    suffix = read_vscr(6, OFF + 0x20) + store_read(6, 7, OFF + 0x30) + store_read(9, 11, OFF + 0x40)
    qc_counts = []

    def check_qc(words1, words0):
        mrs_fpsr = sum(1 for w in words1 if w == 0xD53B4430)
        msr_fpsr = sum(1 for w in words1 if w == 0xD51B4430)
        umaxv_cnt = sum(1 for w in words1 if w == 0x6EB0A863)
        if mrs_fpsr < 2 or msr_fpsr != 1 or umaxv_cnt != 0:
            raise SystemExit(
                f"qc-codegen: unexpected FPSR/UMAXV counts mrs={mrs_fpsr} msr={msr_fpsr} umaxv={umaxv_cnt}"
            )
        if len(words1) >= len(words0):
            raise SystemExit(f"qc-codegen: expected QC block shorter than software ({len(words1)} vs {len(words0)})")
        qc_counts.append((len(words0), len(words1)))

    check_parity(
        "qc-codegen-and-cr0", prefix + body + suffix, list(range(5, 15)) + [16],
        dump_pc=site, no_fallback_pc=site, on_done=check_qc,
    )
    return qc_counts


def test_vmsumhm_and_rev32():
    prefix = (
        load_words(1, [0x80008000, 0x7fff8001, 0x12345678, 0xffff0001])
        + load_words(2, [0x80008000, 0x80007fff, 0x9abcde01, 0x0002ffff])
        + load_words(3, [0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00])
        + [branch_rel(4)]
    )
    site = BASE_PC + 4 * len(prefix)
    body = [
        va_op(4, 1, 2, 3, 38),  # vmsumuhm distinct
        va_op(5, 1, 2, 3, 40),  # vmsumshm distinct
        va_op(1, 1, 2, 3, 40),  # vmsumshm vD==vA
        va_op(3, 1, 2, 3, 38),  # vmsumuhm vD==vC
    ]
    suffix = (
        store_read(4, 5, OFF + 0x20)
        + store_read(5, 9, OFF + 0x30)
        + store_read(1, 13, OFF + 0x40)
        + store_read(3, 17, OFF + 0x50)
    )
    def check_rev32(words1, _words0):
        rev32_8h = sum(1 for w in words1 if (w & 0xFFFFFC00) == 0x6E600800)
        if rev32_8h != 0:
            raise SystemExit(f"vmsumhm: expected 0 REV32.8H instructions, got {rev32_8h}")

    check_parity(
        "vmsumhm-no-rev32", prefix + body + suffix, range(5, 21),
        dump_pc=site, no_fallback_pc=site, on_done=check_rev32,
    )


def test_vcmpequh_dot():
    for label, a_words, b_words, want_cr6 in (
        ("all-true", [0x12345678, 0x9abcdef0, 0x0000ffff, 0x80007fff],
         [0x12345678, 0x9abcdef0, 0x0000ffff, 0x80007fff], 8),
        ("all-false", [0x12345678, 0x9abcdef0, 0x0000ffff, 0x80007fff],
         [0x12355679, 0x9abdef01, 0x0001fffe, 0x80017ffe], 2),
        ("mixed", [0x12345678, 0x9abcdef0, 0x0000ffff, 0x80007fff],
         [0x12345679, 0x9abcdef0, 0x0001ffff, 0x80007ffe], 0),
    ):
        prefix = (
            [lis(3, 0xA5A5), ori(3, 0x5A5A), mtcrf_all(3)]
            + load_words(1, a_words)
            + load_words(2, b_words)
            + [branch_rel(4)]
        )
        site = BASE_PC + 4 * len(prefix)
        body = [vx(4, 1, 2, 1094), mfcr(5)]
        suffix = store_read(4, 6, OFF + 0x20)
        want_cr = (0xA5A55A5A & ~0xF0) | (want_cr6 << 4)
        check_parity(
            f"vcmpequh.-{label}", prefix + body + suffix, range(5, 10),
            no_fallback_pc=site, expect={5: want_cr},
        )


def test_vcmpeqfp_vrefp_explog_and_qc_preserve():
    # Verify vcmpeqfp, vrefp, vlogefp, vexptefp across NJ=0/1, SNaN/QNaN, subnormals,
    # aliases, AND verify FPSR.QC survives across vlogefp/vexptefp in the same block!
    for nj in (0, 1):
        vscr = (nj << 16)
        prefix = (
            GEN["nj_jit_entry"](vscr)
            + load_words(1, [0x00000001, 0x80000000, 0x7f801234, 0x7f000000])  # +minsub, -0, +SNaN, 2^127
            + load_words(2, [0x00000000, 0x00000000, 0x7f801234, 0x7f000000])  # +0, +0, +SNaN, 2^127
            + load_words(3, [0xc3150000, 0x3f800000, 0xff805678, 0xffc0abcd])  # -149, 1.0, -SNaN, -QNaN
            + load_words(4, [0x00000001, 0x80000001, 0x7f801234, 0x40800000])  # +minsub, -minsub, +SNaN, 4.0
            + load_words(10, [0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff])
            + load_words(11, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
            + [branch_rel(4)]
        )
        site = BASE_PC + 4 * len(prefix)
        body = [
            vx(12, 10, 11, 832),  # vaddshs saturates -> sets FPSR.QC=1!
            vx(5, 1, 2, 198),     # vcmpeqfp (distinct)
            vx(6, 0, 1, 266),     # vrefp (1/2^127 -> subnormal in NJ=0, +0 in NJ=1)
            vx(7, 0, 3, 394),     # vexptefp (exp2(-149) -> +minsub in NJ=0, +0 in NJ=1; preserves FPSR.QC!)
            vx(4, 0, 4, 458),     # vlogefp (vD==vB alias; preserves FPSR.QC!)
            branch_rel(4),
        ]
        suffix = (
            read_vscr(5, OFF + 0x20)
            + store_read(5, 6, OFF + 0x30)
            + store_read(6, 10, OFF + 0x40)
            + store_read(7, 14, OFF + 0x50)
            + store_read(4, 18, OFF + 0x60)
        )
        check_parity(
            f"vfp-lowerings-nj{nj}", prefix + body + suffix, range(5, 22),
            no_fallback_pc=site, expect={5: vscr | 1},
        )


def test_qc_across_scalar_fp_slow_tramp():
    # Mixed block: saturating/unsaturated vaddshs before scalar fadd on NaN/Inf
    # (forces ns_jit_fp_slow_tramp C call) -> FPSR.QC must survive intact!
    # lfd f1, off(r1); lfd f2, off+8(r1); fadd f3, f1, f2; stfd f3, off+16(r1)
    def lfd(fd, d, ra): return (50 << 26) | (fd << 21) | (ra << 16) | (d & 0xffff)
    def stfd(fs, d, ra): return (54 << 26) | (fs << 21) | (ra << 16) | (d & 0xffff)
    def fadd(fd, fa, fb): return (63 << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (21 << 1)
    def stw(rs, d, ra): return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xffff)
    def store_f64(hi, lo, off):
        return [lis(3, hi >> 16), ori(3, hi & 0xffff), stw(3, off, 1),
                lis(3, lo >> 16), ori(3, lo & 0xffff), stw(3, off + 4, 1)]
    for label, a_words, want_sat in (
        ("sat", [0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff], 1),
        ("unsat", [0x00010002, 0x00030004, 0x00050006, 0x00070008], 0),
    ):
        prefix = (
            GEN["nj_jit_entry"](0)
            + load_words(1, a_words)
            + load_words(2, [0x00010001, 0x00010001, 0x00010001, 0x00010001])
            + store_f64(0x7ff00000, 0x00000000, OFF + 0x80)  # +Inf
            + store_f64(0xfff00000, 0x00000000, OFF + 0x88)  # -Inf -> Inf + (-Inf) triggers slow_tramp!
            + [lfd(1, OFF + 0x80, 1), lfd(2, OFF + 0x88, 1), branch_rel(4)]
        )
        site = BASE_PC + 4 * len(prefix)
        body = [
            vx(3, 1, 2, 832),   # vaddshs (arms FPSR.QC; saturates iff label=="sat")
            fadd(3, 1, 2),      # Inf + (-Inf) -> calls ns_jit_fp_slow_tramp mid-block
            stfd(3, OFF + 0x90, 1),
            branch_rel(4),
        ]
        suffix = (
            read_vscr(5, OFF + 0x20)
            + [lwz(6, OFF + 0x90, 1), lwz(7, OFF + 0x94, 1)]
            + store_read(3, 8, OFF + 0x30)
        )
        check_parity(
            f"qc-across-fp-slow-tramp-{label}", prefix + body + suffix, range(5, 12),
            no_fallback_pc=site, expect={5: want_sat},
        )


def main():
    if not BIN.is_file():
        raise SystemExit(f"missing binary: {BIN}")
    PENDING_PARITY.clear()
    test_stale_qc_and_sticky()
    qc_counts = test_qc_codegen_and_cr0()
    test_vmsumhm_and_rev32()
    test_vcmpequh_dot()
    test_vcmpeqfp_vrefp_explog_and_qc_preserve()
    test_qc_across_scalar_fp_slow_tramp()
    flush_parity()
    sw_insns, qc_insns = qc_counts[0]
    print(
        f"ALTIVEC-SAT-QC PASS: parity=exact (stale-qc, sticky, NJ, CR0, vmsumhm-no-rev32, "
        f"vcmpequh., vcmpeqfp, vrefp, vexptefp, vlogefp, qc-across-explog, qc-across-fp-slow) "
        f"sat_block_insns {sw_insns}->{qc_insns}"
    )


if __name__ == "__main__":
    main()
