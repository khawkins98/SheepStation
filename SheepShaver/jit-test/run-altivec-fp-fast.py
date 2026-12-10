#!/usr/bin/env python3
"""Verify AltiVec FP fast path (VSCR[NJ] hoist, output-NaN cold guard, NJ-clean tracking, aliasing, and rollback)."""

import argparse
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"
GEN = runpy.run_path(str(HERE / "gen-altivec-vectors.py"))

START = 0x10004000


def load_words(reg, words):
    raw = list(bytes.fromhex("".join(f"{w:08x}" for w in words)))
    return GEN["load_bytes"](reg, raw)


def run_prog(binary, prefs, home, words, *, route="jit", extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env["NS_TEST_JIT"] = "1"
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=30)
    log = proc.stdout + proc.stderr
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
        home = Path(d) / "home"
        home.mkdir()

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
            r_interp = parse_regdump(run_prog(binary, prefs, home, prog, route="interp"))
            log_fast = run_prog(binary, prefs, home, prog, route="jit",
                                extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_DUMP_ARM64": f"{site:08x}"})
            log_slow = run_prog(binary, prefs, home, prog, route="jit",
                                extra_env={"NS_JIT_ALTIVEC_FP_FAST": "0", "NS_JIT_DUMP_ARM64": f"{site:08x}"})
            assert "[JIT-VFP-FAST] enabled=1" in log_fast, log_fast
            assert "[JIT-VFP-FAST] enabled=0" in log_slow, log_slow
            check_parity(r_interp, parse_regdump(log_fast), f"matrix-nj{nj}-fast")
            check_parity(r_interp, parse_regdump(log_slow), f"matrix-nj{nj}-rollback")

            # Verify non-mutation of cached denormal v1 explicitly (v10 == v1 == denorm_in)
            want_v1 = "".join(f"{w:08x}" for w in denorm_in)
            got_v10 = parse_regdump(log_fast)["VR10"].lower()
            if got_v10 != want_v1:
                raise AssertionError(f"NJ={nj} mutated cached denormal input: VR10={got_v10} want={want_v1}")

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
        r_li = parse_regdump(run_prog(binary, prefs, home, loop_prog, route="interp"))
        l_fast = run_prog(binary, prefs, home, loop_prog, route="jit",
                          extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_DUMP_ARM64": f"{loop_site:08x}"})
        l_slow = run_prog(binary, prefs, home, loop_prog, route="jit",
                          extra_env={"NS_JIT_ALTIVEC_FP_FAST": "0", "NS_JIT_DUMP_ARM64": f"{loop_site:08x}"})
        check_parity(r_li, parse_regdump(l_fast), "fractal-loop-fast")
        check_parity(r_li, parse_regdump(l_slow), "fractal-loop-slow")

        fast_words = extract_arm64_words(l_fast, f"{loop_site:08x}")
        slow_words = extract_arm64_words(l_slow, f"{loop_site:08x}")
        # Count instructions BEFORE the block-body epilogue RET (skip the entry
        # spcflags poll's early side-exit RET by taking the last RET in the block).
        def hot_len(ws):
            ret_idxs = [idx for idx, w in enumerate(ws) if w == 0xD65F03C0]
            return (ret_idxs[-1] + 1) if ret_idxs else len(ws)
        hot_fast = hot_len(fast_words)
        hot_slow = hot_len(slow_words)
        # Expect only ONE LDR W15, [X20, #PPCR_VSCR] in the hot body vs 7 LDR W0 in rollback
        vscr_ldrs_fast = sum(1 for w in fast_words[:hot_fast] if (w & 0xFFFFFFE0) == (0xB9400000 | ((1304 // 4) << 10) | (20 << 5)))
        vscr_ldrs_slow = sum(1 for w in slow_words[:hot_slow] if (w & 0xFFFFFFE0) == (0xB9400000 | ((1304 // 4) << 10) | (20 << 5)))
        if not (vscr_ldrs_fast == 1 and vscr_ldrs_slow == len(loop_body) and hot_fast * 2 < hot_slow):
            raise AssertionError(
                f"fast path density regression: hot_fast={hot_fast} hot_slow={hot_slow} "
                f"vscr_ldrs_fast={vscr_ldrs_fast} vscr_ldrs_slow={vscr_ldrs_slow}"
            )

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
        r_si = parse_regdump(run_prog(binary, prefs, home, sub_prog, route="interp"))
        r_sf = parse_regdump(run_prog(binary, prefs, home, sub_prog, route="jit",
                                      extra_env={"NS_JIT_ALTIVEC_FP_FAST": "1"}))
        check_parity(r_si, r_sf, "reused-pc-mtvscr-flip")
        # Confirm NJ=0 and NJ=1 actually differed on the reused subroutine
        if r_sf["GPR14"] == r_sf["GPR16"] or r_sf["GPR14"] != r_sf["GPR18"]:
            raise AssertionError(f"reused-pc-mtvscr-flip control weak: r14={r_sf['GPR14']} r16={r_sf['GPR16']} r18={r_sf['GPR18']}")

        print(
            f"ALTIVEC-FP-FAST PASS: parity=exact (NJ=0/1, NaN A->B->C, denormals, non-mutation, aliases, mtvscr-flip) "
            f"hot_insns {hot_slow}->{hot_fast} vscr_ldrs {vscr_ldrs_slow}->{vscr_ldrs_fast}"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
