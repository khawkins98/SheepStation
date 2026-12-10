#!/usr/bin/env python3
"""Verify 24-reg unified V8..V31 FP/VR register allocation, direct NEON ops, UMAXV/UMINV CR6, Q8..Q15 C-call survival, eviction, coherence, and rollback."""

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
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))

START = 0x10004000


def enc_vx(vd, va, vb, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def enc_x31(vd, ra, rb, xo):
    return (31 << 26) | (vd << 21) | (ra << 16) | (rb << 11) | (xo << 1)


def vspltisb(vd, simm5):
    return enc_vx(vd, simm5 & 0x1F, 0, 780)


def vspltish(vd, simm5):
    return enc_vx(vd, simm5 & 0x1F, 0, 844)


def vspltisw(vd, simm5):
    return enc_vx(vd, simm5 & 0x1F, 0, 908)


def vadduwm(vd, va, vb):
    return enc_vx(vd, va, vb, 128)


def vsubuwm(vd, va, vb):
    return enc_vx(vd, va, vb, 1152)


def vxor(vd, va, vb):
    return enc_vx(vd, va, vb, 1220)


def vnor(vd, va, vb):
    return enc_vx(vd, va, vb, 1284)


def vcmpequw(vd, va, vb, rc=0):
    return enc_vx(vd, va, vb, 134 | (rc << 10))


def vsel(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 42)


def vperm(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 43)


def vsldoi(vd, va, vb, sh):
    return enc_va(vd, va, vb, sh & 0xF, 44)


def vmladduhm(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 34)


def vslw(vd, va, vb):
    return enc_vx(vd, va, vb, 388)


def vsrw(vd, va, vb):
    return enc_vx(vd, va, vb, 644)


def vsraw(vd, va, vb):
    return enc_vx(vd, va, vb, 900)


def vrlw(vd, va, vb):
    return enc_vx(vd, va, vb, 132)


def vaddfp(vd, va, vb):
    return enc_vx(vd, va, vb, 10)


def vmaddfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 46)


def vnmsubfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 47)


def vcmpgtfp(vd, va, vb, rc=0):
    return enc_vx(vd, va, vb, 710 | (rc << 10))


def vcfsx(vd, uimm, vb):
    return enc_vx(vd, uimm & 0x1F, vb, 842)


def lvx(vd, ra, rb):
    return enc_x31(vd, ra, rb, 103)


def stvx(vs, ra, rb):
    return enc_x31(vs, ra, rb, 231)


def lvewx(vd, ra, rb):
    return enc_x31(vd, ra, rb, 71)


def stvewx(vs, ra, rb):
    return enc_x31(vs, ra, rb, 199)


def lfd(fd, d, ra):
    return (50 << 26) | (fd << 21) | (ra << 16) | (d & 0xFFFF)


def stfd(fs, d, ra):
    return (54 << 26) | (fs << 21) | (ra << 16) | (d & 0xFFFF)


def fadd(fd, fa, fb):
    return (63 << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (21 << 1)


def fmadd(fd, fa, fc, fb):
    return (63 << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (fc << 6) | (29 << 1)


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
    fields = {}
    for tok in m.group(1).split():
        k, v = tok.split("=", 1)
        fields[k] = v
    return fields


def extract_arm64_words(log):
    hex_words = []
    in_dump = False
    for line in log.splitlines():
        if line.startswith("[JIT-DUMP-ARM64]"):
            in_dump = True
            continue
        if in_dump:
            m = re.match(r"\s+\+[0-9a-f]+:\s+(.*)", line)
            if not m:
                break
            hex_words.extend(int(w, 16) for w in m.group(1).split())
    return hex_words


def count_q_mem(log):
    hex_words = extract_arm64_words(log)
    loads = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0x3DC00280)   # LDR Qt, [x20, #imm]
    stores = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0x3D800280)  # STR Qt, [x20, #imm]
    return loads, stores


