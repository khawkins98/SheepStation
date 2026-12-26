#!/usr/bin/env python3
"""Verify tight single-block self-loop register persistence (#36 Item #6):
parity vs interpreter and NS_JIT_SELF_LOOP_PERSIST=0 across bdnz (<=7 and 8 GPRs,
>8 refusal), bc (fused NZCV, non-fused CR, lazy CR0), bdnzt/bdnzf (early CR exit
and CTR==0 exit), scalar FP, AltiVec (unified & split pools), memory streaming
loops (stbu/lwzu/lfd+fmadd+stfd), 1-insn bdnz spin, and observer/verify refusals."""

import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"

START = 0x10004000
DATA_BASE = 0x10010000


def li(rd, simm):
    return (14 << 26) | (rd << 21) | (simm & 0xFFFF)


def lis(rd, simm):
    return (15 << 26) | (rd << 21) | (simm & 0xFFFF)


def ori(ra, rs, uimm):
    return (24 << 26) | (rs << 21) | (ra << 16) | (uimm & 0xFFFF)


def addi(rd, ra, simm):
    return (14 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def addic_dot(rd, ra, simm):
    return (13 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def add(rd, ra, rb, rc=0):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266 << 1) | rc


def xor_op(ra, rs, rb):
    return (31 << 26) | (rs << 21) | (ra << 16) | (rb << 11) | (316 << 1)


def cmpw(crf, ra, rb):
    return (31 << 26) | (crf << 23) | (ra << 16) | (rb << 11) | (0 << 1)


def cmpwi(crf, ra, simm):
    return (11 << 26) | (crf << 23) | (ra << 16) | (simm & 0xFFFF)


def cmplw(crf, ra, rb):
    return (31 << 26) | (crf << 23) | (ra << 16) | (rb << 11) | (32 << 1)


def cmplwi(crf, ra, uimm):
    return (10 << 26) | (crf << 23) | (ra << 16) | (uimm & 0xFFFF)


def andi_dot(ra, rs, uimm):
    return (28 << 26) | (rs << 21) | (ra << 16) | (uimm & 0xFFFF)


def addo(rd, ra, rb, rc=0):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (1 << 10) | (266 << 1) | rc


def mtctr(rs):
    # mtspr 9, rS -> spr field = (9 & 31) << 5 | (9 >> 5) = 9 << 5
    return (31 << 26) | (rs << 21) | (9 << 16) | (467 << 1)


def mfctr(rd):
    return (31 << 26) | (rd << 21) | (9 << 16) | (339 << 1)


def bc(bo, bi, bd_bytes):
    return (16 << 26) | (bo << 21) | (bi << 16) | (bd_bytes & 0xFFFC)


def bdnz(bd_bytes):
    return bc(16, 0, bd_bytes)


def b_rel(li_bytes):
    return (18 << 26) | (li_bytes & 0x03FFFFFC)


def stw(rs, ra, d):
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def sth(rs, ra, d):
    return (44 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def sthu(rs, ra, d):
    return (45 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def lha(rd, ra, d):
    return (42 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lhau(rd, ra, d):
    return (43 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def stwu(rs, ra, d):
    return (37 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def stbu(rs, ra, d):
    return (39 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def lwz(rd, ra, d):
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lwzu(rd, ra, d):
    return (33 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lbzu(rd, ra, d):
    return (35 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lfd(fd, ra, d):
    return (50 << 26) | (fd << 21) | (ra << 16) | (d & 0xFFFF)


def stfd(fs, ra, d):
    return (54 << 26) | (fs << 21) | (ra << 16) | (d & 0xFFFF)


def enc_a(opc, fd, fa, fb, fc, xo):
    return (opc << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (fc << 6) | (xo << 1)


def vspltisw(vd, simm5):
    return (4 << 26) | (vd << 21) | ((simm5 & 0x1F) << 16) | 908


def vadduwm(vd, va, vb):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 128


def vxor(vd, va, vb):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 1220


def vaddfp(vd, va, vb):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 10


def vcfsx(vd, vb, uimm=0):
    return (4 << 26) | (vd << 21) | ((uimm & 0x1F) << 16) | (vb << 11) | 842


def vmaddfp(vd, va, vb, vc):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | 46


def load_u32(rd, val):
    hi = (val >> 16) & 0xFFFF
    lo = val & 0xFFFF
    return [lis(rd, hi), ori(rd, rd, lo)]


def load_f64_via_mem(fd, base_reg, scratch_reg, offset, val):
    bits = int.from_bytes(struct.pack(">d", val), "big")
    hi = (bits >> 32) & 0xFFFFFFFF
    lo = bits & 0xFFFFFFFF
    return (
        load_u32(scratch_reg, hi)
        + [stw(scratch_reg, base_reg, offset)]
        + load_u32(scratch_reg, lo)
        + [stw(scratch_reg, base_reg, offset + 4)]
        + [lfd(fd, base_reg, offset)]
    )


def build_split_program(setup_words, loop_words, epilogue_words=None):
    """Place setup at START, jump over a zero word to loop_pc so loop_pc starts
    its own standalone JIT block cleanly."""
    # setup + b(+8) + 0x00000000 + loop_words + epilogue + 0x00000000
    pre = list(setup_words) + [b_rel(8), 0x00000000]
    loop_pc = START + len(pre) * 4
    words = pre + list(loop_words) + list(epilogue_words or []) + [0x00000000]
    return words, loop_pc


def parse_regdump(log):
    lines = [line for line in log.splitlines() if line.startswith("REGDUMP:")]
    if len(lines) != 1:
        raise AssertionError(f"expected 1 REGDUMP line, got {len(lines)}")
    fields = {}
    for k, v in re.findall(r"\b([A-Z]+[0-9]*)=([0-9a-fA-F]+)\b", lines[0]):
        if k.startswith("GPR"):
            fields[f"r{int(k[3:])}"] = v.lower()
        elif k.startswith("FPR"):
            fields[f"f{int(k[3:])}"] = v.lower()
        elif k.startswith("VR"):
            fields[f"v{int(k[2:])}"] = v.lower()
        else:
            fields[k.lower()] = v.lower()
    return fields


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
            NS_JIT_DUMP_ARM64=f"{site_pc:08x}",
        )
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=30)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    return parse_regdump(log), log


def parse_report(log):
    m = re.search(
        r"\[JIT-SELF-LOOP\] REPORT armed=(-?\d+) blocks=(\d+) bdnz=(\d+) bc=(\d+) "
        r"bdnzc=(\d+) ctr_reg=(\d+) poll_reg=(\d+) mem_loops=(\d+) "
        r"refused_ra=(\d+) refused_regs=(\d+)(?: diamond=(\d+))?",
        log,
    )
    if not m:
        raise AssertionError(f"missing [JIT-SELF-LOOP] REPORT in log:\n{log[-2000:]}")
    keys = (
        "armed", "blocks", "bdnz", "bc", "bdnzc", "ctr_reg",
        "poll_reg", "mem_loops", "refused_ra", "refused_regs", "diamond",
    )
    return {k: (int(v) if v is not None else 0) for k, v in zip(keys, m.groups())}


def dump_arm64_words(log, site_pc):
    hdr = f"[JIT-DUMP-ARM64] ppc={site_pc:08x}.."
    lines = log.splitlines()
    for i, line in enumerate(lines):
        if hdr in line:
            words = []
            for cont in lines[i + 1:]:
                m = re.match(r"\s*\+[0-9a-fA-F]+:\s+([0-9a-fA-F ]+)$", cont)
                if not m:
                    break
                words.extend(int(tok, 16) for tok in m.group(1).split())
            return words
    raise AssertionError(f"missing ARM64 dump for {site_pc:08x} in:\n{log[-2000:]}")


def assert_parity(name, ref, got, keys):
    for k in keys:
        assert k in ref and k in got, f"{name}: missing {k} in regdump"
        if ref[k] != got[k]:
            raise AssertionError(f"{name}: mismatch on {k}: interp={ref[k]} got={got[k]}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=BIN)
    args = ap.parse_args()
    binary = args.binary.resolve()

    out = Path(tempfile.mkdtemp(prefix="self-loop-persist-"))
    prefs = out / "private.prefs"
    prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    home = out / "home"
    home.mkdir()

    passed = 0

    def verify_case(name, words, loop_pc, check_keys, *, expect_fn=None, codegen_fn=None, extra_env=None):
        nonlocal passed
        ref, _ = run_prog(binary, prefs, home, words, loop_pc, route="interp")
        off, log_off = run_prog(
            binary, prefs, home, words, loop_pc, route="jit",
            extra_env={"NS_JIT_SELF_LOOP_PERSIST": "0", **(extra_env or {})},
        )
        on, log_on = run_prog(
            binary, prefs, home, words, loop_pc, route="jit",
            extra_env={"NS_JIT_SELF_LOOP_PERSIST": "1", **(extra_env or {})},
        )
        assert_parity(f"{name} (off vs interp)", ref, off, check_keys)
        assert_parity(f"{name} (on vs interp)", ref, on, check_keys)
        rep_off = parse_report(log_off)
        if rep_off["armed"] != 0 or rep_off["blocks"] != 0:
            raise AssertionError(f"{name}: rollback report unexpected: {rep_off}")
        rep_on = parse_report(log_on)
        if expect_fn:
            expect_fn(rep_on)
        if codegen_fn:
            codegen_fn(dump_arm64_words(log_on, loop_pc), dump_arm64_words(log_off, loop_pc))
        passed += 1

    # 1. Tight bdnz integer loop (<= 7 GPRs -> W28 live CTR, >64 iters -> decimated poll fires)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 1), li(5, 200), mtctr(5)],
        [add(3, 3, 4), addi(4, 4, 3), bdnz(-8)],
        [mfctr(6)],
    )
    verify_case(
        "bdnz-live-ctr", words, lpc, ["r3", "r4", "r5", "r6"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["ctr_reg"] >= 1 and r["refused_ra"] == 0
        ) or (_ for _ in ()).throw(AssertionError(f"bdnz-live-ctr report={r}")),
        codegen_fn=lambda w_on, w_off: (
            (0x5100079C in w_on and 0x7200179F in w_on and 0x7200179F not in w_off)
            or (_ for _ in ()).throw(AssertionError("bdnz-live-ctr missing SUB/TST W28"))
        ),
    )

    # 2. bdnz with 8 GPRs (all X21..X28 used -> CTR in RSTATE, TST W0,#63)
    words, lpc = build_split_program(
        [li(3, 1), li(4, 2), li(5, 3), li(6, 4), li(7, 5), li(8, 6), li(9, 7), li(10, 8),
         li(11, 150), mtctr(11)],
        [add(3, 3, 4), add(5, 5, 6), add(7, 7, 8), add(9, 9, 10), addi(4, 4, 1), bdnz(-20)],
        [mfctr(12)],
    )
    verify_case(
        "bdnz-8gpr", words, lpc, ["r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r12"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["ctr_reg"] == 0
        ) or (_ for _ in ()).throw(AssertionError(f"bdnz-8gpr report={r}")),
        codegen_fn=lambda w_on, _: (
            0x7200141F in w_on or (_ for _ in ()).throw(AssertionError("bdnz-8gpr missing TST W0,#63"))
        ),
    )

    # 3. bdnz with 9 GPRs (> 8 -> refused cleanly via refused_regs)
    words, lpc = build_split_program(
        [li(3, 1), li(4, 2), li(5, 3), li(6, 4), li(7, 5), li(8, 6), li(9, 7), li(10, 8), li(11, 9),
         li(12, 50), mtctr(12)],
        [add(3, 3, 4), add(5, 5, 6), add(7, 7, 8), add(9, 9, 10), add(11, 11, 3), bdnz(-20)],
        [mfctr(13)],
    )
    verify_case(
        "bdnz-9gpr-refuse", words, lpc, ["r3", "r5", "r7", "r9", "r11", "r13"],
        expect_fn=lambda r: (
            r["blocks"] == 0 and r["refused_regs"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bdnz-9gpr-refuse report={r}")),
    )

    # 4. bc with live-NZCV fusion (cmpw + bne, <= 7 GPRs -> W28 hPoll countdown)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 0), li(5, 200)],
        [add(3, 3, 4), addi(4, 4, 1), cmpw(0, 4, 5), bc(4, 2, -12)],  # bne cr0
    )
    verify_case(
        "bc-fused-hpoll", words, lpc, ["r3", "r4", "r5", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bc"] >= 1 and r["poll_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bc-fused-hpoll report={r}")),
        codegen_fn=lambda w_on, _: (
            (0x5100079C in w_on or 0x7100079C in w_on)
            or (_ for _ in ()).throw(AssertionError("bc-fused-hpoll missing SUB/SUBS W28,#1"))
        ),
    )

    # 5. bc non-fused CR2 (intervening insn between cmpw cr2 and blt cr2)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 0), li(5, 140)],
        [cmpw(2, 4, 5), addi(4, 4, 1), add(3, 3, 4), bc(12, 8, -12)],  # blt cr2 (BI=8)
    )
    verify_case(
        "bc-nonfused-cr2", words, lpc, ["r3", "r4", "r5", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bc"] >= 1 and r["poll_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bc-nonfused-cr2 report={r}")),
    )

    # 6. bc consuming lazy CR0 from addic. (and intervening non-Rc op)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 150)],
        [addic_dot(4, 4, -1), addi(3, 3, 7), bc(4, 2, -8)],  # bne cr0
    )
    verify_case(
        "bc-lazy-cr0", words, lpc, ["r3", "r4", "cr", "xer"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bc"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bc-lazy-cr0 report={r}")),
    )

    # 7a. bdnzf (BO=0, BI=2: dec CTR, branch if CTR!=0 && CR0.EQ==0) early exit on CR match
    words, lpc = build_split_program(
        [li(3, 0), li(4, 0), li(5, 37), li(6, 100), mtctr(6)],
        [addi(4, 4, 1), add(3, 3, 4), cmpw(0, 4, 5), bc(0, 2, -12)],  # bdnzf eq
        [mfctr(7)],
    )
    verify_case(
        "bdnzf-early-cr-exit", words, lpc, ["r3", "r4", "r7", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnzc"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bdnzf-early-cr-exit report={r}")),
    )

    # 7b. bdnzf exiting on CTR==0 while CR0.EQ stays 0 (150 iters)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 0), li(5, 999), li(6, 150), mtctr(6)],
        [addi(4, 4, 1), add(3, 3, 4), cmpw(0, 4, 5), bc(0, 2, -12)],
        [mfctr(7)],
    )
    verify_case(
        "bdnzf-ctr-zero-exit", words, lpc, ["r3", "r4", "r7", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnzc"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bdnzf-ctr-zero-exit report={r}")),
    )

    # 7c. bdnzt (BO=8, BI=0: dec CTR, branch if CTR!=0 && CR0.LT==1) with live-NZCV fusion
    words, lpc = build_split_program(
        [li(3, 0), li(4, 0), li(5, 80), li(6, 200), mtctr(6)],
        [addi(4, 4, 1), add(3, 3, 4), cmpw(0, 4, 5), bc(8, 0, -12)],  # bdnzt lt
        [mfctr(7)],
    )
    verify_case(
        "bdnzt-fused-lt", words, lpc, ["r3", "r4", "r7", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnzc"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bdnzt-fused-lt report={r}")),
    )

    # 8. Scalar FP tight loop (fmadd + fadd + bdnz, 150 iters; exercises dead-FPRF + OOL + self-loop)
    setup_fp = (
        load_u32(10, DATA_BASE)
        + load_f64_via_mem(1, 10, 11, 0, 0.25)
        + load_f64_via_mem(2, 10, 11, 8, 1.0078125)
        + load_f64_via_mem(3, 10, 11, 16, 0.125)
        + load_f64_via_mem(4, 10, 11, 24, 0.5)
        + [li(5, 150), mtctr(5)]
    )
    loop_fp = [
        enc_a(63, 1, 1, 3, 2, 29),  # fmadd f1, f1, f2, f3
        enc_a(63, 4, 4, 1, 0, 21),  # fadd  f4, f4, f1
        bdnz(-8),
    ]
    words, lpc = build_split_program(setup_fp, loop_fp, [mfctr(6)])
    verify_case(
        "scalar-fp-fmadd-loop", words, lpc, ["f1", "f2", "f3", "f4", "r6"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["ctr_reg"] >= 1 and r["refused_ra"] == 0
        ) or (_ for _ in ()).throw(AssertionError(f"scalar-fp-fmadd-loop report={r}")),
    )

    # 9. AltiVec tight loop (unified and split pools, 150 iters)
    setup_vr = [
        vspltisw(1, 1), vspltisw(2, 3), vspltisw(3, 5), vspltisw(4, 2),
        vcfsx(5, 1), vcfsx(6, 2), vcfsx(7, 4),
        li(5, 150), mtctr(5),
    ]
    loop_vr = [
        vadduwm(1, 1, 2),
        vxor(3, 3, 1),
        vaddfp(5, 5, 6),
        vmaddfp(7, 5, 6, 7),
        bdnz(-16),
    ]
    words, lpc = build_split_program(setup_vr, loop_vr, [mfctr(6)])
    for unified in ("1", "0"):
        verify_case(
            f"altivec-loop-unified-{unified}", words, lpc, ["v1", "v3", "v5", "v7", "r6"],
            extra_env={"NS_JIT_FP_VR_UNIFIED": unified},
            expect_fn=lambda r: (
                r["blocks"] >= 1 and r["bdnz"] >= 1 and r["ctr_reg"] >= 1 and r["refused_ra"] == 0
            ) or (_ for _ in ()).throw(AssertionError(f"altivec-loop report={r}")),
        )

    # 10a. Memory streaming loop: 1-store stbu memset + lwzu checksum
    words, lpc = build_split_program(
        load_u32(3, DATA_BASE - 1) + [li(4, 0x5A), li(5, 256), mtctr(5)],
        [stbu(4, 3, 1), addi(4, 4, 1), bdnz(-8)],
        load_u32(6, DATA_BASE - 4) + [li(7, 0), lwzu(8, 6, 4), add(7, 7, 8), lwzu(8, 6, 4), add(7, 7, 8), mfctr(9)],
    )
    verify_case(
        "mem-stbu-1store", words, lpc, ["r3", "r4", "r7", "r8", "r9"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["mem_loops"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"mem-stbu-1store report={r}")),
    )

    # 10b. Memory streaming loop: lfd + fmadd + stfd + addi + bdnz
    setup_mem_fp = (
        load_u32(3, DATA_BASE + 0x100)
        + load_u32(4, DATA_BASE + 0x400)
        + load_f64_via_mem(1, 3, 11, 0, 1.5)
        + load_f64_via_mem(2, 3, 11, 8, 2.25)
        + load_f64_via_mem(3, 3, 11, 16, 0.75)
        + [stfd(1, 3, 24), stfd(2, 3, 32), stfd(3, 3, 40)]
        + [li(5, 4), mtctr(5)]
    )
    loop_mem_fp = [
        lfd(4, 3, 0),
        enc_a(63, 4, 4, 2, 1, 29),  # fmadd f4, f4, f1, f2
        stfd(4, 4, 0),
        addi(3, 3, 8),
        addi(4, 4, 8),
        bdnz(-20),
    ]
    ep_mem_fp = load_u32(6, DATA_BASE + 0x400) + [lfd(5, 6, 0), lfd(6, 6, 8), lfd(7, 6, 16), lfd(8, 6, 24), mfctr(9)]
    words, lpc = build_split_program(setup_mem_fp, loop_mem_fp, ep_mem_fp)
    verify_case(
        "mem-fp-stream", words, lpc, ["r3", "r4", "r9", "f4", "f5", "f6", "f7", "f8"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["mem_loops"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"mem-fp-stream report={r}")),
    )

    # 11. 1-instruction spin loop (bdnz .) for 200 iterations
    words, lpc = build_split_program(
        [li(5, 200), mtctr(5)],
        [bdnz(0)],
        [mfctr(6)],
    )
    verify_case(
        "bdnz-1insn-spin", words, lpc, ["r6"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["bdnz"] >= 1 and r["ctr_reg"] >= 1
        ) or (_ for _ in ()).throw(AssertionError(f"bdnz-1insn-spin report={r}")),
    )

    # 12. Observer/verify refusal checks (NS_JIT_NO_CHAIN=1, NS_JIT_MAX_INSNS=16, NS_JIT_VERIFY=1)
    words, lpc = build_split_program(
        [li(3, 0), li(4, 1), li(5, 100), mtctr(5)],
        [add(3, 3, 4), addi(4, 4, 2), bdnz(-8)],
        [mfctr(6)],
    )
    ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
    for env_key, env_val in (
        ("NS_JIT_NO_CHAIN", "1"),
        ("NS_JIT_MAX_INSNS", "16"),
        ("NS_JIT_VERIFY", "1"),
    ):
        got, log = run_prog(
            binary, prefs, home, words, lpc, route="jit",
            extra_env={"NS_JIT_SELF_LOOP_PERSIST": "1", env_key: env_val},
        )
        assert_parity(f"refusal-{env_key}", ref, got, ["r3", "r4", "r6"])
        rep = parse_report(log)
        if rep["blocks"] != 0:
            raise AssertionError(f"refusal-{env_key}: expected blocks=0, got {rep}")
        passed += 1

    # The body exceeds eight GPRs, but each path fits with the shared
    # counter and both invariant inputs resident. Observe skipped writes
    # through the destination register and a load after the loop.
    for threshold, mode, pressure, clobber, aliased_load in (
        (0, None, False, False, False), (0, "01", False, False, False),
        (0, "1", False, False, False), (32, "1", False, False, False),
        (66, "1", False, False, False), (32, "0", False, False, False),
        (32, "1", True, False, False), (32, "1", False, True, False),
        (32, "1", False, False, True),
    ):
        setup = load_u32(25, DATA_BASE) + [
            li(26, 0), li(22, 65), li(4, 11), stw(4, 25, 0), li(10, 55),
        ]
        swap = [lwz(7, 25, 0), addi(8, 7, 1), addi(9, 8, 2),
                addi(10, 9, 3), stw(10, 25, 0)]
        # lhax r7,r25,r7 reads the index before replacing it with the
        # signed low halfword. Exercise both signs over repeated swaps.
        if aliased_load:
            setup += [li(4, -11), stw(4, 25, 0)]
            lhax = (31 << 26) | (7 << 21) | (25 << 16) | (7 << 11) | (343 << 1)
            swap[:1] = [li(7, 2), lhax]
        if pressure:
            swap += [addi(14, 10, 1), addi(15, 14, 1)]
        body = [
            addi(5, 26, 1), addi(6, 5, 2), cmpwi(0, 26, threshold),
            # A compare into CR1 overwrites host flags but must leave
            # the branch testing CR0 on the materialized guest path.
            *([cmpwi(1, 26, -1)] if clobber else []),
            bc(4, 0, 4 * (len(swap) + 1)), *swap,
            addi(26, 26, 1), addi(11, 26, 1), addi(12, 11, 2), cmpw(0, 26, 22),
        ]
        body.append(bc(12, 0, -4 * len(body)))
        words, lpc = build_split_program(setup, body, [lwz(13, 25, 0)])
        ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
        got, log = run_prog(binary, prefs, home, words, lpc,
                            extra_env={} if mode is None else {"NS_JIT_SELF_LOOP_SEGMENTED": mode})
        name = f"segmented threshold={threshold} mode={mode} pressure={pressure} clobber={clobber} alias={aliased_load}"
        assert_parity(name, ref, got, [f"r{i}" for i in [*range(4, 16), 22, 25, 26]] + ["cr"])
        report = parse_report(log)
        enabled = (mode != "0")
        if not enabled and " segmented=" in log:
            raise AssertionError(f"{name}: unexpected segmented policy")
        expected = int(enabled and not pressure)
        if expected:
            # Both signed LT tests exit on GE. A CR reload plus TST/bit
            # branch would lose one or both direct B.GE instructions.
            code = dump_arm64_words(log, lpc)
            if aliased_load:
                # SXTH Wd,W1 must target the allocated slot directly.
                targets = [w & 31 for w in code if (w & ~31) == 0x13003C20]
                if len(targets) != 1 or targets[0] not in range(21, 29):
                    raise AssertionError(f"{name}: unexpected SXTH destinations {targets}")
            fused = sum((w & 0xFF00001F) == 0x5400000A for w in code)
            if fused != (1 if clobber else 2):
                raise AssertionError(f"{name}: unexpected fused B.GE count {fused}")
        if report["diamond"] != expected or (enabled and f" segmented={expected}" not in log):
            raise AssertionError(f"{name}: unexpected admission {report}")
        passed += 1

    # All eight slots are needed in the middle region (three shared
    # inputs and five locals). The skip consumes CR0 set by addic.
    # r14 must survive repeated read-modify-writes and skipped iterations,
    # including a carry out of the last update that reaches the exit.
    for threshold in (0, 32, 65):
        setup = load_u32(25, DATA_BASE) + [
            li(26, 0), li(22, 65), li(14, -65), li(4, 11), stw(4, 25, 0),
        ]
        middle = [
            lwz(7, 25, 0), addi(8, 7, 1), addi(9, 8, 2), addi(10, 9, 3),
            stw(10, 25, 0), addic_dot(14, 14, 1),
        ]
        body = [
            addi(5, 26, 1), addic_dot(6, 26, -threshold),
            bc(4, 0, 4 * (len(middle) + 1)), *middle,
            addi(26, 26, 1), addi(11, 26, 1), addi(12, 11, 2), cmpw(0, 26, 22),
        ]
        body.append(bc(12, 0, -4 * len(body)))
        words, lpc = build_split_program(setup, body, [lwz(13, 25, 0)])
        ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
        got, log = run_prog(binary, prefs, home, words, lpc,
                            extra_env={"NS_JIT_SELF_LOOP_SEGMENTED": "1"})
        name = f"segmented full region threshold={threshold}"
        assert_parity(name, ref, got, [f"r{i}" for i in [*range(5, 15), 22, 25, 26]] + ["cr", "xer"])
        if " segmented=1 " not in log or int(got["r14"], 16) != ((threshold - 65) & 0xFFFFFFFF):
            raise AssertionError(f"{name}: wrong admission or update count")
        # At 65 the final increment wraps -1 to zero. At 32 the last
        # comparison adds -32 to 64. Adding zero never produces a carry.
        if bool(int(got["xer"], 16) & (1 << 29)) != (threshold != 0):
            raise AssertionError(f"{name}: incorrect final XER carry")
        passed += 1

    # lha replaces its own base. On the skip path the previous loaded
    # value must survive. Check the two signed boundaries independently.
    for value, threshold in ((-32768, 1), (32767, 1), (-32768, 0)):
        setup = load_u32(25, DATA_BASE) + [
            li(26, 0), li(22, 3), li(4, value), sth(4, 25, 2), li(7, 55),
        ]
        body = [
            addi(5, 26, 1), addi(6, 5, 2), cmpwi(0, 26, threshold),
            bc(4, 0, 20), addi(7, 25, 4), lha(7, 7, -2),
            addi(8, 7, 1), addi(9, 8, 2),
            addi(26, 26, 1), addi(11, 26, 1), addi(12, 11, 2),
            cmpw(0, 26, 22), bc(12, 0, -48),
        ]
        words, lpc = build_split_program(setup, body)
        ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
        got, log = run_prog(binary, prefs, home, words, lpc,
                            extra_env={"NS_JIT_SELF_LOOP_SEGMENTED": "1"})
        name = f"segmented lha value={value} threshold={threshold}"
        assert_parity(name, ref, got, [f"r{i}" for i in [*range(4, 13), 22, 25, 26]] + ["cr"])
        if int(got["r7"], 16) != ((value if threshold else 55) & 0xFFFFFFFF):
            raise AssertionError(f"{name}: incorrect sign extension or skip")
        code = dump_arm64_words(log, lpc)
        targets = [w & 31 for w in code if (w & ~31) == 0x13003C20]
        if " segmented=1 " not in log or len(targets) != 1 or targets[0] not in range(21, 29):
            raise AssertionError(f"{name}: unexpected SXTH destinations {targets}")
        passed += 1

    # Fill all slots before allocating the load result. For lhaux the
    # index is also the destination, so it must be consumed before SXTH.
    for indexed, value in ((False, -32768), (False, 32767), (True, -32768), (True, 32767)):
        setup = load_u32(25, DATA_BASE) + [li(4, value), sth(4, 25, 2), li(7, 2)]
        lhaux = (31 << 26) | (7 << 21) | (25 << 16) | (7 << 11) | (375 << 1)
        body = [addi(i, 25, i) for i in range(8, 16)]
        body += [lhaux if indexed else lhau(7, 25, 2), addi(16, 7, 1)]
        words, lpc = build_split_program(setup, body)
        ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
        for mode in ("0", "01", "1", None):
            got, log = run_prog(binary, prefs, home, words, lpc,
                                extra_env={} if mode is None else {"NS_JIT_SIGNED_UPDATE_DIRECT": mode})
            name = f"signed update indexed={indexed} value={value} mode={mode}"
            assert_parity(name, ref, got, [f"r{i}" for i in range(7, 17)] + ["r25", "cr", "xer"])
            code = dump_arm64_words(log, lpc)
            targets = [w & 31 for w in code if (w & ~31) == 0x13003C20]
            if int(got["r25"], 16) != DATA_BASE + 2 or int(got["r7"], 16) != (value & 0xFFFFFFFF):
                raise AssertionError(f"{name}: incorrect base update or sign extension")
            direct = (mode != "0")
            if mode == "0":
                baseline_size = len(code)
            if (len(targets) != 1 or targets[0] not in (range(21, 29) if direct else (1,))
                    or len(code) != baseline_size - int(direct)):
                raise AssertionError(f"{name}: unexpected SXTH destinations {targets}, size {len(code)}")
            if direct and "[JIT-SIGNED-UPDATE]" in log:
                raise AssertionError(f"{name}: unexpected marker when direct=1")
            if not direct and "[JIT-SIGNED-UPDATE] direct=0" not in log:
                raise AssertionError(f"{name}: missing rollback marker direct=0")
            passed += 1

    # 13. Speedometer CPU bubble-sort diamond shape (lhau + lhau + cmpw + ble -> bdnz + swap sthu)
    # Seed 8 alternating sorted/unsorted/equal 16-bit elements at DATA_BASE+0x200 and +0x400.
    vals_a = [10, 50, 20, -3 & 0xFFFF, 100, 15, 7, 99]
    vals_b = [20, 12, 20, -9 & 0xFFFF,  80, 15, 8, 11]
    setup_dia = load_u32(3, DATA_BASE + 0x200) + load_u32(4, DATA_BASE + 0x400)
    for k, (va, vb) in enumerate(zip(vals_a, vals_b)):
        setup_dia += [li(7, va), sth(7, 3, 2 + k * 2), li(8, vb), sth(8, 4, 2 + k * 2)]
    setup_dia += [li(8, 8), mtctr(8)]
    loop_dia = [
        lhau(5, 3, 2),
        lhau(6, 4, 2),
        cmpw(0, 5, 6),
        bc(4, 1, 16),          # ble cr0, +16 -> bdnz
        addi(7, 5, 0),
        sthu(6, 3, 0),
        sthu(7, 4, 0),
        bdnz(-28),
    ]
    ep_dia = (
        load_u32(9, DATA_BASE + 0x200)
        + load_u32(10, DATA_BASE + 0x400)
        + [lwz(11, 9, 4), lwz(12, 10, 4), lwz(13, 9, 12), lwz(14, 10, 12), mfctr(15)]
    )
    words, lpc = build_split_program(setup_dia, loop_dia, ep_dia)
    verify_case(
        "diamond-speedometer-lhau-sthu", words, lpc,
        ["r3", "r4", "r5", "r6", "r7", "r11", "r12", "r13", "r14", "r15", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["diamond"] >= 1 and r["bdnz"] >= 1
            and r["ctr_reg"] >= 1 and r["mem_loops"] >= 1 and r["refused_ra"] == 0
        ) or (_ for _ in ()).throw(AssertionError(f"diamond-speedometer report={r}")),
    )
    # Also verify NS_JIT_DIAMOND=0 rollback and NS_JIT_VERIFY=1 on diamond loop
    ref_d, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
    got_rb, log_rb = run_prog(
        binary, prefs, home, words, lpc, route="jit",
        extra_env={"NS_JIT_SELF_LOOP_DIAMOND": "0"},
    )
    assert_parity("diamond-rollback=0", ref_d, got_rb, ["r3", "r4", "r11", "r12", "r13", "r14", "r15", "cr"])
    rep_rb = parse_report(log_rb)
    if rep_rb["diamond"] != 0:
        raise AssertionError(f"diamond rollback=0 expected diamond=0, got {rep_rb}")
    got_dv, log_dv = run_prog(
        binary, prefs, home, words, lpc, route="jit",
        extra_env={"NS_JIT_VERIFY": "1"},
    )
    if "[VERIFY] DIVERGENCE" in log_dv:
        raise AssertionError(f"diamond NS_JIT_VERIFY=1 divergence:\n{log_dv[-2000:]}")
    assert_parity("diamond-verify=1", ref_d, got_dv, ["r3", "r4", "r11", "r12", "r13", "r14", "r15", "cr"])
    passed += 2

    # 14. Diamond forward-skip merging BEFORE bdnz + cross-page & backward-stride mem accesses
    # Tests: intermediate merge target_pc < branch_pc, forward 4K boundary crossing (0x0FF8->0x1008),
    # and backward 4K boundary crossing (0x1008->0x0FF8) inside one persistent diamond loop.
    setup_mid = load_u32(3, DATA_BASE + 0x0FF0) + load_u32(4, DATA_BASE + 0x1010)
    for k in range(8):
        setup_mid += [li(7, (k * 3 - 5) & 0xFFFF), stw(7, 3, k * 4), li(8, (k * 7 + 1) & 0xFFFF), stw(8, 4, -k * 4)]
    setup_mid += [li(8, 8), mtctr(8), li(9, 0)]
    loop_mid = [
        lwzu(5, 3, 4),
        lwzu(6, 4, -4),
        cmpw(0, 5, 6),
        bc(12, 1, 8),          # bgt cr0, +8 -> skip stwu (merge BEFORE add r9)
        stwu(5, 4, 0),
        add(9, 9, 6),          # intermediate merge point (< branch_pc)
        addi(9, 9, 1),
        bdnz(-28),
    ]
    ep_mid = load_u32(10, DATA_BASE + 0x1000) + [lwz(11, 10, 0), lwz(12, 10, 4), mfctr(13)]
    words, lpc = build_split_program(setup_mid, loop_mid, ep_mid)
    verify_case(
        "diamond-mid-merge-page-cross", words, lpc,
        ["r3", "r4", "r9", "r11", "r12", "r13", "cr"],
        expect_fn=lambda r: (
            r["blocks"] >= 1 and r["diamond"] >= 1 and r["ctr_reg"] >= 1 and r["refused_ra"] == 0
        ) or (_ for _ in ()).throw(AssertionError(f"diamond-mid-merge report={r}")),
    )

    # 15. NS_JIT_SELF_LOOP_SINK_CR=1 edge-case vectors:
    # Verify exact final CR (including XER[SO]=1, unsigned cmplw, signed cmpw/cmpwi,
    # op. Rc=1, SL_BDNZ_COND CTR-exit vs CR-exit, 8-GPR SL_BC, segmented diamond,
    # non-sinkable refusals, and iter-1 vs iter-N exits).
    so_setup = load_u32(28, 0x7FFFFFFF) + [li(29, 1), addo(28, 28, 29)]  # sets XER[SO]=1, OV=1

    def verify_sink_cr(name, setup, loop_words, regs, *, expect_sink=True,
                       epilogue=None, extra=None):
        nonlocal passed
        words, lpc = build_split_program(setup, loop_words, epilogue)
        ref, _ = run_prog(binary, prefs, home, words, lpc, route="interp")
        base_env = dict(extra or {})
        off_env = dict(base_env)
        off_env["NS_JIT_SELF_LOOP_SINK_CR"] = "0"
        got_off, log_off = run_prog(binary, prefs, home, words, lpc, route="jit", extra_env=off_env)
        assert_parity(f"{name}[sink=0]", ref, got_off, regs)
        if "sink_cr=" in log_off:
            raise AssertionError(f"{name}[sink=0]: unexpected sink_cr telemetry when disabled")
        on_env = dict(base_env)
        got_on, log_on = run_prog(binary, prefs, home, words, lpc, route="jit", extra_env=on_env)
        assert_parity(f"{name}[sink=1]", ref, got_on, regs)
        want_tag = " sink_cr=1" if expect_sink else " sink_cr=0"
        if want_tag not in log_on:
            raise AssertionError(f"{name}[sink=1]: expected '{want_tag}' in log:\n{log_on[-1500:]}")
        passed += 1

    # 15a. SL_BC signed cmpw (cr0 and cr3), iter 1 vs iter 100, SO=0 and SO=1
    for crf in (0, 3):
        bi_lt = crf * 4 + 0
        for iters in (1, 100):
            for with_so in (False, True):
                setup = (so_setup if with_so else []) + [
                    li(3, 0), li(4, iters), li(5, 0),
                    cmpwi(crf, 3, -1),  # pre-seed CR[crf] with GT (different from exit EQ)
                ]
                loop = [addi(3, 3, 1), add(5, 5, 3), cmpw(crf, 3, 4), bc(12, bi_lt, -12)]
                verify_sink_cr(
                    f"sink-sl_bc-cmpw-cr{crf}-n{iters}-so{int(with_so)}",
                    setup, loop, ["r3", "r4", "r5", "cr", "xer"], expect_sink=True,
                )

    # 15b. SL_BC signed cmpwi, iter 1 vs iter 80, SO=1
    for iters in (1, 80):
        setup = so_setup + [li(3, 0), li(5, 7)]
        loop = [addi(3, 3, 1), xor_op(5, 5, 3), cmpwi(2, 3, iters), bc(4, 2 * 4 + 2, -12)]  # bne cr2
        verify_sink_cr(
            f"sink-sl_bc-cmpwi-n{iters}-so1",
            setup, loop, ["r3", "r5", "cr", "xer"], expect_sink=True,
        )

    # 15c. SL_BC unsigned cmplw across 0x7FFFFFFF -> 0x80000000 boundary (signed vs unsigned differ!)
    for start_v, end_v in ((0x7FFFFFFF, 0x80000000), (0x7FFFFFE0, 0x80000020)):
        for with_so in (False, True):
            setup = (so_setup if with_so else []) + load_u32(3, start_v) + load_u32(4, end_v)
            loop = [addi(3, 3, 1), cmplw(1, 3, 4), bc(12, 1 * 4 + 0, -8)]  # blt cr1 (unsigned <)
            verify_sink_cr(
                f"sink-sl_bc-cmplw-{end_v-start_v}-so{int(with_so)}",
                setup, loop, ["r3", "r4", "cr", "xer"], expect_sink=True,
            )

    # 15d. SL_BC op. (Rc=1): addic. + bne (iter 1 vs N, SO=0/1), andi. + bne, add. + bne
    for iters in (1, 75):
        for with_so in (False, True):
            setup = (so_setup if with_so else []) + [li(3, iters), li(4, 0)]
            loop = [addi(4, 4, 3), addic_dot(3, 3, -1), bc(4, 2, -8)]  # bne cr0
            verify_sink_cr(
                f"sink-sl_bc-addic_dot-n{iters}-so{int(with_so)}",
                setup, loop, ["r3", "r4", "cr", "xer"], expect_sink=True,
            )
    setup_andi = so_setup + [li(3, 70), li(4, 0)]
    loop_andi = [addi(3, 3, -1), addi(4, 4, 1), andi_dot(5, 3, 0xFF), bc(4, 2, -12)]  # bne cr0
    verify_sink_cr("sink-sl_bc-andi_dot-so1", setup_andi, loop_andi, ["r3", "r4", "r5", "cr", "xer"])

    # 15e. addic. + bgt (GT on JIT_NZCV_RESULT_NZ cannot fuse -> must NOT sink, exact CR!)
    setup_gt = so_setup + [li(3, 10), li(4, 0)]
    loop_gt = [addi(4, 4, 1), addic_dot(3, 3, -1), bc(12, 1, -8)]  # bgt cr0
    verify_sink_cr("sink-refuse-addic_dot-bgt", setup_gt, loop_gt, ["r3", "r4", "cr", "xer"], expect_sink=False)

    # 15f. SL_BDNZ_COND: both CTR==0 exit (iter 1 and N) and CR-false exit (iter 1 and N), SO=1
    for ctr_init, limit in ((1, 100), (10, 100), (100, 1), (100, 10)):
        setup = so_setup + [li(3, 0), li(4, limit), li(5, ctr_init), mtctr(5)]
        loop = [addi(3, 3, 1), cmpw(0, 3, 4), bc(8, 0, -8)]  # bdnzt cr0.lt
        verify_sink_cr(
            f"sink-sl_bdnz_cond-ctr{ctr_init}-lim{limit}",
            setup, loop, ["r3", "r4", "r6", "cr", "xer"],
            epilogue=[mfctr(6)], expect_sink=True,
        )

    # 15g. 8-GPR SL_BC (no aux poll reg -> polls spcflags every iter, NZCV still live!)
    setup_8 = so_setup + [li(r, r) for r in range(3, 10)] + [li(10, 20)]
    loop_8 = [
        add(3, 3, 4), add(5, 5, 6), add(7, 7, 8), addi(9, 9, 1),
        cmpw(0, 9, 10), bc(12, 0, -20),
    ]
    verify_sink_cr(
        "sink-sl_bc-8gpr-so1", setup_8, loop_8,
        [f"r{r}" for r in range(3, 11)] + ["cr", "xer"], expect_sink=True,
    )

    # 15h. Segmented diamond SL_BC with NS_JIT_SELF_LOOP_SEGMENTED=1 + NS_JIT_SELF_LOOP_SINK_CR=1
    setup_seg = so_setup + load_u32(25, DATA_BASE) + [
        li(26, 0), li(22, 65), li(14, -65), li(4, 11), stw(4, 25, 0),
    ]
    middle_seg = [
        lwz(7, 25, 0), addi(8, 7, 1), addi(9, 8, 2), addi(10, 9, 3),
        stw(10, 25, 0), addic_dot(14, 14, 1),
    ]
    body_seg = [
        addi(5, 26, 1), addic_dot(6, 26, -32),
        bc(4, 0, 4 * (len(middle_seg) + 1)), *middle_seg,
        addi(26, 26, 1), addi(11, 26, 1), addi(12, 11, 2), cmpw(0, 26, 22),
    ]
    body_seg.append(bc(12, 0, -4 * len(body_seg)))
    verify_sink_cr(
        "sink-segmented-diamond", setup_seg, body_seg,
        [f"r{i}" for i in [*range(5, 15), 22, 25, 26]] + ["cr", "xer"],
        epilogue=[lwz(13, 25, 0)],
        extra={"NS_JIT_SELF_LOOP_SEGMENTED": "1"},
        expect_sink=True,
    )

    # 15i. Diamond where forward skip reads CR0 before any overwrite -> must NOT sink!
    setup_rd = [li(3, 0), li(4, 5), li(5, 0), cmpwi(0, 3, 0)]  # CR0=EQ before loop
    loop_rd = [
        bc(4, 2, 8),           # bne cr0, +8 -> reads CR0 from prev iter (or pre-loop)!
        addi(5, 5, 10),
        addi(3, 3, 1),
        cmpw(0, 3, 4),
        bc(12, 0, -16),        # blt cr0, loop_top (leaves CR0=LT on iter 0..3 -> skips addi r5!)
    ]
    verify_sink_cr(
        "sink-refuse-fwd-reads-prev-cr", setup_rd, loop_rd,
        ["r3", "r4", "r5", "cr"], expect_sink=False,
    )

    # 15j. Diamond where forward skip targets branch_pc (skips branch_idx-1) -> must NOT sink!
    setup_skipbr = [li(3, 0), li(4, 6), li(5, 0)]
    loop_skipbr = [
        addi(3, 3, 1),
        cmpwi(1, 3, 3),
        bc(12, 1 * 4 + 2, 12),  # beq cr1, +12 -> jumps directly to closing bc!
        addi(5, 5, 1),
        cmpw(0, 3, 4),
        bc(12, 0, -20),
    ]
    verify_sink_cr(
        "sink-refuse-fwd-targets-branch", setup_skipbr, loop_skipbr,
        ["r3", "r4", "r5", "cr"], expect_sink=False,
    )

    # 16. Track 3.2: mem_before_cr XLATE selftest + Required-RED mutants
    def run_sink_cr_mem_fixture(mutant=None, mode_val="trace"):
        env = os.environ.copy()
        for k in ("NS_HARNESS_BATCH", "NS_TEST_HEX_FILE", "NS_TEST_DATA_MMU"):
            env.pop(k, None)
        env.update({
            "NS_TEST_HEX": "60000000",
            "NS_TEST_JIT": "1",
            "NS_USE_JIT": "1",
            "NS_MACHINE": "newworld",
            "NS_M18_NK_SUPERVISOR": "1",
            "NS_M18_PAGED_MMU": "1",
            "NS_XLATE": "1",
            "NS_GUEST_DATA_MMU": "0",
            "NS_JIT_SELF_LOOP_SINK_CR": "1",
            "NS_JIT_SELF_LOOP_SINK_CR_MEM": mode_val,
            "NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM": "1",
            "SDL_VIDEODRIVER": "dummy",
        })
        if mutant:
            env["NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM_MUTANT"] = mutant
        else:
            env.pop("NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM_MUTANT", None)
        res = subprocess.run([str(BIN)], env=env, capture_output=True, text=True, timeout=60)
        return res.returncode, (res.stdout or "") + (res.stderr or "")

    expected_cases = (
        "iter0-dsi-lwz-cr0x0-so0",
        "iter0-dsi-lwz-cr0xC-so1",
        "iter0-dsi-lwz-cr0x5-so1",
        "iter0-dsi-stw-cr2x0-so1",
        "iter0-dsi-stw-cr2xC-so1",
        "iter3-dsi-lwz-cmpwi-cr0-so0",
        "iter3-dsi-lwz-cmpwi-cr0-so1",
        "iter3-dsi-lwz-cmpwi-cr7-so1",
        "iter3-dsi-lwz-cmplwi-cr1-so1",
        "iter3-dsi-lwz-add_dot-so1",
        "iter3-dsi-stw-cmpwi-cr2-so1",
        "iter3-rev-cancel-lwz-dsi",
        "iter3-rev-cancel-stw-dsi",
        "iter3-tlb-fastfill-served-loop",
        "normal-exit-add-dot-so1",
        "normal-exit-rev-cancel",
        "spcflags-bail-so0",
        "spcflags-bail-so1",
        "default-no-exec-counter",
    )
    rc, txt = run_sink_cr_mem_fixture(None, mode_val="trace")
    if rc != 0 or "[JIT-SL-SINK-CR-MEM] PASS\n" not in txt:
        raise AssertionError(f"sink_cr_mem fixture failed rc={rc}:\n{txt}")
    for cname in expected_cases:
        if f"[JIT-SL-SINK-CR-MEM] PASS case={cname}\n" not in txt:
            raise AssertionError(f"missing PASS for {cname}:\n{txt}")
    rep_m = re.search(
        r"\[JIT-SELF-LOOP\] REPORT .*?sink_cr_mem=(\d+) sink_cr_mem_exec=(\d+)",
        txt,
    )
    if not rep_m or int(rep_m.group(1)) <= 0 or int(rep_m.group(2)) <= 0:
        raise AssertionError(f"missing positive sink_cr_mem counters in REPORT:\n{txt}")
    passed += len(expected_cases)

    # Verify default mode (=1, no trace) omits sink_cr_mem_exec= in REPORT (no unreached zero printer).
    def_env = os.environ.copy()
    for k in ("NS_HARNESS_BATCH", "NS_TEST_HEX_FILE", "NS_TEST_DATA_MMU", "NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM", "NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM_MUTANT"):
        def_env.pop(k, None)
    def_env.update({
        "NS_TEST_HEX": "60000000",
        "NS_TEST_JIT": "1",
        "NS_USE_JIT": "1",
        "NS_JIT_SELF_LOOP_SINK_CR": "1",
        "NS_JIT_SELF_LOOP_SINK_CR_MEM": "1",
        "SDL_VIDEODRIVER": "dummy",
    })
    dres = subprocess.run([str(BIN)], env=def_env, capture_output=True, text=True, timeout=60)
    dtxt = (dres.stdout or "") + (dres.stderr or "")
    drep_m = re.search(r"\[JIT-SELF-LOOP\] REPORT [^\n]*\bsink_cr_mem=\d+", dtxt)
    if dres.returncode != 0 or "sink_cr_mem_exec=" in dtxt or not drep_m:
        raise AssertionError(f"default mode should print sink_cr_mem= and omit sink_cr_mem_exec=:\n{dtxt}")
    passed += 1

    mutants = (
        ("DROP_PREHEADER_SENTINEL", "mut-drop-sentinel-iter0-lwz-cr0x0"),
        ("DROP_SLOW_EXIT_MAT", "mut-drop-mat-iter3-lwz-dsi"),
        ("XLFH_MUT_FLAGS", "mut-xlfh-flags-iter3-lwz-dsi"),
    )
    for mut_name, mut_case in mutants:
        mrc, mtxt = run_sink_cr_mem_fixture(mut_name)
        if "[JIT-SL-SINK-CR-MEM] FAIL\n" not in mtxt or f"[JIT-SL-SINK-CR-MEM] FAIL case={mut_case}\n" not in mtxt:
            raise AssertionError(f"Required-RED mutant {mut_name} did not fail {mut_case}:\n{mtxt}")
        passed += 1

    print(f"SELF-LOOP-PERSIST PASS: cases={passed} failures=0")


if __name__ == "__main__":
    main()
