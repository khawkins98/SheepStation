#!/usr/bin/env python3
"""Track 3.3 Same-Page EBB (NS_JIT_SAME_PAGE_EBB) verification gate."""

import argparse
import os
import re
import subprocess
import sys
import tempfile


def insn_addi(rd, ra, simm):
    return (14 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def insn_add(rd, ra, rb):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266 << 1)


def insn_addc(rd, ra, rb):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (10 << 1)


def insn_adde(rd, ra, rb):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (138 << 1)


def insn_cmpwi(crf, ra, simm):
    return (11 << 26) | (crf << 23) | (ra << 16) | (simm & 0xFFFF)


def insn_bc(bo, bi, bd_bytes):
    return (16 << 26) | (bo << 21) | (bi << 16) | (bd_bytes & 0xFFFC)


def insn_beq(crf, bd_bytes):
    return insn_bc(12, crf * 4 + 2, bd_bytes)


def insn_bgt(crf, bd_bytes):
    return insn_bc(12, crf * 4 + 1, bd_bytes)


def insn_b(off_bytes):
    return (18 << 26) | (off_bytes & 0x03FFFFFC)


def hex_words(words):
    return " ".join(f"{w:08x}" for w in words)


def parse_batch_regdumps(stderr_text):
    out = {}
    cur = None
    for line in stderr_text.splitlines():
        m = re.match(r"^=== VECTOR (\S+) ===$", line)
        if m:
            cur = m.group(1)
            continue
        if cur and line.startswith("REGDUMP"):
            out[cur] = line.strip()
    return out


def run_cmd(binary, env_overrides):
    env = os.environ.copy()
    for k in list(env.keys()):
        if k.startswith("NS_TEST_") or k in ("NS_USE_JIT", "NS_JIT_SAME_PAGE_EBB", "NS_ICOUNT_EXACT"):
            env.pop(k, None)
    env.update(env_overrides)
    return subprocess.run(
        [binary],
        env=env,
        capture_output=True,
        text=True,
        timeout=120,
    )