def count_d_mem(log):
    hex_words = extract_arm64_words(log)
    loads = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0xFD400280)   # LDR Dt, [x20, #imm]
    stores = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0xFD000280)  # STR Dt, [x20, #imm]
    return loads, stores


def check_parity(r_interp, r_jit, label, check_fpr=False):
    keys = ["CR", *[f"GPR{i}" for i in range(32)], *[f"VR{i}" for i in range(32)]]
    if check_fpr:
        keys.extend(f"FPR{i}" for i in range(32))
    for k in keys:
        if r_interp[k] != r_jit[k]:
            raise AssertionError(
                f"{label} mismatch {k}: interp={r_interp[k]} jit={r_jit[k]}"
            )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    # 1. Original 12-VR block + aliasing, direct NEON ops, CR6, vector memory coherence
    words = [
        0x38610100,                     # addi r3, r1, 0x100 (aligned buf A)
        0x38810110,                     # addi r4, r1, 0x110 (aligned buf B)
        0x38A00004,                     # li   r5, 4 (word offset 4)
        0x38C00000,                     # li   r6, 0
        0x7CE52A15,                     # add. r7, r5, r5 (lazy CR0 = GT)
        *[vspltisw(v, v - 6) for v in range(1, 13)],
        vspltisb(13, -1),
        vspltish(14, -15),
        vspltisw(15, -16),
        vadduwm(1, 1, 2),
        vadduwm(2, 2, 3),
        vadduwm(1, 1, 1),               # vD == vA == vB alias
        vsubuwm(3, 1, 2),
        vxor(4, 3, 12),
        vnor(4, 4, 13),                 # vD == vA alias on 2-op vnor
        # vsel covering all 4 alias patterns (vD==vC, vD==vA, vD==vB, disjoint)
        vsel(15, 1, 2, 15),             # hD == hC (BSL)
        vsel(1, 1, 2, 15),              # hD == hA (BIT)
        vsel(2, 1, 2, 15),              # hD == hB (BIF)
        vsel(14, 1, 2, 15),             # disjoint (MOV + BSL)
        # vmladduhm covering all 4 alias patterns
        vmladduhm(14, 1, 2, 14),        # hD == hC
        vmladduhm(13, 1, 2, 14),        # disjoint
        vmladduhm(1, 1, 2, 14),         # hD == hA
        vmladduhm(2, 1, 2, 14),         # hD == hB
        # Shifts, rotates, word-aligned and unaligned vsldoi, vperm
        vslw(3, 3, 1),
        vsrw(3, 3, 2),
        vsraw(3, 3, 1),
        vrlw(3, 3, 2),
        vsldoi(13, 1, 2, 0),
        vsldoi(13, 1, 2, 4),
        vsldoi(13, 1, 2, 12),
        vsldoi(13, 1, 2, 3),
        vperm(14, 1, 2, 13),
        # FP chain with heavy reuse
        vcfsx(5, 0, 1),
        vcfsx(6, 0, 2),
        vcfsx(7, 0, 3),
        vaddfp(8, 5, 6),
        vmaddfp(8, 8, 7, 5),            # vD == vA alias
        vnmsubfp(9, 8, 6, 7),
        vaddfp(10, 9, 8),
        vmaddfp(11, 10, 5, 9),
        # CR6 record on dirty cached VR via UMAXV/UMINV
        vcmpequw(12, 11, 11, rc=1),     # all-ones -> CR6 = 8
        # stvx from dirty cached v11 -> buf A, then lvx into cached dirty v1 (must invalidate v1!)
        stvx(11, 0, 3),
        lvx(1, 0, 3),
        vadduwm(1, 1, 4),
        stvx(9, 0, 4),
        stvewx(1, 5, 4),
        lvewx(2, 5, 4),
        vadduwm(0, 1, 2),
        vxor(0, 0, 12),
        vadduwm(0, 0, 8),
        vadduwm(0, 0, 11),
        vxor(0, 0, 13),
        vxor(0, 0, 14),
        vxor(0, 0, 15),
    ]

    # 2. Pure 16-VR / 24-VR capacity + 26-VR eviction stress blocks
    words_18vr = [
        *[vspltisw(v, (v % 31) - 15) for v in range(1, 19)],
        *[vadduwm(v, v, (v % 18) + 1) for v in range(1, 19)],
        *[vsubuwm(0, 0, v) for v in range(1, 19)],
    ]
    # 14-VR pure block: fits with 0 mid-block spills in 16/24-reg unified pool, spills in 8-reg split pool
    words_14vr = [
        *[vspltisw(v, v - 7) for v in range(1, 15)],
        *[vadduwm(v, v, ((v + 2) % 14) + 1) for v in range(1, 15)],
        *[vadduwm(v, v, ((v + 5) % 14) + 1) for v in range(1, 15)],
    ]
    # 22-VR pure block: fits with 0 mid-block spills in 24-reg V8..V31 pool, spills in 16-reg V16..V31 rollback
    words_22vr = [
        *[vspltisw(v, (v % 31) - 15) for v in range(1, 23)],
        *[vadduwm(v, v, ((v + 3) % 22) + 1) for v in range(1, 23)],
        *[vadduwm(v, v, ((v + 7) % 22) + 1) for v in range(1, 23)],
    ]
    # 26-VR eviction stress block (> 24 unified slots)
    words_26vr = [
        *[vspltisw(v, (v % 31) - 15) for v in range(1, 27)],
        *[vadduwm(v, v, (v % 26) + 1) for v in range(1, 27)],
        *[vsubuwm(0, 0, v) for v in range(1, 27)],
    ]

    # 3. Pure 14-FPR and 22-FPR capacity blocks
    words_14fpr = [
        0x38610200,                     # addi r3, r1, 0x200
        # Write 14 distinct IEEE doubles into [r3 + 8*i] via integer stores
        *[w for i in range(14) for w in (
            0x3C803FF0 + i,             # lis r4, 0x3ff0 + i (high word: 1.0, 2.0, ...)
            0x90830000 + i * 8,         # stw r4, (i*8)(r3)
            0x38A00000,                 # li  r5, 0
            0x90A30004 + i * 8,         # stw r5, (i*8+4)(r3)
        )],
        *[lfd(i + 1, i * 8, 3) for i in range(14)],
        *[fadd(i + 1, i + 1, ((i + 1) % 14) + 1) for i in range(14)],
        *[fmadd(i + 1, i + 1, ((i + 3) % 14) + 1, ((i + 7) % 14) + 1) for i in range(14)],
    ]
    words_22fpr = [
        0x38610200,                     # addi r3, r1, 0x200
        *[w for i in range(22) for w in (
            0x3C803FF0 + i,
            0x90830000 + i * 8,
            0x38A00000,
            0x90A30004 + i * 8,
        )],
        *[lfd(i + 1, i * 8, 3) for i in range(22)],
        *[fadd(i + 1, i + 1, ((i + 1) % 22) + 1) for i in range(22)],
        *[fmadd(i + 1, i + 1, ((i + 5) % 22) + 1, ((i + 11) % 22) + 1) for i in range(22)],
    ]

    # 3b. Q8..Q15 upper-64-bit survival across scalar FP slow C trampoline (ns_jit_fp_slow_tramp):
    #     20 live VRs occupy V8..V27 with distinct non-zero 128-bit lanes (via vsldoi),
    #     then fadd(subnormal + NaN/Inf) calls ns_jit_fp_slow_tramp, then all 20 VRs are consumed.
    words_q8_fp_slow = [
        0x38610300,                     # addi r3, r1, 0x300
        0x3C807FF8, 0x90830000,         # lis r4, 0x7ff8 (QNaN high); stw r4, 0(r3)
        0x38A00001, 0x90A30004,         # li  r5, 1; stw r5, 4(r3)
        0x3C800000, 0x90830008,         # lis r4, 0x0000 (subnormal high); stw r4, 8(r3)
        0x38A00007, 0x90A3000C,         # li  r5, 7; stw r5, 12(r3)
        lfd(1, 0, 3),
        lfd(2, 8, 3),
        vspltisw(1, 3),
        vspltisw(2, -5),
        *[vsldoi(v, v - 2, v - 1, (v % 7) + 1) for v in range(3, 21)],
        # Trigger ns_jit_fp_slow_tramp twice (NaN and subnormal) while v1..v20 live in V8..V27!
        fadd(3, 1, 2),
        fadd(4, 2, 2),
        # Consume all 20 VRs (all 128 bits, including upper 64 bits of Q8..Q15!)
        *[vadduwm(0, 0, v) for v in range(1, 21)],
        *[vxor(21, 21, v) for v in range(1, 21)],
    ]

    # 4. Mixed scalar FP + AltiVec block (10 FPRs + 10 VRs = 20 live > 16 unified slots)
    words_mixed = [
        0x38610200,                     # addi r3, r1, 0x200
        *[w for i in range(10) for w in (
            0x3C804000 + i,             # lis r4, 0x4000 + i
            0x90830000 + i * 8,
            0x38A00000,
            0x90A30004 + i * 8,
        )],
        *[lfd(i + 1, i * 8, 3) for i in range(10)],
        *[vspltisw(v + 1, v - 4) for v in range(10)],
        # Interleave scalar FP and AltiVec ops to force cross-type eviction in both directions
        *[op for i in range(10) for op in (
            fadd(i + 1, i + 1, ((i + 2) % 10) + 1),
            vadduwm(i + 1, i + 1, ((i + 3) % 10) + 1),
        )],
        *[fmadd(i + 1, i + 1, ((i + 4) % 10) + 1, ((i + 1) % 10) + 1) for i in range(10)],
        *[vsubuwm(i + 1, i + 1, ((i + 5) % 10) + 1) for i in range(10)],
        *[stfd(i + 1, i * 8, 3) for i in range(10)],
    ]

    # 5. CR6 exact truth table: all-ones -> 8, all-zeros -> 2, mixed -> 0 (preserving CR0)
    def cr6_prog(case_kind):
        setup = [
            0x38A00001,                 # li r5, 1
            0x7CE52A15,                 # add. r7, r5, r5 (CR0 = GT = 4)
            vspltisw(1, 3),
            vspltisw(2, 3),
            vspltisw(3, 5),
        ]
        if case_kind == "all1":
            return setup + [vcmpequw(4, 1, 2, rc=1)]
        if case_kind == "all0":
            return setup + [vcmpequw(4, 1, 3, rc=1)]
        # mixed: word 0 equals 3, words 1..3 equal 5 via vsldoi
        return setup + [vsldoi(2, 1, 3, 12), vcmpequw(4, 2, 3, rc=1)]

    with tempfile.TemporaryDirectory(prefix="ss-vr-ra-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home = Path(d) / "home"
        home.mkdir()

        # Test 1: main coherence + rollback matrix (24-reg default, 16-reg rollback, split rollback, VR_RA=0)
        interp_log = run_prog(binary, prefs, home, words, route="interp")
        on_log = run_prog(binary, prefs, home, words, route="jit",
                          extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "1"})
        u16_log = run_prog(binary, prefs, home, words, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "1",
                                      "NS_JIT_FP_VR_24REG": "0"})
        split_log = run_prog(binary, prefs, home, words, route="jit",
                             extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "1",
                                        "NS_JIT_FP_VR_UNIFIED": "0"})
        off_log = run_prog(binary, prefs, home, words, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "0"})

        assert "[JIT-FP-VR-24REG] enabled=1 pool=v8..v31(24)" in on_log, on_log
        assert "[JIT-FP-VR-24REG] enabled=0 pool=v16..v31(16)" in u16_log, u16_log
        assert "[JIT-VR-RA] enabled=1 regs=v8..v31 unified=1" in on_log, on_log
        assert "[JIT-VR-RA] enabled=1 regs=v16..v31 unified=1" in u16_log, u16_log
        assert "[JIT-VR-RA] enabled=1 regs=v24..v31 unified=0" in split_log, split_log
        assert "[JIT-VR-RA] enabled=0 regs=v8..v31 unified=1" in off_log, off_log
        assert "[JIT-FP-VR-RA] unified=1 pool=v8..v31(24)" in on_log, on_log
        assert "[JIT-FP-VR-RA] unified=1 pool=v16..v31(16)" in u16_log, u16_log
        assert "[JIT-FP-VR-RA] unified=0 pool=fp:v16..v23(8),vr:v24..v31(8)" in split_log, split_log

        r_interp = parse_regdump(interp_log)
        check_parity(r_interp, parse_regdump(on_log), "main-24reg")
        check_parity(r_interp, parse_regdump(u16_log), "main-16reg")
        check_parity(r_interp, parse_regdump(split_log), "main-split")
        check_parity(r_interp, parse_regdump(off_log), "main-off")

        on_ld, on_st = count_q_mem(on_log)
        off_ld, off_st = count_q_mem(off_log)
        if not (on_ld < off_ld and on_st < off_st):
            raise AssertionError(
                f"VR RA did not reduce Q-mem ops: on=({on_ld} ld, {on_st} st) off=({off_ld} ld, {off_st} st)"
            )

        # Test 2: 14-VR capacity (0 mid-block Q-loads in unified 16-reg pool vs spills in 8-reg split pool)
        i14 = parse_regdump(run_prog(binary, prefs, home, words_14vr, route="interp"))
        u14_log = run_prog(binary, prefs, home, words_14vr, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}"})
        s14_log = run_prog(binary, prefs, home, words_14vr, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_FP_VR_UNIFIED": "0"})
        check_parity(i14, parse_regdump(u14_log), "14vr-unified")
        check_parity(i14, parse_regdump(s14_log), "14vr-split")
        u14_ld, u14_st = count_q_mem(u14_log)
        s14_ld, s14_st = count_q_mem(s14_log)
        if not (u14_ld == 0 and u14_st == 14 and s14_ld > 0 and s14_st > 14):
            raise AssertionError(
                f"14-VR unified capacity check failed: unified=({u14_ld} ld, {u14_st} st) split=({s14_ld} ld, {s14_st} st)"
            )
        # Also verify 0 ORR.16B scratch copies in the pure 14-VR ALU block!
        u14_orrs = sum(1 for w in extract_arm64_words(u14_log)
                       if (w & 0xFFE0FC00) == 0x4EA01C00 and ((w >> 16) & 31) == ((w >> 5) & 31))
        if u14_orrs != 0:
            raise AssertionError(f"expected 0 ORR.16B scratch copies in 14-VR ALU block, got {u14_orrs}")

        # Test 2b: 18-VR + 26-VR eviction parity
        i18 = parse_regdump(run_prog(binary, prefs, home, words_18vr, route="interp"))
        u18 = parse_regdump(run_prog(binary, prefs, home, words_18vr, route="jit"))
        check_parity(i18, u18, "18vr-evict")
        i26 = parse_regdump(run_prog(binary, prefs, home, words_26vr, route="interp"))
        u26 = parse_regdump(run_prog(binary, prefs, home, words_26vr, route="jit"))
        check_parity(i26, u26, "26vr-evict")

        # Test 2c: 22-VR capacity (0 mid-block Q-loads in 24-reg pool vs spills in 16-reg rollback)
        i22 = parse_regdump(run_prog(binary, prefs, home, words_22vr, route="interp"))
        u22_log = run_prog(binary, prefs, home, words_22vr, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}"})
        r16_22_log = run_prog(binary, prefs, home, words_22vr, route="jit",
                              extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_FP_VR_24REG": "0"})
        check_parity(i22, parse_regdump(u22_log), "22vr-24reg")
        check_parity(i22, parse_regdump(r16_22_log), "22vr-16reg")
        u22_ld, u22_st = count_q_mem(u22_log)
        r16_22_ld, r16_22_st = count_q_mem(r16_22_log)
        if not (u22_ld == 0 and u22_st == 22 and r16_22_ld > 0 and r16_22_st > 22):
            raise AssertionError(
                f"22-VR 24-reg capacity check failed: 24reg=({u22_ld} ld, {u22_st} st) 16reg=({r16_22_ld} ld, {r16_22_st} st)"
            )
        u22_orrs = sum(1 for w in extract_arm64_words(u22_log)
                       if (w & 0xFFE0FC00) == 0x4EA01C00 and ((w >> 16) & 31) == ((w >> 5) & 31))
        if u22_orrs != 0:
            raise AssertionError(f"expected 0 ORR.16B scratch copies in 22-VR ALU block, got {u22_orrs}")

        # Test 3: Pure 14-FPR and 22-FPR capacity
        if14 = parse_regdump(run_prog(binary, prefs, home, words_14fpr, route="interp"))
        uf14_log = run_prog(binary, prefs, home, words_14fpr, route="jit",
                            extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}"})
        sf14_log = run_prog(binary, prefs, home, words_14fpr, route="jit",
                            extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_FP_VR_UNIFIED": "0"})
        check_parity(if14, parse_regdump(uf14_log), "14fpr-unified", check_fpr=True)
        check_parity(if14, parse_regdump(sf14_log), "14fpr-split", check_fpr=True)
        uf14_ld, uf14_st = count_d_mem(uf14_log)
        sf14_ld, sf14_st = count_d_mem(sf14_log)
        if not (uf14_ld == 0 and uf14_st == 14 and sf14_ld > 0 and sf14_st > 14):
            raise AssertionError(
                f"14-FPR unified capacity check failed: unified=({uf14_ld} ld, {uf14_st} st) split=({sf14_ld} ld, {sf14_st} st)"
            )
        if22 = parse_regdump(run_prog(binary, prefs, home, words_22fpr, route="interp"))
        uf22_log = run_prog(binary, prefs, home, words_22fpr, route="jit",
                            extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}"})
        r16f22_log = run_prog(binary, prefs, home, words_22fpr, route="jit",
                              extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_FP_VR_24REG": "0"})
        check_parity(if22, parse_regdump(uf22_log), "22fpr-24reg", check_fpr=True)
        check_parity(if22, parse_regdump(r16f22_log), "22fpr-16reg", check_fpr=True)
        uf22_ld, uf22_st = count_d_mem(uf22_log)
        r16f22_ld, r16f22_st = count_d_mem(r16f22_log)
        if not (uf22_ld == 0 and uf22_st == 22 and r16f22_ld > 0 and r16f22_st > 22):
            raise AssertionError(
                f"22-FPR 24-reg capacity check failed: 24reg=({uf22_ld} ld, {uf22_st} st) 16reg=({r16f22_ld} ld, {r16f22_st} st)"
            )

        # Test 4: Mixed 10 FPR + 10 VR = 20 live (0 spills in 24-reg vs cross-type spills in 16-reg / split)
        imix = parse_regdump(run_prog(binary, prefs, home, words_mixed, route="interp"))
        umix_log = run_prog(binary, prefs, home, words_mixed, route="jit",
                            extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}"})
        m16_log = run_prog(binary, prefs, home, words_mixed, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_FP_VR_24REG": "0"})
        smix = parse_regdump(run_prog(binary, prefs, home, words_mixed, route="jit",
                                      extra_env={"NS_JIT_FP_VR_UNIFIED": "0"}))
        check_parity(imix, parse_regdump(umix_log), "mixed-24reg", check_fpr=True)
        check_parity(imix, parse_regdump(m16_log), "mixed-16reg", check_fpr=True)
        check_parity(imix, smix, "mixed-split", check_fpr=True)
        m24_qld, m24_qst = count_q_mem(umix_log)
        m24_dld, _ = count_d_mem(umix_log)
        m16_qld, _ = count_q_mem(m16_log)
        m16_dld, _ = count_d_mem(m16_log)
        if not (m24_qld == 0 and m24_dld == 0 and m24_qst == 10 and (m16_qld + m16_dld) > 0):
            raise AssertionError(
                f"mixed-20 24-reg check failed: 24reg=(qld={m24_qld},dld={m24_dld},qst={m24_qst}) "
                f"16reg=(qld={m16_qld},dld={m16_dld})"
            )

        # Test 6: Full 128-bit Q8..Q15 preservation across scalar FP slow C trampoline
        iq8 = parse_regdump(run_prog(binary, prefs, home, words_q8_fp_slow, route="interp"))
        jq8_24 = parse_regdump(run_prog(binary, prefs, home, words_q8_fp_slow, route="jit"))
        jq8_16 = parse_regdump(run_prog(binary, prefs, home, words_q8_fp_slow, route="jit",
                                        extra_env={"NS_JIT_FP_VR_24REG": "0"}))
        check_parity(iq8, jq8_24, "q8-fp-slow-24reg", check_fpr=True)
        check_parity(iq8, jq8_16, "q8-fp-slow-16reg", check_fpr=True)

        # Test 5: vcmpequw. CR6 exact cases + UMAXV/UMINV native witness (both VR_RA=1 and VR_RA=0)
        for case_kind, want_cr6 in (("all1", 8), ("all0", 2), ("mixed", 0)):
            prog = cr6_prog(case_kind)
            icr = parse_regdump(run_prog(binary, prefs, home, prog, route="interp"))
            for vr_ra in ("1", "0"):
                jlog = run_prog(binary, prefs, home, prog, route="jit",
                                extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": vr_ra})
                jcr = parse_regdump(jlog)
                check_parity(icr, jcr, f"cr6-{case_kind}-ra{vr_ra}")
                cr_val = int(jcr["CR"], 16)
                got_cr6 = (cr_val >> 4) & 0xF
                if got_cr6 != want_cr6:
                    raise AssertionError(f"cr6-{case_kind}-ra{vr_ra}: got CR6={got_cr6} want {want_cr6} (CR={cr_val:08x})")
                emitted = extract_arm64_words(jlog)
                has_umaxv = any((w & 0xFFFFFC00) == 0x6EB0A800 for w in emitted)
                has_uminv = any((w & 0xFFFFFC00) == 0x6EB1A800 for w in emitted)
                if not (has_umaxv and has_uminv):
                    raise AssertionError(f"cr6-{case_kind}-ra{vr_ra}: missing UMAXV/UMINV in emitted code")

        print(
            f"VR-RA PASS: parity=exact Q-loads {off_ld}->{on_ld} Q-stores {off_st}->{on_st} "
            f"14vr(split->{s14_ld}/{s14_st},24reg->{u14_ld}/{u14_st},orr={u14_orrs}) "
            f"22vr(16reg->{r16_22_ld}/{r16_22_st},24reg->{u22_ld}/{u22_st},orr={u22_orrs}) "
            f"22fpr(16reg->{r16f22_ld}/{r16f22_st},24reg->{uf22_ld}/{uf22_st}) "
            f"mixed20(16reg->{m16_qld}+{m16_dld},24reg->0+0) q8-fp-slow=OK cr6-neon=OK"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
