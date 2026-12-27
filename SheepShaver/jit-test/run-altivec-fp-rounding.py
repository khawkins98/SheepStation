#!/usr/bin/env python3
"""Verify AltiVec FP ops always round to nearest-even (FE_TONEAREST) and preserve FPSCR[RN]."""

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
GEN_FP = runpy.run_path(str(HERE / "gen-fp-vectors.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
LOAD32 = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]

START = 0x10004000
ONE = 0x3F800000
NEG_ONE = 0xBF800000
ONE_P1 = 0x3F800001
NEG_ONE_M1 = 0xBF800001
HALF_ULP = 0x33800000
NEG_HALF_ULP = 0xB3800000

FADDS_F3_F1_F2 = (59 << 26) | (3 << 21) | (1 << 16) | (2 << 11) | (21 << 1)
BLR = 0x4E800020


def enc_vx(vd, va, vb, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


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


def vr_lanes(regdump, vr):
    s = regdump[f"VR{vr}"]
    return tuple(int(s[i * 8:(i + 1) * 8], 16) for i in range(4))


# Scalar fadds rounding-sensitive inputs per FPSCR[RN] to prove host FPCR.RMode is restored.
SCALAR_BY_RN = {
    0: (0x3FF0000000000000, 0x3E70000000000000, (0x3FF00000, 0x00000000)),
    1: (0x3FF0000020000000, 0x3E70000000000000, (0x3FF00000, 0x20000000)),
    2: (0x3FF0000000000000, 0x3E70000000000000, (0x3FF00000, 0x20000000)),
    3: (0xBFF0000000000000, 0xBE70000000000000, (0xBFF00000, 0x20000000)),
}

CASES = (
    ("vaddfp", enc_vx(8, 1, 2, 10),
     (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1),
     (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP),
     (0, 0, 0, 0),
     (ONE, NEG_ONE, 0x3F800002, 0xBF800002)),
    ("vsubfp", enc_vx(8, 1, 2, 74),
     (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1),
     (NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP, HALF_ULP),
     (0, 0, 0, 0),
     (ONE, NEG_ONE, 0x3F800002, 0xBF800002)),
    ("vmaddfp", enc_va(8, 1, 2, 3, 46),
     (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1),
     (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP),
     (ONE, ONE, ONE, ONE),
     (ONE, NEG_ONE, 0x3F800002, 0xBF800002)),
    ("vnmsubfp", enc_va(8, 1, 2, 3, 47),
     (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1),
     (NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP, HALF_ULP),
     (ONE, ONE, ONE, ONE),
     (NEG_ONE, ONE, 0xBF800002, 0x3F800002)),
    ("vrefp", enc_vx(8, 0, 2, 266),
     (0, 0, 0, 0),
     (0x40400000, 0xC0400000, 0x40A00000, 0xC0A00000),
     (0, 0, 0, 0),
     (0x3EAAAAAB, 0xBEAAAAAB, 0x3E4CCCCD, 0xBE4CCCCD)),
    ("vrsqrtefp", enc_vx(8, 0, 2, 330),
     (0, 0, 0, 0),
     (0x3F803100, 0x40000000, 0x40400000, 0x00800000),
     (0, 0, 0, 0),
     (0x3F7FCF0D, 0x3F3504F3, 0x3F13CD3A, 0x5F000000)),
    ("vlogefp", enc_vx(8, 0, 2, 458),
     (0, 0, 0, 0),
     (0x40200000, 0x40400000, 0x3E99999A, 0x3E4CCCCD),
     (0, 0, 0, 0),
     (0x3FA934F1, 0x3FCAE00D, 0xBFDE54E3, 0xC0149A78)),
    ("vexptefp", enc_vx(8, 0, 2, 394),
     (0, 0, 0, 0),
     (0x3F000000, 0xBF000000, 0x3FA66666, 0xBFA66666),
     (0, 0, 0, 0),
     (0x3FB504F3, 0x3F3504F3, 0x401D9624, 0x3ECFEFC6)),
    ("vcfsx", enc_vx(8, 0, 2, 842),
     (0, 0, 0, 0),
     (0x01000001, 0x01000003, 0xFEFFFFFF, 0xFEFFFFFD),
     (0, 0, 0, 0),
     (0x4B800000, 0x4B800002, 0xCB800000, 0xCB800002)),
    ("vcfux", enc_vx(8, 0, 2, 778),
     (0, 0, 0, 0),
     (0x01000001, 0x01000003, 0x80000001, 0xFFFFFFFF),
     (0, 0, 0, 0),
     (0x4B800000, 0x4B800002, 0x4F000000, 0x4F800000)),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    jit_modes = (
        ("interp", "interp", {}),
        ("jit-spec1", "jit", {"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_ALTIVEC_FP_SPEC": "1"}),
        ("jit-spec0", "jit", {"NS_JIT_ALTIVEC_FP_FAST": "1", "NS_JIT_ALTIVEC_FP_SPEC": "0"}),
        ("jit-slow", "jit", {"NS_JIT_ALTIVEC_FP_FAST": "0"}),
    )

    with tempfile.TemporaryDirectory(prefix="ss-altivec-fp-round-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        reqs = []
        checks = []

        # 1. All 10 AltiVec FP ops across RN=0..3 and NJ=0..1, followed by scalar fadds
        #    and with live lazy CR0 across the AltiVec op.
        for name, op, va, vb, vc, expected in CASES:
            for nj in (0, 1):
                vscr = (nj << 16) | 1
                for rn in range(4):
                    f1, f2, exp_fadds = SCALAR_BY_RN[rn]
                    prog = GEN["nj_jit_entry"](vscr) + [
                        *load_words(1, va),
                        *load_words(2, vb),
                        *load_words(3, vc),
                        *MOVES["load_fpr"](1, f1, LOAD32),
                        *MOVES["load_fpr"](2, f2, LOAD32),
                        0x38A00003,                    # li r5, 3
                        0x7CE52A15,                    # add. r7, r5, r5 (lazy CR0 = GT)
                        GEN_FP["mtfsfi"](7, rn),
                        GEN["branch_rel"](4),          # fresh block starting with op
                        op,
                        FADDS_F3_F1_F2,
                        *MOVES["save_fpr"](3, 14, 0x180),
                        GEN_FP["mtfsfi"](7, 0),
                    ]
                    for label, route, extra in jit_modes:
                        idx = len(reqs)
                        reqs.append((prog, route, extra))
                        checks.append(("sec1", idx, name, label, nj, rn, expected, exp_fadds))

        # 2. Mid-block mtfsfi 7, 2 after >=2 VFP ops (catches pre-scan early break) + fadds.
        f1, f2, exp_fadds = SCALAR_BY_RN[2]
        mid_block = GEN["nj_jit_entry"](0) + [
            *load_words(1, (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1)),
            *load_words(2, (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP)),
            *load_words(3, (ONE, ONE, ONE, ONE)),
            *MOVES["load_fpr"](1, f1, LOAD32),
            *MOVES["load_fpr"](2, f2, LOAD32),
            GEN["branch_rel"](4),
        ]
        mid_site = START + 4 * len(mid_block)
        mid_block += [
            enc_vx(8, 1, 2, 10),                       # vaddfp #1 (RN=0)
            enc_vx(9, 1, 2, 74),                       # vsubfp #2 (RN=0)
            GEN_FP["mtfsfi"](7, 2),                    # switch RN -> +Inf mid-block!
            enc_vx(10, 1, 2, 10),                      # vaddfp #3 (must still use RNE!)
            enc_va(11, 1, 2, 3, 46),                   # vmaddfp #4 (must still use RNE!)
            FADDS_F3_F1_F2,                            # must observe +Inf!
            *MOVES["save_fpr"](3, 14, 0x180),
            GEN_FP["mtfsfi"](7, 0),
        ]
        for label, route, extra in jit_modes:
            idx = len(reqs)
            reqs.append((mid_block, route, extra))
            checks.append(("sec2", idx, label, exp_fadds))

        # 3a. Hot s_vfp_nj0_spec-eligible vector loop entered with FPSCR[RN] != 0.
        def enc_mtctr(rs):
            return 0x7C0903A6 | (rs << 21)

        def enc_bdnz(byte_off):
            return 0x42000000 | (byte_off & 0xFFFC)

        for rn in (0, 1, 2, 3):
            f1, f2, exp_fadds = SCALAR_BY_RN[rn]
            loop_prefix = GEN["nj_jit_entry"](0) + [
                *load_words(1, (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1)),
                *load_words(2, (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP)),
                *load_words(3, (0, 0, 0, 0)),
                *MOVES["load_fpr"](1, f1, LOAD32),
                *MOVES["load_fpr"](2, f2, LOAD32),
                GEN_FP["mtfsfi"](7, rn),
                GEN["li"](18, 8),
                enc_mtctr(18),
                GEN["branch_rel"](4),
            ]
            loop_site = START + 4 * len(loop_prefix)
            loop_body = [
                enc_vx(8, 1, 2, 10),                   # vaddfp v8, v1, v2
                enc_vx(9, 8, 3, 74),                   # vsubfp v9, v8, v3
                enc_bdnz(-8),
            ]
            loop_prog = loop_prefix + loop_body + [
                FADDS_F3_F1_F2,
                *MOVES["save_fpr"](3, 14, 0x180),
                GEN_FP["mtfsfi"](7, 0),
            ]
            for label, route, extra in jit_modes:
                env_x = dict(extra)
                if rn == 0 and label == "jit-spec1":
                    env_x["NS_JIT_DUMP_ARM64"] = f"{loop_site:08x}"
                idx = len(reqs)
                reqs.append((loop_prog, route, env_x))
                checks.append(("sec3a", idx, rn, label, exp_fadds, loop_site))

        # 3b. Loop/subroutine compiled with RN=0 (s_vfp_nj0_spec), then re-entered with RN=2
        #     (must trigger 1-shot deopt and produce exact RNE results while keeping RN=2 for fadds).
        def enc_mflr(rt):
            return 0x7C0802A6 | (rt << 21)

        def enc_mtlr(rs):
            return 0x7C0803A6 | (rs << 21)

        def enc_bl(byte_off):
            return 0x48000001 | (byte_off & 0x03FFFFFC)

        reenter_prefix = [enc_mflr(29)] + GEN["nj_jit_entry"](0) + [
            *load_words(1, (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1)),
            *load_words(2, (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP)),
            *load_words(3, (ONE, ONE, ONE, ONE)),
            *MOVES["load_fpr"](1, SCALAR_BY_RN[2][0], LOAD32),
            *MOVES["load_fpr"](2, SCALAR_BY_RN[2][1], LOAD32),
        ]
        caller_body_before_sub = [
            GEN_FP["mtfsfi"](7, 0),
            GEN["li"](18, 2),
            enc_mtctr(18),
            0,  # placeholder bl1
            enc_bdnz(-4),
            GEN_FP["mtfsfi"](7, 2),
            GEN["li"](18, 4),
            enc_mtctr(18),
            0,  # placeholder bl2
            enc_bdnz(-4),
            FADDS_F3_F1_F2,
            *MOVES["save_fpr"](3, 14, 0x180),
            GEN_FP["mtfsfi"](7, 0),
            enc_mtlr(29),
            BLR,
        ]
        sub_idx = len(reenter_prefix) + len(caller_body_before_sub)
        caller_body_before_sub[3] = enc_bl(4 * (sub_idx - (len(reenter_prefix) + 3)))
        caller_body_before_sub[8] = enc_bl(4 * (sub_idx - (len(reenter_prefix) + 8)))
        reenter_prog = reenter_prefix + caller_body_before_sub + [
            enc_vx(8, 1, 2, 10),                       # vaddfp v8, v1, v2
            enc_va(9, 8, 2, 3, 46),                    # vmaddfp v9, v8, v2, v3
            BLR,
        ]
        for label, route, extra in jit_modes:
            idx = len(reqs)
            reqs.append((reenter_prog, route, extra))
            checks.append(("sec3b", idx, label))

        # 4. Unaffected ops (vmaxfp/vminfp/vcmpeqfp) must not emit MRS/MSR FPCR.
        unaff_prefix = GEN["nj_jit_entry"](0) + [
            *load_words(1, (ONE, NEG_ONE, ONE_P1, NEG_ONE_M1)),
            *load_words(2, (HALF_ULP, NEG_HALF_ULP, HALF_ULP, NEG_HALF_ULP)),
            GEN["branch_rel"](4),
        ]
        unaff_site = START + 4 * len(unaff_prefix)
        unaff_prog = unaff_prefix + [
            enc_vx(8, 1, 2, 1034),                     # vmaxfp
            enc_vx(9, 1, 2, 1098),                     # vminfp
            enc_vx(10, 1, 2, 198),                     # vcmpeqfp
        ]
        unaff_idx = len(reqs)
        reqs.append((unaff_prog, "jit", {"NS_JIT_ALTIVEC_FP_SPEC": "0",
                                         "NS_JIT_DUMP_ARM64": f"{unaff_site:08x}"}))
        checks.append(("sec4", unaff_idx, unaff_site))

        jobs = conformance_pool.resolve_jobs()
        home_pool = conformance_pool.WorkerHomePool(Path(d) / "homes", jobs)
        logs = [
            outcome
            for _, outcome in conformance_pool.run_hex_batch(
                reqs, prepare_prog(binary, prefs), score_prog,
                binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs, timeout=30,
            )
        ]

        for entry in checks:
            kind = entry[0]
            log = logs[entry[1]]
            if kind == "sec1":
                _, _, name, label, nj, rn, expected, exp_fadds = entry
                rd = parse_regdump(log)
                got = vr_lanes(rd, 8)
                if got != expected:
                    raise AssertionError(
                        f"{name} ({label}) NJ={nj} RN={rn}: got={[hex(x) for x in got]} exp={[hex(x) for x in expected]}"
                    )
                got_fadds = (int(rd["GPR14"], 16), int(rd["GPR15"], 16))
                if got_fadds != exp_fadds:
                    raise AssertionError(
                        f"{name} ({label}) NJ={nj} RN={rn} post-op fadds: got={got_fadds} exp={exp_fadds}"
                    )
                if (int(rd["CR"], 16) >> 28) != 0x4:
                    raise AssertionError(
                        f"{name} ({label}) NJ={nj} RN={rn} clobbered lazy CR0: CR={rd['CR']}"
                    )
            elif kind == "sec2":
                _, _, label, exp_fadds = entry
                rd = parse_regdump(log)
                for vr in (10, 11):
                    got = vr_lanes(rd, vr)
                    exp = (ONE, NEG_ONE, 0x3F800002, 0xBF800002)
                    if got != exp:
                        raise AssertionError(f"mid-block mtfsfi VR{vr} ({label}): got={[hex(x) for x in got]} exp={[hex(x) for x in exp]}")
                got_fadds = (int(rd["GPR14"], 16), int(rd["GPR15"], 16))
                if got_fadds != exp_fadds:
                    raise AssertionError(f"mid-block mtfsfi fadds ({label}): got={got_fadds} exp={exp_fadds}")
            elif kind == "sec3a":
                _, _, rn, label, exp_fadds, loop_site = entry
                rd = parse_regdump(log)
                if vr_lanes(rd, 9) != (ONE, NEG_ONE, 0x3F800002, 0xBF800002):
                    raise AssertionError(f"spec-loop rn={rn} ({label}): VR9={rd['VR9']}")
                if (int(rd["GPR14"], 16), int(rd["GPR15"], 16)) != exp_fadds:
                    raise AssertionError(f"spec-loop rn={rn} ({label}): post-loop fadds mismatch")
                if rn == 0 and label == "jit-spec1":
                    words = extract_arm64_words(log, f"{loop_site:08x}")
                    if any((w & 0xFFFFFC00) in (0xD53B4400, 0xD51B4400) for w in words):
                        raise AssertionError(f"RN=0 spec-loop unexpectedly emitted MRS/MSR FPCR:\n{log}")
            elif kind == "sec3b":
                _, _, label = entry
                rd = parse_regdump(log)
                if vr_lanes(rd, 8) != (ONE, NEG_ONE, 0x3F800002, 0xBF800002):
                    raise AssertionError(f"reenter-rn0-to-rn2 ({label}) VR8={rd['VR8']}")
                if (int(rd["GPR14"], 16), int(rd["GPR15"], 16)) != SCALAR_BY_RN[2][2]:
                    raise AssertionError(f"reenter-rn0-to-rn2 ({label}) post fadds mismatch")
                if label == "jit-spec1" and "[JIT-VFP-SPEC] nj1_deopts=1" not in log:
                    raise AssertionError(f"reenter-rn0-to-rn2 expected 1-shot spec deopt:\n{log}")
            elif kind == "sec4":
                _, _, unaff_site = entry
                unaff_words = extract_arm64_words(log, f"{unaff_site:08x}")
                if any((w & 0xFFFFFC00) in (0xD53B4400, 0xD51B4400) for w in unaff_words):
                    raise AssertionError(f"unaffected ops emitted MRS/MSR FPCR:\n{log}")

    print("ALTIVEC-FP-ROUNDING PASS: all 10 ops + post-op fadds + spec-loop + mid-block mtfsfi + lazy CR0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