def build_batch_vectors():
    vectors = {}

    # 1. K=4 EBB: test both fallthrough (r3=9) and side-exit 2 (r3=2)
    def make_k4(r3_val):
        w = [insn_addi(3, 0, r3_val), insn_addi(4, 0, 1)]
        # 4 arms of: cmpwi r3, j; beq -> end_trap_or_tag; addi r4, r4, 10+j
        # Branch to tail at index (len_after_body + 2) where fallthrough skips tail.
        # Keep each arm 3 words; after 4 arms (12 words), +2 fallthrough + b +12,
        # then 4 side-exit tags of 2 words each (addi + b end).
        # Index layout after 2 setup words:
        #   arm j at idx = 2 + 3*j: cmpwi (idx), beq (idx+1), addi (idx+2)
        #   ft at idx = 14: addi r4, r4, 100; b end (idx = 16 -> end = 24, off = +32)
        #   side j at idx = 16 + 2*j: addi r5, 0, 100+j; b end
        #   end at idx = 24 (falls off to appended blr)
        end_idx = 24
        for j in range(4):
            side_idx = 16 + 2 * j
            beq_idx = 2 + 3 * j + 1
            w.append(insn_cmpwi(0, 3, j))
            w.append(insn_beq(0, (side_idx - beq_idx) * 4))
            w.append(insn_addi(4, 4, 10 + j))
        w.append(insn_addi(4, 4, 100))
        w.append(insn_b((end_idx - 15) * 4))
        for j in range(4):
            side_idx = 16 + 2 * j
            w.append(insn_addi(5, 0, 100 + j))
            w.append(insn_b((end_idx - (side_idx + 1)) * 4))
        return w

    vectors["ebb_k4_ft"] = make_k4(9)
    vectors["ebb_k4_taken0"] = make_k4(0)
    vectors["ebb_k4_taken2"] = make_k4(2)
    vectors["ebb_k4_taken3"] = make_k4(3)

    # 2. K=5 boundary (5th bc terminates block cleanly)
    def make_k5(r3_val):
        w = [insn_addi(3, 0, r3_val), insn_addi(4, 0, 1)]
        end_idx = 29
        for j in range(5):
            side_idx = 19 + 2 * j
            beq_idx = 2 + 3 * j + 1
            w.append(insn_cmpwi(0, 3, j))
            w.append(insn_beq(0, (side_idx - beq_idx) * 4))
            w.append(insn_addi(4, 4, 10 + j))
        w.append(insn_addi(4, 4, 200))
        w.append(insn_b((end_idx - 18) * 4))
        for j in range(5):
            side_idx = 19 + 2 * j
            w.append(insn_addi(5, 0, 500 + j))
            w.append(insn_b((end_idx - (side_idx + 1)) * 4))
        return w

    vectors["ebb_k5_taken4"] = make_k5(4)
    vectors["ebb_k5_ft"] = make_k5(9)

    # 3. 3-way compare (cmpwi r3, 0; beq; bgt; addi)
    def make_3way(r3_val):
        # 0: addi r3; 1: cmpwi; 2: beq->6; 3: bgt->8; 4: addi r4=11; 5: b->10;
        # 6: addi r4=22; 7: b->10; 8: addi r4=33; 9: nop; 10: end
        return [
            insn_addi(3, 0, r3_val),
            insn_cmpwi(0, 3, 0),
            insn_beq(0, 4 * 4),
            insn_bgt(0, 5 * 4),
            insn_addi(4, 0, 11),
            insn_b(5 * 4),
            insn_addi(4, 0, 22),
            insn_b(3 * 4),
            insn_addi(4, 0, 33),
            0x60000000,
        ]

    vectors["ebb_3way_lt"] = make_3way(-5)
    vectors["ebb_3way_eq"] = make_3way(0)
    vectors["ebb_3way_gt"] = make_3way(7)

    # 4. Directive 5.2 CA barrier (addc sets CA=1, beq->side reads CA via adde, ft sets CA=0)
    def make_ca(r3_val):
        # 0: addi r3; 1: addi r5,-1; 2: addi r6,1; 3: addc r7,r5,r6;
        # 4: cmpwi r3,0; 5: beq->10; 6: addi r5,0; 7: addc r7,r5,r5; 8: adde r8,r5,r5; 9: b->12;
        # 10: addi r5,0; 11: adde r8,r5,r5; 12: end
        return [
            insn_addi(3, 0, r3_val),
            insn_addi(5, 0, -1),
            insn_addi(6, 0, 1),
            insn_addc(7, 5, 6),
            insn_cmpwi(0, 3, 0),
            insn_beq(0, 5 * 4),
            insn_addi(5, 0, 0),
            insn_addc(7, 5, 5),
            insn_adde(8, 5, 5),
            insn_b(3 * 4),
            insn_addi(5, 0, 0),
            insn_adde(8, 5, 5),
        ]

    vectors["ebb_ca_taken"] = make_ca(0)
    vectors["ebb_ca_ft"] = make_ca(1)

    # 5. Directive 5.2 dead_cr barrier (cmpwi cr1 before beq cr1, overwritten on ft)
    def make_dead_cr(r3_val):
        return [
            insn_addi(3, 0, r3_val),
            insn_addi(4, 0, 9),
            insn_cmpwi(1, 3, 0),
            insn_beq(1, 3 * 4),
            insn_cmpwi(1, 4, 9),
            insn_b(2 * 4),
            insn_addi(5, 0, 77),
        ]

    vectors["ebb_dead_cr_taken"] = make_dead_cr(0)
    vectors["ebb_dead_cr_ft"] = make_dead_cr(1)

    # 6. PR #204 AltiVec VFP / VSCR pre-scan regression:
    #    >=2 AltiVec VFP ops before an eligible intra-page forward bc, followed
    #    by mtfsfi 7, 2 (FPSCR[RN]=RP) and vaddfp v5, v2, v3.
    #    If the VFP pre-scan stops at bc (or non-branch sopc==19 cror),
    #    has_fpscr_write stays false, s_vfp_nj0_spec omits emit_vfp_rne_enter/leave,
    #    and v5 computes 0x3f800001 (RP) instead of mandatory AltiVec RNE 0x3f800000.
    def insn_lis(rd, imm):
        return (15 << 26) | (rd << 21) | (imm & 0xFFFF)

    def insn_ori(ra, rs, imm):
        return (24 << 26) | (rs << 21) | (ra << 16) | (imm & 0xFFFF)

    def insn_stw(rs, ra, d):
        return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)

    def insn_lwz(rd, ra, d):
        return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)

    def insn_rlwinm(ra, rs, sh, mb, me):
        return (21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1)

    def insn_lvx(vd, ra, rb):
        return (31 << 26) | (vd << 21) | (ra << 16) | (rb << 11) | (103 << 1)

    def insn_stvx(vs, ra, rb):
        return (31 << 26) | (vs << 21) | (ra << 16) | (rb << 11) | (231 << 1)

    def insn_vaddfp(vd, va, vb):
        return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 10

    def insn_mtfsfi(crf, imm):
        return (63 << 26) | (crf << 23) | (imm << 12) | (134 << 1)

    def insn_cror(bt, ba, bb):
        return (19 << 26) | (bt << 21) | (ba << 16) | (bb << 11) | (449 << 1)

    def make_vfp_rn_after_bc(use_cror):
        mid = insn_cror(2, 2, 2) if use_cror else insn_beq(0, 5 * 4)
        # Setup runs in same block (note: mtfsfi is strictly AFTER bc/cror):
        # r6 = 16-byte aligned buffer, [r6] = 1.0f (0x3f800000), [r6+16] = 2^-25 (0x33000000).
        return [
            insn_addi(6, 1, -64),
            insn_rlwinm(6, 6, 0, 0, 27),
            insn_addi(7, 6, 16),
            insn_lis(8, 0x3F80),
            insn_stw(8, 6, 0),
            insn_lis(9, 0x3300),
            insn_stw(9, 7, 0),
            insn_lvx(2, 0, 6),
            insn_lvx(3, 0, 7),
            insn_addi(3, 0, 1),
            insn_vaddfp(1, 2, 3),
            insn_vaddfp(4, 2, 3),
            insn_cmpwi(0, 3, 0),
            mid,                        # beq +20 (not taken) or cror 2,2,2
            insn_mtfsfi(7, 2),          # FPSCR[RN] = RP (+inf)
            insn_vaddfp(5, 2, 3),       # MUST still use RNE -> 0x3f800000
            insn_stvx(5, 0, 6),
            insn_lwz(10, 6, 0),
            insn_b(2 * 4),
            insn_addi(10, 0, 99),
        ]

    vectors["ebb_vfp_mtfsfi_rn_after_bc"] = make_vfp_rn_after_bc(False)
    vectors["ebb_vfp_cror_before_mtfsfi"] = make_vfp_rn_after_bc(True)

    # 7. Carbon red-team round-trip regressions:
    #    - Non-self-loop forward bdnz fall-through (compiles inline with *all_paths_exit==false)
    #    - Self-loop diamond forward skip with mtfsfi + vaddfp
    #    - Self-loop diamond forward skip with vaddsbs (in-body FPSR.QC arm wipes sticky SAT)
    def insn_mtctr(rs):
        return (31 << 26) | (rs << 21) | (9 << 16) | (467 << 1)

    def insn_bdnz(bd_bytes):
        return (16 << 26) | (16 << 21) | (0 << 16) | (bd_bytes & 0xFFFC)

    def insn_vaddsbs(vd, va, vb):
        return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 768

    def insn_vxor(vd, va, vb):
        return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 1220

    def insn_mtvscr(vb):
        return (4 << 26) | (vb << 11) | 1604

    def insn_mfvscr(vd):
        return (4 << 26) | (vd << 21) | 1540

    vectors["ebb_vfp_mtfsfi_rn_after_bdnz"] = [
        insn_addi(6, 1, -64),
        insn_rlwinm(6, 6, 0, 0, 27),
        insn_addi(7, 6, 16),
        insn_lis(8, 0x3F80),
        insn_stw(8, 6, 0),
        insn_lis(9, 0x3300),
        insn_stw(9, 7, 0),
        insn_lvx(2, 0, 6),
        insn_lvx(3, 0, 7),
        insn_addi(3, 0, 1),
        insn_mtctr(3),
        insn_vaddfp(1, 2, 3),
        insn_vaddfp(4, 2, 3),
        insn_bdnz(5 * 4),           # CTR 1 -> 0, falls through
        insn_mtfsfi(7, 2),          # FPSCR[RN] = RP (+inf)
        insn_vaddfp(5, 2, 3),       # MUST still use RNE -> 0x3f800000
        insn_stvx(5, 0, 6),
        insn_lwz(10, 6, 0),
        insn_b(2 * 4),
        insn_addi(10, 0, 99),
    ]

    vectors["sl_diamond_vfp_mtfsfi_rn"] = [
        insn_addi(6, 1, -64),
        insn_rlwinm(6, 6, 0, 0, 27),
        insn_addi(7, 6, 16),
        insn_lis(8, 0x3F80),
        insn_stw(8, 6, 0),
        insn_lis(9, 0x3300),
        insn_stw(9, 7, 0),
        insn_lvx(2, 0, 6),
        insn_lvx(3, 0, 7),
        insn_addi(3, 0, 1),
        insn_addi(4, 0, 2),
        insn_mtctr(4),
        insn_b(4),                  # start a fresh block for the self-loop
        insn_vaddfp(1, 2, 3),       # loop_top
        insn_cmpwi(0, 3, 0),
        insn_beq(0, 2 * 4),         # diamond skip over mtfsfi
        insn_mtfsfi(7, 2),          # FPSCR[RN] = RP (+inf)
        insn_vaddfp(5, 2, 3),       # MUST still use RNE -> 0x3f800000
        insn_bdnz(-5 * 4),
        insn_stvx(1, 0, 6),
        insn_lwz(10, 6, 0),
        insn_stvx(5, 0, 7),
        insn_lwz(11, 7, 0),
    ]

    vectors["sl_diamond_vscr_sat_qc_sticky"] = [
        insn_addi(6, 1, -64),
        insn_rlwinm(6, 6, 0, 0, 27),
        insn_addi(7, 6, 16),
        insn_lis(8, 0x6464),
        insn_ori(8, 8, 0x6464),
        insn_stw(8, 6, 0),
        insn_stw(8, 6, 4),
        insn_stw(8, 6, 8),
        insn_stw(8, 6, 12),
        insn_lis(9, 0x3232),
        insn_ori(9, 9, 0x3232),
        insn_stw(9, 7, 0),
        insn_stw(9, 7, 4),
        insn_stw(9, 7, 8),
        insn_stw(9, 7, 12),
        insn_lvx(1, 0, 6),
        insn_lvx(2, 0, 7),
        insn_vxor(0, 0, 0),
        insn_mtvscr(0),
        insn_addi(3, 0, 1),
        insn_addi(4, 0, 2),
        insn_mtctr(4),
        insn_b(4),                  # start a fresh block for the self-loop
        insn_cmpwi(0, 3, 0),        # loop_top
        insn_beq(0, 3 * 4),         # diamond skip to bdnz
        insn_vaddsbs(1, 1, 2),      # iter 0: 100+50->127 (SAT=1); iter 1: 127+0->127 (must keep SAT=1)
        insn_vxor(2, 2, 2),
        insn_bdnz(-4 * 4),
        insn_mfvscr(4),
        insn_stvx(4, 0, 6),
        insn_lwz(10, 6, 12),
        insn_stvx(1, 0, 7),
        insn_lwz(11, 7, 0),
    ]

    return vectors


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", default="src/Unix/SheepShaver")
    args = ap.parse_args()

    # Phase 1: in-process selftest fixture (default-on, =1, =0 rollback, and ICOUNT_EXACT=verify)
    for label, env in [
        ("selftest-ebb-default", {"NS_TEST_JIT": "1", "NS_TEST_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX": "60000000"}),
        ("selftest-ebb-on", {"NS_TEST_JIT": "1", "NS_TEST_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX": "60000000", "NS_JIT_SAME_PAGE_EBB": "1"}),
        ("selftest-ebb-off", {"NS_TEST_JIT": "1", "NS_TEST_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX": "60000000", "NS_JIT_SAME_PAGE_EBB": "0"}),
        ("selftest-icount-verify", {"NS_TEST_JIT": "1", "NS_TEST_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX": "60000000", "NS_JIT_SAME_PAGE_EBB": "1", "NS_ICOUNT_EXACT": "verify"}),
    ]:
        res = run_cmd(args.binary, env)
        if res.returncode != 0 or "[JIT-EBB-SELFTEST] PASS" not in res.stderr:
            print(f"FAIL {label}: rc={res.returncode}\n{res.stderr}", file=sys.stderr)
            return 1
        if label in ("selftest-ebb-default", "selftest-ebb-on"):
            m = re.search(r"\[JIT-EBB\] REPORT armed=(\d+) .* blocks=(\d+) side_exits=(\d+) .* three_way_fused=(\d+)", res.stderr)
            if not m or int(m.group(1)) != 1 or int(m.group(3)) == 0 or int(m.group(4)) == 0:
                print(f"FAIL {label}: unexpected EBB report in stderr:\n{res.stderr}", file=sys.stderr)
                return 1
        elif label == "selftest-ebb-off":
            m = re.search(r"\[JIT-EBB\] REPORT armed=(\d+) .* blocks=(\d+) side_exits=(\d+)", res.stderr)
            if not m or int(m.group(1)) != 0 or int(m.group(3)) != 0:
                print(f"FAIL {label}: expected armed=0 side_exits=0:\n{res.stderr}", file=sys.stderr)
                return 1
        print(f"PASS: {label}")

    # Phase 2: batch NS_TEST_HEX_FILE differential parity + exact icount
    vectors = build_batch_vectors()
    with tempfile.NamedTemporaryFile("w", suffix=".hex", delete=False) as tf:
        for name, words in vectors.items():
            tf.write(f"{name}\t{hex_words(words)}\n")
        hex_path = tf.name

    try:
        res_int = run_cmd(args.binary, {"NS_USE_JIT": "0", "NS_TEST_DUMP": "1", "NS_TEST_HEX_FILE": hex_path, "NS_ICOUNT_EXACT": "1"})
        res_ebb1 = run_cmd(args.binary, {"NS_TEST_JIT": "1", "NS_TEST_DUMP": "1", "NS_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX_FILE": hex_path, "NS_ICOUNT_EXACT": "1"})
        res_ebb0 = run_cmd(args.binary, {"NS_TEST_JIT": "1", "NS_TEST_DUMP": "1", "NS_JIT_SAME_PAGE_EBB": "0", "NS_TEST_HEX_FILE": hex_path, "NS_ICOUNT_EXACT": "1"})
        for tag, r in [("interp", res_int), ("ebb=1", res_ebb1), ("ebb=0", res_ebb0)]:
            if r.returncode != 0:
                print(f"FAIL batch {tag}: rc={r.returncode}\n{r.stderr}", file=sys.stderr)
                return 1
        m = re.search(r"\[JIT-EBB\] REPORT armed=1 .* blocks=(\d+) side_exits=(\d+)", res_ebb1.stderr)
        if not m or int(m.group(2)) == 0:
            print(f"FAIL batch ebb=1: expected EBB side exits > 0\n{res_ebb1.stderr}", file=sys.stderr)
            return 1

        d_int = parse_batch_regdumps(res_int.stderr)
        d_ebb1 = parse_batch_regdumps(res_ebb1.stderr)
        d_ebb0 = parse_batch_regdumps(res_ebb0.stderr)
        for name in vectors:
            if name not in d_int or name not in d_ebb1 or name not in d_ebb0:
                print(f"FAIL batch missing REGDUMP for {name}", file=sys.stderr)
                return 1
            if "ICOUNT=" not in d_int[name] or "ICOUNT=" not in d_ebb1[name]:
                print(f"FAIL batch missing ICOUNT= for {name}", file=sys.stderr)
                return 1
            if d_ebb1[name] != d_int[name]:
                print(f"FAIL batch parity ebb=1 vs interp for {name}:\n  jit: {d_ebb1[name]}\n  int: {d_int[name]}", file=sys.stderr)
                return 1
            if d_ebb0[name] != d_int[name]:
                print(f"FAIL batch parity ebb=0 vs interp for {name}:\n  jit: {d_ebb0[name]}\n  int: {d_int[name]}", file=sys.stderr)
                return 1
        print(f"PASS: batch parity + ICOUNT=1 ({len(vectors)}/{len(vectors)} vectors matched across interp, ebb=0, ebb=1; {m.group(0)})")

        # Phase 3: run batch without NS_ICOUNT_EXACT so self-loop persistence + diamond
        # forward skips are active (NS_ICOUNT_EXACT=1 disables jit_self_loop_prescan).
        res_int_sl = run_cmd(args.binary, {"NS_USE_JIT": "0", "NS_TEST_DUMP": "1", "NS_TEST_HEX_FILE": hex_path})
        res_jit_sl = run_cmd(args.binary, {"NS_TEST_JIT": "1", "NS_TEST_DUMP": "1", "NS_JIT_SAME_PAGE_EBB": "1", "NS_TEST_HEX_FILE": hex_path})
        for tag, r in [("interp-sl", res_int_sl), ("jit-sl", res_jit_sl)]:
            if r.returncode != 0:
                print(f"FAIL batch {tag}: rc={r.returncode}\n{r.stderr}", file=sys.stderr)
                return 1
        sl_m = re.search(r"\[JIT-SELF-LOOP\] REPORT [^\n]*\bdiamond=(\d+)", res_jit_sl.stderr)
        if not sl_m or int(sl_m.group(1)) < 2:
            print(f"FAIL batch jit-sl: expected diamond>=2 in REPORT\n{res_jit_sl.stderr}", file=sys.stderr)
            return 1
        d_int_sl = parse_batch_regdumps(res_int_sl.stderr)
        d_jit_sl = parse_batch_regdumps(res_jit_sl.stderr)
        for name in vectors:
            if name not in d_int_sl or name not in d_jit_sl:
                print(f"FAIL batch-sl missing REGDUMP for {name}", file=sys.stderr)
                return 1
            if d_jit_sl[name] != d_int_sl[name]:
                print(f"FAIL batch-sl parity jit vs interp for {name}:\n  jit: {d_jit_sl[name]}\n  int: {d_int_sl[name]}", file=sys.stderr)
                return 1
        print(f"PASS: batch parity self-loop+diamond ({len(vectors)}/{len(vectors)} vectors matched; diamond={sl_m.group(1)})")
    finally:
        try:
            os.unlink(hex_path)
        except OSError:
            pass

    return 0


if __name__ == "__main__":
    sys.exit(main())
