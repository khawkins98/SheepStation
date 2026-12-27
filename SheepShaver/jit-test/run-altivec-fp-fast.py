#!/usr/bin/env python3
"""Verify AltiVec FP fast path (VSCR[NJ] hoist, output-NaN cold guard, NJ-clean tracking, aliasing, and rollback)."""

import argparse
import os
from pathlib import Path
import re
import runpy
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool
BIN = ROOT / "src/Unix/SheepShaver"
GEN = runpy.run_path(str(HERE / "gen-altivec-vectors.py"))

START = 0x10004000


def load_words(reg, words):
    raw = list(bytes.fromhex("".join(f"{w:08x}" for w in words)))
    return GEN["load_bytes"](reg, raw)


def prepare_prog(binary, prefs):
    def _prepare(req):
        words, route, extra_env = req
        env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        env.update(
            NS_USE_JIT="0",
            NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
            NS_TEST_DUMP="1",
        )
        if route != "interp":
            env["NS_TEST_JIT"] = "1"
        if extra_env:
            env.update(extra_env)
        return [str(binary), "--config", str(prefs)], env
    return _prepare


def score_prog(req, _env, proc, exc):
    _, route, _ = req
    if exc is not None:
        raise RuntimeError(f"run failed route={route} exc={exc}")
    log = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    return log


def parse_regdump(log):
    m = re.search(r"REGDUMP: (.*)", log)
    assert m, log
    return dict(tok.split("=", 1) for tok in m.group(1).split())


def extract_arm64_words(log, pc_hex):
    m = re.search(rf"\[JIT-DUMP-ARM64\] ppc={pc_hex}\.\.[^\n]*\n((?:  \+[^\n]*\n)+)", log)
    if not m:
        return []
    return [int(w, 16) for w in re.sub(r"\+[0-9a-f]+:", "", m.group(1)).split()]


def check_parity(r_interp, r_jit, label):
    for k in ("CR", *[f"GPR{i}" for i in range(32)], *[f"VR{i}" for i in range(32)]):
        if r_interp[k] != r_jit[k]:
            raise AssertionError(f"{label} mismatch {k}: interp={r_interp[k]} jit={r_jit[k]}")


def enc_vx(vd, va, vb, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    with tempfile.TemporaryDirectory(prefix="ss-vfp-fast-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        reqs = []
        deferred_checks = []

        def q(words, *, route="jit", extra_env=None):
            idx = len(reqs)
            reqs.append((words, route, extra_env))
            return idx

        # 1. Mixed finite + denormal + NaN + +/-0 + +/-Inf across all 8 fast-path ops,
        #    covering both NJ=0 and NJ=1, non-mutation of cached denormal inputs,
        #    NJ-clean chained ops, and aliasing partitions (vD==vA, vD==vB, vD==vC).
        denorm_in = (0x00000001, 0x80000001, 0x007fffff, 0x807fffff)
        small_mul = (0x3e800000, 0x3e800000, 0x3f800000, 0xbf800000)  # 0.25, 0.25, 1.0, -1.0
        zero_mix  = (0x00000000, 0x80000000, 0x3f800000, 0xbf800000)
        nan_a     = (0x7f80a111, 0x3f800000, 0x7f800000, 0x00800000)  # SNaN, 1.0, +Inf, FLT_MIN
        nan_b     = (0x7fc0b222, 0xff80b333, 0x7f800000, 0x80000001)  # QNaN, -SNaN, +Inf, -denorm
        nan_c     = (0xffc0c333, 0x7fc0c444, 0x00000000, 0x3e800000)  # -QNaN, QNaN, +0 (Inf*0!), 0.25

        for nj in (0, 1):
            vscr = (nj << 16) | 1
            prefix = GEN["nj_jit_entry"](vscr) + [
                *load_words(1, denorm_in),
                *load_words(2, small_mul),
                *load_words(3, zero_mix),
                *load_words(4, nan_a),
                *load_words(5, nan_b),
                *load_words(6, nan_c),
                *load_words(7, (0x00800000, 0x80800000, 0x40000000, 0x40800000)),
                GEN["branch_rel"](4),  # start fresh compiled block with VRs live from RSTATE
            ]
            site = START + 4 * len(prefix)
            body = [
                # Lazy CR0 active across VFP ops (TBNZ/CBZ must preserve NZCV!)
                0x38A00003,                        # li r5, 3
                0x7CE52A15,                        # add. r7, r5, r5 (CR0 = GT)
                # Denormal inputs -> vmaddfp / vnmsubfp (must NOT mutate cached v1!)
                enc_va(8, 1, 3, 2, 46),            # vmaddfp  v8, v1, v3, v2
                enc_va(9, 1, 3, 2, 47),            # vnmsubfp v9, v1, v3, v2
                # Verify raw bits of cached v1 are STILL untouched denormals via integer op!
                enc_vx(10, 1, 1, 1156),            # vor v10, v1, v1
                # Chained NJ-clean ops (v8, v9 already NJ-clean!) + vcmpgtfp/vcmpgefp
                enc_va(11, 8, 9, 8, 46),           # vmaddfp v11, v8, v9, v8 (all inputs NJ-clean)
                enc_vx(12, 11, 8, 710),            # vcmpgtfp v12, v11, v8 (both NJ-clean -> 0 TBNZ!)
                enc_vx(13, 8, 9, 454),             # vcmpgefp v13, v8, v9
                # Denormal output underflow (FLT_MIN * 0.25)
                enc_va(14, 7, 3, 2, 46),           # vmaddfp v14, v7, v3, v2
                enc_va(15, 7, 3, 2, 47),           # vnmsubfp v15, v7, v3, v2
                # Mixed NaN + Inf*0 invalid + denormal lane in ONE vector, with ALL aliases
                enc_va(16, 4, 5, 6, 46),           # vmaddfp disjoint
                enc_va(17, 4, 5, 6, 47),           # vnmsubfp disjoint
                enc_vx(18, 4, 5, 10),              # vaddfp disjoint (NaN A->B + denormal)
                enc_vx(19, 4, 5, 74),              # vsubfp disjoint (Inf-Inf + NaN + denormal)
                enc_vx(20, 4, 5, 1034),            # vmaxfp (NaN A->B + denormal)
                enc_vx(21, 4, 5, 1098),            # vminfp (NaN A->B + denormal)
                enc_vx(22, 3, 2, 1034),            # vmaxfp (+0 vs -0)
                enc_vx(23, 3, 2, 1098),            # vminfp (+0 vs -0)
                enc_vx(24, 1, 0, 330),             # vrsqrtefp on denormal input
                # Aliased writes: vD == vA, vD == vB, vD == vC on NaN+denormal inputs
                enc_vx(25, 4, 4, 1156),            # v25 = v4
                enc_vx(26, 5, 5, 1156),            # v26 = v5
                enc_vx(27, 6, 6, 1156),            # v27 = v6
                enc_va(25, 25, 26, 27, 47),        # vnmsubfp vD==vA alias
                enc_va(26, 4, 26, 27, 47),         # vnmsubfp vD==vB alias
                enc_va(27, 4, 5, 27, 46),          # vmaddfp  vD==vC alias
                enc_vx(28, 4, 4, 1156),            # v28 = v4
                enc_vx(28, 28, 5, 10),             # vaddfp vD==vA alias
                enc_vx(29, 5, 5, 1156),            # v29 = v5
                enc_vx(29, 4, 29, 74),             # vsubfp vD==vB alias
            ]
            prog = prefix + body
            j_i = q(prog, route="interp")
            j_f = q(prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_DUMP_ARM64": f"{site:08x}"})
            j_s = q(prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_FAST": "0", "NS_JIT_DUMP_ARM64": f"{site:08x}"})

            def _check_sec1(nj=nj, j_i=j_i, j_f=j_f, j_s=j_s):
                r_interp = parse_regdump(logs[j_i])
                log_fast = logs[j_f]
                log_slow = logs[j_s]
                assert "[JIT-VFP-FAST] enabled=1" in log_fast, log_fast
                assert "[JIT-VFP-FAST] enabled=0" in log_slow, log_slow
                check_parity(r_interp, parse_regdump(log_fast), f"matrix-nj{nj}-fast")
                check_parity(r_interp, parse_regdump(log_slow), f"matrix-nj{nj}-rollback")

                # Verify non-mutation of cached denormal v1 explicitly (v10 == v1 == denorm_in)
                want_v1 = "".join(f"{w:08x}" for w in denorm_in)
                got_v10 = parse_regdump(log_fast)["VR10"].lower()
                if got_v10 != want_v1:
                    raise AssertionError(f"NJ={nj} mutated cached denormal input: VR10={got_v10} want={want_v1}")

            deferred_checks.append(_check_sec1)

        # 2. Hot-path instruction density check on a pure Fractal-like inner loop (12x vmaddfp/vnmsubfp/vcmpgtfp)
        loop_setup = GEN["nj_jit_entry"](1) + [
            *load_words(1, (0x3f800000,) * 4),
            *load_words(2, (0x40000000,) * 4),
            *load_words(3, (0x40400000,) * 4),
            *load_words(4, (0x40800000,) * 4),
            GEN["branch_rel"](4),
        ]
        loop_site = START + 4 * len(loop_setup)
        loop_body = [
            enc_va(5, 1, 2, 1, 46),
            enc_va(6, 2, 5, 2, 47),
            enc_va(7, 1, 3, 2, 46),
            enc_vx(8, 7, 7, 10),
            enc_va(9, 6, 3, 6, 46),
            enc_va(10, 8, 9, 8, 46),
            enc_vx(11, 10, 4, 710),
        ]
        loop_prog = loop_setup + loop_body
        i_li = q(loop_prog, route="interp")
        i_fast = q(loop_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_DUMP_ARM64": f"{loop_site:08x}"})
        i_slow = q(loop_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_FAST": "0", "NS_JIT_DUMP_ARM64": f"{loop_site:08x}"})

        def hot_len(ws):
            ret_idxs = [idx for idx, w in enumerate(ws) if w == 0xD65F03C0]
            return (ret_idxs[0] + 1) if ret_idxs else len(ws)

        metrics = {}

        def _check_sec2():
            r_li = parse_regdump(logs[i_li])
            l_fast = logs[i_fast]
            l_slow = logs[i_slow]
            check_parity(r_li, parse_regdump(l_fast), "fractal-loop-fast")
            check_parity(r_li, parse_regdump(l_slow), "fractal-loop-slow")

            fast_words = extract_arm64_words(l_fast, f"{loop_site:08x}")
            slow_words = extract_arm64_words(l_slow, f"{loop_site:08x}")
            hot_fast = hot_len(fast_words)
            hot_slow = hot_len(slow_words)
            vscr_ldrs_fast = sum(1 for w in fast_words[:hot_fast] if (w & 0xFFFFFFE0) == (0xB9400000 | ((1304 // 4) << 10) | (20 << 5)))
            vscr_ldrs_slow = sum(1 for w in slow_words[:hot_slow] if (w & 0xFFFFFFE0) == (0xB9400000 | ((1304 // 4) << 10) | (20 << 5)))
            if not (vscr_ldrs_fast == 1 and vscr_ldrs_slow == len(loop_body) and hot_fast * 2 < hot_slow):
                raise AssertionError(
                    f"fast path density regression: hot_fast={hot_fast} hot_slow={hot_slow} "
                    f"vscr_ldrs_fast={vscr_ldrs_fast} vscr_ldrs_slow={vscr_ldrs_slow}"
                )
            metrics.update(hot_fast=hot_fast, hot_slow=hot_slow,
                           vscr_ldrs_fast=vscr_ldrs_fast, vscr_ldrs_slow=vscr_ldrs_slow,
                           fast_words=fast_words, r_li=r_li, l_fast=l_fast)

        deferred_checks.append(_check_sec2)

        # 3. Reused compiled PC across mtvscr flips (NJ=0 -> NJ=1 -> NJ=0)
        #    Subroutine at 0x10004004 runs vmaddfp + vnmsubfp + blr.
        sub_prog = [
            GEN["branch_rel"](16),         # skip subroutine (3 words)
            enc_va(5, 1, 3, 2, 46),        # vmaddfp v5, v1, v3, v2
            enc_va(6, 1, 3, 2, 47),        # vnmsubfp v6, v1, v3, v2
            0x4E800020,                    # blr
            0x7D4802A6,                    # mflr r10 (save harness LR)
            *load_words(1, denorm_in),
            *load_words(2, (0x3f800000,) * 4),  # 1.0: denorm*1.0 stays denorm in NJ=0, flushes to 0 in NJ=1
            *load_words(3, (0x00000000,) * 4),
        ]
        off = GEN["OFF"] + 0x40
        for idx, (vscr, reg) in enumerate(((1, 14), (0x10001, 16), (1, 18))):
            sub_prog += GEN["set_vscr"](vscr)
            sub_prog += [
                GEN["branch_rel"](4 * (1 - len(sub_prog))) | 1,  # bl 0x10004004
                GEN["li"](3, off),
                GEN["stvx"](5, 1, 3),
                GEN["lwz"](reg, off, 1),
                GEN["stvx"](6, 1, 3),
                GEN["lwz"](reg + 1, off, 1),
            ]
        sub_prog += [0x7D4803A6]           # mtlr r10
        i_si = q(sub_prog, route="interp")
        i_sf = q(sub_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1"})

        def _check_sec3():
            r_si = parse_regdump(logs[i_si])
            r_sf = parse_regdump(logs[i_sf])
            check_parity(r_si, r_sf, "reused-pc-mtvscr-flip")
            if r_sf["GPR14"] == r_sf["GPR16"] or r_sf["GPR14"] != r_sf["GPR18"]:
                raise AssertionError(f"reused-pc-mtvscr-flip control weak: r14={r_sf['GPR14']} r16={r_sf['GPR16']} r18={r_sf['GPR18']}")

        deferred_checks.append(_check_sec3)

        # 4. GO #4 hot-insn shrink & exact rollback (NS_JIT_ALTIVEC_FP_SPEC=1 vs 0)
        #    on the 7-op Fractal-like chain above.
        i_spec0 = q(loop_prog, route="jit",
                    extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_ALTIVEC_FP_SPEC": "0",
                               "NS_JIT_DUMP_ARM64": f"{loop_site:08x}"})

        def _check_sec4():
            l_fast = metrics["l_fast"]
            r_li = metrics["r_li"]
            fast_words = metrics["fast_words"]
            hot_fast = metrics["hot_fast"]
            l_spec0 = logs[i_spec0]
            assert "[JIT-VFP-SPEC] enabled=1" in l_fast, l_fast
            assert "[JIT-VFP-SPEC] enabled=0" in l_spec0, l_spec0
            check_parity(r_li, parse_regdump(l_spec0), "fractal-loop-spec0")
            spec0_words = extract_arm64_words(l_spec0, f"{loop_site:08x}")
            hot_spec0 = hot_len(spec0_words)
            tbnz_spec1 = sum(1 for w in fast_words[:hot_fast] if (w & 0xFFF8001F) == 0x3780000F)
            tbnz_spec0 = sum(1 for w in spec0_words[:hot_spec0] if (w & 0xFFF8001F) == 0x3780000F)
            fmov_spec1 = sum(1 for w in fast_words[:hot_fast] if (w & 0xFFFFFFE0) == 0x1E260080)
            fmov_spec0 = sum(1 for w in spec0_words[:hot_spec0] if (w & 0xFFFFFFE0) == 0x1E260080)
            if not (hot_fast < hot_spec0 and tbnz_spec1 == 1 and tbnz_spec0 >= 6 and
                    fmov_spec1 == 1 and fmov_spec0 == 6):
                raise AssertionError(
                    f"GO #4 spec density regression: hot_spec1={hot_fast} hot_spec0={hot_spec0} "
                    f"tbnz=({tbnz_spec1},{tbnz_spec0}) fmov=({fmov_spec1},{fmov_spec0})"
                )
            metrics["hot_spec0"] = hot_spec0

        deferred_checks.append(_check_sec4)

        # 5. Straight-line vmaddfp; mtvscr (NJ flip); vmaddfp (both 0->1 and 1->0).
        for nj_before, nj_after in ((0, 1), (1, 0)):
            sl_flip = GEN["nj_jit_entry"]((nj_before << 16) | 1) + [
                *load_words(1, denorm_in),
                *load_words(2, (0x3f800000,) * 4),
                *load_words(3, (0x00000000,) * 4),
                *load_words(4, (0, 0, 0, (nj_after << 16) | 1)),
                GEN["branch_rel"](4),
                enc_va(5, 1, 3, 2, 46),            # vmaddfp before NJ flip
                enc_va(6, 5, 3, 2, 46),            # 2nd vmaddfp (>=2 VFP ops -> specialized)
                GEN["mtvscr"](4),                  # flip VSCR[NJ] inline!
                enc_va(7, 1, 3, 2, 46),            # vmaddfp after NJ flip
                enc_va(8, 7, 3, 2, 46),            # 2nd vmaddfp after NJ flip
            ]
            j_fi = q(sl_flip, route="interp")
            j_f1 = q(sl_flip, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1"})
            j_f0 = q(sl_flip, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0"})

            def _check_sec5(nj_before=nj_before, nj_after=nj_after, j_fi=j_fi, j_f1=j_f1, j_f0=j_f0):
                r_fi = parse_regdump(logs[j_fi])
                r_f1 = parse_regdump(logs[j_f1])
                r_f0 = parse_regdump(logs[j_f0])
                check_parity(r_fi, r_f1, f"straightline-mtvscr-{nj_before}to{nj_after}-spec1")
                check_parity(r_fi, r_f0, f"straightline-mtvscr-{nj_before}to{nj_after}-spec0")
                if r_f1["VR5"] == r_f1["VR7"]:
                    raise AssertionError(f"straightline-mtvscr-{nj_before}to{nj_after}: NJ flip had no effect")

            deferred_checks.append(_check_sec5)

        # 6. vaddubs (SAT); mtvscr/mfvscr mixed with specialized VFP ops (Ptolemy vmx-chain-jit.c).
        sat_mix = GEN["nj_jit_entry"](0) + [
            *load_words(1, (0xF0F0F0F0,) * 4),
            *load_words(2, (0x30303030,) * 4),     # vaddubs saturates -> SAT=1
            *load_words(3, (0x3f800000,) * 4),
            *load_words(4, (0x40000000,) * 4),
            *load_words(5, (0x7f80a111, 0x3f800000, 0x7f800000, 0x3f800000)), # NaN triggers replay!
            *load_words(6, (0, 0, 0, 0)),          # clears SAT=0
            GEN["branch_rel"](4),
            enc_vx(7, 1, 2, 512),                  # vaddubs v7, v1, v2 (sets FPSR.QC / SAT=1)
            enc_va(8, 3, 4, 3, 46),                # vmaddfp (specialized)
            enc_va(9, 5, 8, 4, 47),                # vnmsubfp (NaN -> cold_replay MUST preserve FPSR.QC!)
            GEN["mfvscr"](10),                     # observe SAT=1
            GEN["mtvscr"](6),                      # clear SAT=0
            enc_vx(11, 6, 6, 512),                 # non-saturating vaddubs
            enc_va(12, 3, 4, 3, 46),               # vmaddfp
            enc_va(13, 12, 4, 3, 46),              # vmaddfp
            GEN["mfvscr"](14),                     # observe SAT=0
        ]
        i_smi = q(sat_mix, route="interp")
        i_sm1 = q(sat_mix, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1"})
        i_sm0 = q(sat_mix, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0"})

        def _check_sec6():
            r_smi = parse_regdump(logs[i_smi])
            r_sm1 = parse_regdump(logs[i_sm1])
            r_sm0 = parse_regdump(logs[i_sm0])
            check_parity(r_smi, r_sm1, "vaddubs-sat-mtvscr-mfvscr-spec1")
            check_parity(r_smi, r_sm0, "vaddubs-sat-mtvscr-mfvscr-spec0")
            if int(r_sm1["VR10"], 16) != 1 or int(r_sm1["VR14"], 16) != 0:
                raise AssertionError(f"SAT/mfvscr mismatch: VR10={r_sm1['VR10']} VR14={r_sm1['VR14']}")

        deferred_checks.append(_check_sec6)

        # 7. Chained FFT-butterfly loop (lvx lvx vmaddfp vnmsubfp vperm stvx bdnz) across NJ=0/1,
        #    with finite vectors in iters 0..1 and denormal+NaN in iters 2..3 (cannot replay past stvx!).
        def enc_mtctr(r):
            return 0x7C0903A6 | (r << 21)
        def enc_bdnz(delta_bytes):
            return 0x42000000 | (delta_bytes & 0xFFFC)

        fft_in_a = [
            (0x3f800000, 0x40000000, 0x40400000, 0x40800000),  # iter 0: finite
            (0xbf800000, 0x3f000000, 0x40200000, 0xc0000000),  # iter 1: finite
            (0x7f80a111, 0x00000001, 0x7f800000, 0x80000001),  # iter 2: SNaN + denorm + Inf!
            (0x007fffff, 0x7fc0b222, 0x00000000, 0x3e800000),  # iter 3: denorm + QNaN!
        ]
        fft_in_b = [
            (0x3f000000, 0xbf000000, 0x3e800000, 0xbe800000),
            (0x40000000, 0xc0000000, 0x3f800000, 0xbf800000),
            (0x7fc0c333, 0x3f800000, 0x00000000, 0x3f800000),  # Inf*0 invalid + QNaN
            (0x3f800000, 0xff80d444, 0x40000000, 0x00000001),
        ]
        # Permute control: interleave word 0,1 of vA and word 2,3 of vB
        perm_ctrl = (0x00010203, 0x04050607, 0x18191a1b, 0x1c1d1e1f)
        base_a = GEN["OFF"] + 0x100
        base_b = GEN["OFF"] + 0x140
        base_out = GEN["OFF"] + 0x180
        for nj in (0, 1):
            fft_prog = GEN["nj_jit_entry"]((nj << 16) | 1) + [
                *load_words(3, (0x3f400000, 0xbf400000, 0x3f000000, 0x3f800000)),  # twiddle
                *load_words(8, perm_ctrl),
            ]
            for idx in range(4):
                fft_prog += [*load_words(10, fft_in_a[idx]), GEN["li"](9, base_a + idx * 16), GEN["stvx"](10, 1, 9)]
                fft_prog += [*load_words(10, fft_in_b[idx]), GEN["li"](9, base_b + idx * 16), GEN["stvx"](10, 1, 9)]
            fft_prog += [
                GEN["addi"](14, 1, base_a),
                GEN["addi"](15, 1, base_b),
                GEN["addi"](16, 1, base_out),
                GEN["li"](17, 4),
                enc_mtctr(17),
                GEN["branch_rel"](4),              # fresh block at FFT loop header
            ]
            fft_loop = [
                GEN["lvx"](1, 0, 14),              # lvx v1, 0, r14
                GEN["lvx"](2, 0, 15),              # lvx v2, 0, r15
                enc_va(5, 1, 2, 3, 46),            # vmaddfp  v5, v1, v3, v2
                enc_va(6, 1, 2, 3, 47),            # vnmsubfp v6, v1, v3, v2
                enc_va(7, 5, 6, 8, 43),            # vperm    v7, v5, v6, v8 (sink before stvx!)
                GEN["stvx"](7, 0, 16),             # stvx v7, 0, r16
                GEN["addi"](14, 14, 16),
                GEN["addi"](15, 15, 16),
                GEN["addi"](16, 16, 16),
            ]
            fft_loop.append(enc_bdnz(-4 * len(fft_loop)))
            fft_prog += fft_loop
            # Read all 4 stored output vectors into v20..v23 so REGDUMP checks every byte!
            for idx in range(4):
                fft_prog += [GEN["li"](9, base_out + idx * 16), GEN["lvx"](20 + idx, 1, 9)]
            j_fi = q(fft_prog, route="interp")
            j_f1 = q(fft_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1"})
            j_f0 = q(fft_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0"})

            def _check_sec7(nj=nj, j_fi=j_fi, j_f1=j_f1, j_f0=j_f0):
                r_fi = parse_regdump(logs[j_fi])
                r_f1 = parse_regdump(logs[j_f1])
                r_f0 = parse_regdump(logs[j_f0])
                check_parity(r_fi, r_f1, f"fft-butterfly-nj{nj}-spec1")
                check_parity(r_fi, r_f0, f"fft-butterfly-nj{nj}-spec0")

            deferred_checks.append(_check_sec7)

        # 8. xenia-canary (3906ff11ef / 84b05bd20a) NaN-payload-order + non-propagating sinks
        #    (vcmpgtfp, vcmpgefp, vcmpeqfp, vsel, vctsxs, vctuxs) + vector/scalar FPCR isolation.
        xnan_a = (0x7f811111, 0x3f800000, 0x3f800000, 0x7f800000)  # SNaN_A, 1.0, 1.0, +Inf
        xnan_b = (0x7fc22222, 0xff822222, 0x3f800000, 0x3f800000)  # QNaN_B, -SNaN_B, 1.0, 1.0
        xnan_c = (0xff833333, 0x7fc33333, 0x7f833333, 0x00000000)  # -SNaN_C, QNaN_C, SNaN_C, +0 (Inf*0!)
        def mtfsfi(field, nibble):
            return 0xFC00010C | (field << 23) | (nibble << 12)
        for rn in (0, 1, 2, 3):
            xenia_prog = GEN["nj_jit_entry"](1) + [
                mtfsfi(7, rn),                     # set scalar FPSCR.RN (0..3)
                *load_words(1, xnan_a),
                *load_words(2, xnan_b),
                *load_words(3, xnan_c),
                *load_words(4, (0x3f800000, 0x40400000, 0xc0000000, 0x3eaaaaab)),
                *load_words(5, (0xFFFFFFFF, 0x00000000, 0xFFFFFFFF, 0x00000000)),  # vsel mask
                *load_words(6, xnan_a),            # mutable alias copy
                *load_words(7, xnan_b),            # mutable alias copy
                GEN["branch_rel"](4),
                # Chained NaN-order tests with aliased overwrites (vD==vA, vD==vB) before every sink!
                enc_va(6, 6, 7, 3, 46),            # vmaddfp vD==vA: A->B->C order
                enc_va(7, 1, 7, 3, 47),            # vnmsubfp vD==vB: A->B->C + Inf*0 -> +0x7fc00000
                enc_vx(8, 6, 7, 10),               # vaddfp
                enc_vx(9, 1, 2, 74),               # vsubfp
                enc_vx(10, 1, 2, 1034),            # vmaxfp
                enc_vx(11, 2, 3, 1098),            # vminfp
                # Non-propagating NaN sinks MUST trigger flush BEFORE consuming v6..v11!
                enc_vx(12, 6, 4, 710),             # vcmpgtfp
                enc_vx(13, 7, 4, 454),             # vcmpgefp
                enc_vx(14, 8, 8, 198),             # vcmpeqfp
                enc_va(15, 6, 7, 5, 42),           # vsel
                enc_vx(16, 0, 6, 970),             # vctsxs (UIMM=0)
                enc_vx(17, 0, 7, 906),             # vctuxs (UIMM=0)
                # Second VFP segment after sinks (tests multi-segment & FPCR isolation)
                enc_va(18, 4, 4, 4, 46),           # vmaddfp on finite 1/3 lane
                enc_vx(19, 18, 4, 10),             # vaddfp
            ]
            j_xi = q(xenia_prog, route="interp")
            j_x1 = q(xenia_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1"})
            j_x0 = q(xenia_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0"})

            def _check_sec8(rn=rn, j_xi=j_xi, j_x1=j_x1, j_x0=j_x0):
                r_xi = parse_regdump(logs[j_xi])
                r_x1 = parse_regdump(logs[j_x1])
                r_x0 = parse_regdump(logs[j_x0])
                check_parity(r_xi, r_x1, f"xenia-nan-sinks-rn{rn}-spec1")
                check_parity(r_xi, r_x0, f"xenia-nan-sinks-rn{rn}-spec0")

            deferred_checks.append(_check_sec8)

        # 9. Mandelbrot-style self-loop (bdnz) with in-place aliased accumulators (vD==vB)
        #    where lane 0 overflows to Inf-Inf=NaN on iter >= 4 (tests self-loop iter>=1
        #    spare-VR snapshotting without reloading stale iter-0 RSTATE!).
        mandel_setup = GEN["nj_jit_entry"](1) + [
            *load_words(1, (0x40400000, 0x3e800000, 0x7f80a111, 0xbf000000)),  # zr: 3.0, 0.25, SNaN, -0.5
            *load_words(2, (0x40000000, 0x3e000000, 0x3f800000, 0x3e800000)),  # zi: 2.0, 0.125, 1.0, 0.25
            *load_words(3, (0x3f800000, 0x3e800000, 0x3f000000, 0xbe800000)),  # cr
            *load_words(4, (0x3f000000, 0x3e000000, 0x3f000000, 0x3e000000)),  # ci
            *load_words(5, (0x40800000,) * 4),                                 # 4.0 threshold
            *load_words(6, (0x00000000,) * 4),                                 # iter count
            GEN["li"](17, 10),
            enc_mtctr(17),
            GEN["branch_rel"](4),
        ]
        mandel_site = START + 4 * len(mandel_setup)
        mandel_loop = [
            enc_va(7, 1, 3, 1, 46),            # v7 = zr*zr + cr
            enc_va(7, 2, 7, 2, 47),            # v7 = -(zi*zi - v7) = zr*zr - zi*zi + cr (vD==vB!)
            enc_va(8, 1, 4, 2, 46),            # v8 = zr*zi + ci
            enc_vx(2, 8, 8, 10),               # zi = v8 + v8 (overwrites live-in v2!)
            enc_vx(1, 7, 7, 1156),             # vor zr, v7, v7 (flushes segment!)
            enc_va(9, 1, 4, 1, 46),            # v9 = zr*zr + ci
            enc_va(9, 2, 9, 2, 46),            # v9 = zi*zi + v9 (vD==vB accumulator!)
            enc_vx(10, 5, 9, 710),             # vcmpgtfp v10, 4.0, mag2 (sink!)
            enc_vx(6, 6, 10, 1152),            # vsubuwm iter, iter, mask (iter += escaped?0:1)
        ]
        mandel_loop.append(enc_bdnz(-4 * len(mandel_loop)))
        mandel_prog = mandel_setup + mandel_loop
        i_mi = q(mandel_prog, route="interp")
        i_m1 = q(mandel_prog, route="jit",
                 extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1", "NS_JIT_DUMP_ARM64": f"{mandel_site:08x}"})
        i_m0 = q(mandel_prog, route="jit",
                 extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0", "NS_JIT_DUMP_ARM64": f"{mandel_site:08x}"})

        def _check_sec9():
            r_mi = parse_regdump(logs[i_mi])
            l_m1 = logs[i_m1]
            l_m0 = logs[i_m0]
            check_parity(r_mi, parse_regdump(l_m1), "mandel-self-loop-spec1")
            check_parity(r_mi, parse_regdump(l_m0), "mandel-self-loop-spec0")
            mw1 = extract_arm64_words(l_m1, f"{mandel_site:08x}")
            mw0 = extract_arm64_words(l_m0, f"{mandel_site:08x}")
            mh1, mh0 = hot_len(mw1), hot_len(mw0)
            mtbnz1 = sum(1 for w in mw1[:mh1] if (w & 0xFFF8001F) == 0x3780000F)
            mtbnz0 = sum(1 for w in mw0[:mh0] if (w & 0xFFF8001F) == 0x3780000F)
            if not (mh1 < mh0 and mtbnz1 == 1 and mtbnz0 >= 5):
                raise AssertionError(f"mandel-self-loop shrink failed: mh1={mh1} mh0={mh0} tbnz=({mtbnz1},{mtbnz0})")
            metrics.update(mh0=mh0, mh1=mh1)

        deferred_checks.append(_check_sec9)

        # 10. Compile-under-NJ==1 regression test (iTunes 2.0.4 Velocity Engine MP3
        #     encoder runs with VSCR[NJ]=1): verify compile-time VSCR[NJ] gate emits
        #     Wave 1's native fast path directly (0 cold_nj1 deopts, 0 entry TBNZ
        #     bailouts, bit-exact NJ==1 denormal flushing over 100 iterations).
        nj1_setup = GEN["nj_jit_entry"](0x00010000) + [
            *load_words(1, (0x00400000, 0x80400000, 0x3f800000, 0xbf800000)),
            *load_words(2, (0x3e800000, 0x3e800000, 0x3f000000, 0x3e800000)),
            *load_words(3, (0x00000001, 0x80000001, 0x00400000, 0x3e800000)),
            *load_words(4, (0x00000000, 0x00000000, 0x00000000, 0x00000000)),
            GEN["li"](17, 100),
            enc_mtctr(17),
            GEN["branch_rel"](4),
        ]
        nj1_site = START + 4 * len(nj1_setup)
        nj1_loop = [
            enc_va(5, 1, 2, 3, 46),            # vmaddfp  v5, v1, v2, v3
            enc_va(6, 5, 2, 1, 47),            # vnmsubfp v6, v5, v2, v1
            enc_vx(4, 4, 6, 10),               # vaddfp   v4, v4, v6
            enc_vx(4, 4, 5, 74),               # vsubfp   v4, v4, v5
        ]
        nj1_loop.append(enc_bdnz(-4 * len(nj1_loop)))
        nj1_prog = nj1_setup + nj1_loop
        i_nj1_i = q(nj1_prog, route="interp")
        i_nj1_1 = q(nj1_prog, route="jit",
                    extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1",
                               "NS_JIT_DUMP_ARM64": f"{nj1_site:08x}"})

        def _check_sec10():
            r_nj1_i = parse_regdump(logs[i_nj1_i])
            l_nj1_1 = logs[i_nj1_1]
            check_parity(r_nj1_i, parse_regdump(l_nj1_1), "compile-under-nj1-loop")
            if "[JIT-VFP-SPEC] nj1_deopt" in l_nj1_1:
                raise AssertionError(f"compile-under-nj1-loop unexpectedly deopted:\n{l_nj1_1}")
            nj1_words = extract_arm64_words(l_nj1_1, f"{nj1_site:08x}")
            if not nj1_words:
                raise AssertionError(f"compile-under-nj1-loop missing ARM64 dump at {nj1_site:08x}")
            nj1_entry_tbnz = sum(1 for w in nj1_words[:hot_len(nj1_words)] if (w & 0xFFF8001F) == 0x3780000F)
            if nj1_entry_tbnz < 2:
                raise AssertionError(f"compile-under-nj1-loop unexpectedly specialized (tbnz={nj1_entry_tbnz})")

        deferred_checks.append(_check_sec10)

        # 11. Compile-under-NJ==0, then call 100x under NJ==1, then 10x under NJ==0:
        #     verify 1-shot runtime deopt (exactly 1 nj1_deopt at sub_site, native
        #     recompilation for calls 2..100, and exact bit parity across all phases).
        def enc_mflr(rt):
            return 0x7C0802A6 | (rt << 21)
        def enc_mtlr(rs):
            return 0x7C0803A6 | (rs << 21)
        def enc_bl(byte_off):
            return 0x48000001 | (byte_off & 0x03FFFFFC)
        BLR = 0x4E800020
        deopt_prefix = [enc_mflr(29)] + GEN["nj_jit_entry"](0) + [
            *load_words(1, (0x00400000, 0x80400000, 0x3f800000, 0xbf800000)),
            *load_words(2, (0x3e800000, 0x3f000000, 0x3f000000, 0x3e800000)),
            *load_words(3, (0x3f000000, 0xbf000000, 0x00000000, 0x00400000)),
            *load_words(15, (0x00000000, 0x00000000, 0x00000000, 0x00010000)),
            *load_words(16, (0x00000000, 0x00000000, 0x00000000, 0x00000000)),
            *load_words(20, (0x00000000, 0x00000000, 0x00000000, 0x00000000)),
            *load_words(21, (0x00000000, 0x00000000, 0x00000000, 0x00000000)),
        ]
        # Layout of caller phases (exact word counts so bl offsets target sub_site):
        #   Phase 1 (NJ=0, 2x):   li, mtctr, bl, vaddfp, bdnz        (5 words)
        #   Flip NJ=1 + Phase 2:  mtvscr, li, mtctr, bl, vaddfp, bdnz (6 words)
        #   Flip NJ=0 + Phase 3:  mtvscr, li, mtctr, bl, vaddfp, bdnz (6 words)
        #   Epilogue:             mtlr, blr                           (2 words)
        # Total caller tail = 19 words; sub_site starts immediately after!
        sub_idx = len(deopt_prefix) + 19
        sub_site = START + 4 * sub_idx
        p1_bl_idx = len(deopt_prefix) + 2
        p2_bl_idx = len(deopt_prefix) + 8
        p3_bl_idx = len(deopt_prefix) + 14
        deopt_prog = deopt_prefix + [
            # Phase 1: NJ==0 (2 calls) -> compiles sub_site with NJ==0 specialization
            GEN["li"](18, 2),
            enc_mtctr(18),
            enc_bl(4 * (sub_idx - p1_bl_idx)),
            enc_vx(21, 21, 8, 10),
            enc_bdnz(-8),
            # Phase 2: flip to NJ==1 (100 calls) -> 1-shot deopt on call #1, native on #2..#100
            enc_vx(0, 0, 15, 1604),
            GEN["li"](18, 100),
            enc_mtctr(18),
            enc_bl(4 * (sub_idx - p2_bl_idx)),
            enc_vx(20, 20, 8, 10),
            enc_bdnz(-8),
            # Phase 3: flip back to NJ==0 (10 calls) -> native NJ==0/1 fast path still exact
            enc_vx(0, 0, 16, 1604),
            GEN["li"](18, 10),
            enc_mtctr(18),
            enc_bl(4 * (sub_idx - p3_bl_idx)),
            enc_vx(21, 21, 8, 10),
            enc_bdnz(-8),
            # Return to test harness sentinel
            enc_mtlr(29),
            BLR,
            # sub_site: 4 chained VFP ops + blr
            enc_va(8, 1, 2, 3, 46),
            enc_va(9, 8, 2, 1, 47),
            enc_vx(8, 8, 9, 10),
            enc_vx(8, 8, 3, 74),
            BLR,
        ]
        i_dp_i = q(deopt_prog, route="interp")
        i_dp_1 = q(deopt_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1"})
        i_dp_0 = q(deopt_prog, route="jit", extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "0"})
        i_dp_sh = q(deopt_prog, route="jit",
                    extra_env={"NS_JIT_ALTIVEC_FP_SPEC": "1",
                               "NS_JIT_CONTENT_REUSE": "shadow"})

        jobs = conformance_pool.resolve_jobs()
        home_pool = conformance_pool.WorkerHomePool(Path(d) / "homes", jobs)
        logs = [
            outcome
            for _, outcome in conformance_pool.run_hex_batch(
                reqs, prepare_prog(binary, prefs), score_prog,
                binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs, timeout=30,
            )
        ]

        for fn in deferred_checks:
            fn()

        r_dp_i = parse_regdump(logs[i_dp_i])
        l_dp_1 = logs[i_dp_1]
        l_dp_0 = logs[i_dp_0]
        l_dp_sh = logs[i_dp_sh]
        check_parity(r_dp_i, parse_regdump(l_dp_1), "nj0-to-nj1-1shot-deopt-spec1")
        check_parity(r_dp_i, parse_regdump(l_dp_0), "nj0-to-nj1-1shot-deopt-spec0")
        check_parity(r_dp_i, parse_regdump(l_dp_sh), "nj0-to-nj1-1shot-deopt-cr-shadow")
        if "[JIT-CONTENT-REUSE-SHADOW] MISMATCH" in l_dp_sh:
            raise AssertionError(f"content-reuse shadow mismatch on nj1 deopt:\n{l_dp_sh}")
        deopt_lines = re.findall(r"\[JIT-VFP-SPEC\] nj1_deopt pc=([0-9a-f]+) total=(\d+)", l_dp_1)
        if deopt_lines != [(f"{sub_site:08x}", "1")]:
            raise AssertionError(f"expected exactly 1 nj1_deopt at {sub_site:08x}, got {deopt_lines}\n{l_dp_1}")
        if "[JIT-VFP-SPEC] nj1_deopts=1" not in l_dp_1:
            raise AssertionError(f"expected nj1_deopts=1 summary on exit:\n{l_dp_1}")

        hot_fast = metrics["hot_fast"]
        hot_slow = metrics["hot_slow"]
        hot_spec0 = metrics["hot_spec0"]
        vscr_ldrs_fast = metrics["vscr_ldrs_fast"]
        vscr_ldrs_slow = metrics["vscr_ldrs_slow"]
        mh0, mh1 = metrics["mh0"], metrics["mh1"]
        print(
            f"ALTIVEC-FP-FAST PASS: parity=exact (NJ=0/1, NaN A->B->C, denormals, non-mutation, aliases, "
            f"mtvscr-flip, straightline-mtvscr, sat-mfvscr, fft-butterfly, xenia-nan-sinks-rn, "
            f"mandel-self-loop, compile-under-nj1, nj0-to-nj1-1shot-deopt) "
            f"hot_insns {hot_slow}->{hot_spec0}->{hot_fast} mandel_hot {mh0}->{mh1} vscr_ldrs {vscr_ldrs_slow}->{vscr_ldrs_fast}"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
