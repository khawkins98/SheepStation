#!/usr/bin/env python3
"""Verify Track B2: pinning r1 (SP) in W6 and r2 (TOC) in W7 across non-arena
PPC-to-PPC chains (NS_JIT_PIN_R1_R2, default OFF; only literal =1 enables).

Checks (asset-free, no boot):
1. Switch/default & opt-in receipt ([JIT-PIN-R1R2] armed=0 default=off / =0 / !=1,
   armed=1 on =1), plus unset matches =0 (unpinned) codegen.
2. AArch64 codegen check: preloads W6/W7 in prologue before chain_entry_start,
   eliminates RSTATE LDR/STR of r1/r2 across chained blocks (=1 vs =0/unset).
3. Chained non-arena blocks (b, bl/blr, bc, unpatched dispatcher exit) parity vs
   interpreter and =0 rollback.
4. Mid-block C calls & bridge returns (isync + icbi, mfmsr, scalar FP slow-call
   via ns_jit_fp_slow_tramp) preserving dirty r1/r2.
5. Self-loop reading/updating r1 and r2 alongside 8 other GPRs (r3..r10 -> 10 total
   GPRs): admitted (refused_ra=0) when =1, refused (refused_ra>=1) when =0.
6. C++ native fixture (NS_TEST_JIT_PIN_R1_R2=1):
   - XLATE slow-exit fault replay while r1/r2 are dirty in W6/W7 across chain.
   - Arena <-> non-arena boundary crossing via emit_ilk_ram_stub (arena_tramp).
7. ri_instructions microbenchmark (r1/r2 chained calls, NS_JIT_PIN_R1_R2=1 vs =0).
"""

import argparse
import os
from pathlib import Path
import re
import resource
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_BIN = ROOT / "src/Unix/SheepShaver"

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


def add(rd, ra, rb, rc=0):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266 << 1) | rc


def mr(ra, rs):
    return (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)


def lwz(rd, ra, simm):
    return (32 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def stw(rs, ra, simm):
    return (36 << 26) | (rs << 21) | (ra << 16) | (simm & 0xFFFF)


def stwu(rs, ra, simm):
    return (37 << 26) | (rs << 21) | (ra << 16) | (simm & 0xFFFF)


def cmpw(crf, ra, rb):
    return (31 << 26) | (crf << 23) | (ra << 16) | (rb << 11) | (0 << 1)


def cmpwi(crf, ra, simm):
    return (11 << 26) | (crf << 23) | (ra << 16) | (simm & 0xFFFF)


def b_rel(offset_bytes, lk=0):
    return (18 << 26) | (offset_bytes & 0x03FFFFFC) | lk


def bc(bo, bi, bd_bytes, lk=0):
    return (16 << 26) | (bo << 21) | (bi << 16) | (bd_bytes & 0xFFFC) | lk


def blr():
    return 0x4E800020


def mtctr(rs):
    return (31 << 26) | (rs << 21) | (9 << 16) | (467 << 1)


def bdnz(bd_bytes):
    return (16 << 26) | (16 << 21) | (0 << 16) | (bd_bytes & 0xFFFC)


def dcbf(ra, rb):
    return (31 << 26) | (0 << 21) | (ra << 16) | (rb << 11) | (86 << 1)


def icbi(ra, rb):
    return (31 << 26) | (0 << 21) | (ra << 16) | (rb << 11) | (982 << 1)


def isync():
    return (19 << 26) | (150 << 1)


def mfmsr(rd):
    return (31 << 26) | (rd << 21) | (83 << 1)


def lfd(fd, ra, simm):
    return (50 << 26) | (fd << 21) | (ra << 16) | (simm & 0xFFFF)


def fdivs(frd, fra, frb):
    return (59 << 26) | (frd << 21) | (fra << 16) | (frb << 11) | (18 << 1)


def stfd(frs, ra, simm):
    return (54 << 26) | (frs << 21) | (ra << 16) | (simm & 0xFFFF)


def load_u32(rd, val):
    hi = (val >> 16) & 0xFFFF
    lo = val & 0xFFFF
    return [lis(rd, hi), ori(rd, rd, lo)]


def parse_regdump(log):
    lines = [line for line in log.splitlines() if line.startswith("REGDUMP:")]
    if len(lines) != 1:
        raise AssertionError(f"expected 1 REGDUMP line, got {len(lines)}\n{log[-1500:]}")
    fields = {}
    for k, v in re.findall(r"\b([A-Z]+[0-9]*)=([0-9a-fA-F]+)\b", lines[0]):
        if k.startswith("GPR"):
            fields[f"r{int(k[3:])}"] = v.lower()
        elif k.startswith("FPR"):
            fields[f"f{int(k[3:])}"] = v.lower()
        else:
            fields[k.lower()] = v.lower()
    return fields


def assert_parity(name, ref, got, keys):
    diffs = []
    for k in keys:
        if ref.get(k) != got.get(k):
            diffs.append(f"{k}: interp={ref.get(k)} jit={got.get(k)}")
    if diffs:
        raise AssertionError(f"{name}: parity mismatch:\n  " + "\n  ".join(diffs))


def run_prog(binary, prefs, home, words, *, route="jit", dump_pcs=None, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env["NS_TEST_JIT"] = "1"
    if dump_pcs:
        env["NS_JIT_DUMP_ARM64"] = ",".join(f"{pc:08x}" for pc in dump_pcs)
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=60)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log[-3000:]}")
    return parse_regdump(log), log


def dump_arm64_words(log, pc):
    m = re.search(rf"\[JIT-DUMP-ARM64\] ppc={pc:08x}\.\.[0-9a-fA-F]+ .*?\(LE words\):\n((?:\s+\+[0-9a-fA-F]+:[0-9a-fA-F ]+\n)+)", log)
    if not m:
        raise AssertionError(f"missing [JIT-DUMP-ARM64] for pc={pc:08x}\n{log[-2000:]}")
    words = []
    for line in m.group(1).splitlines():
        if ":" in line:
            words.extend(int(w, 16) for w in line.split(":", 1)[1].split())
    return words


def normalise_a64_words(words):
    """Mask ASLR-dependent MOVN/MOVZ/MOVK/B/BL/ADR/ADRP immediates for run-to-run comparison."""
    out = []
    prev_adrp_rd = None
    for w in words:
        w &= 0xFFFFFFFF
        if (w & 0x1F800000) == 0x12800000:
            out.append(w & ~(0xFFFF << 5))
            prev_adrp_rd = None
        elif (w & 0x7C000000) == 0x14000000:
            out.append(w & 0xFC000000)
            prev_adrp_rd = None
        elif (w & 0x1F000000) == 0x10000000:
            is_adrp = (w & 0x80000000) != 0
            out.append(w & 0x9F00001F)
            prev_adrp_rd = (w & 0x1F) if is_adrp else None
        elif prev_adrp_rd is not None and ((w >> 5) & 0x1F) == prev_adrp_rd and (
            (w & 0xFFC00000) == 0x91000000 or (w & 0x3B000000) == 0x39000000
        ):
            out.append(w & ~(0xFFF << 10))
            prev_adrp_rd = None
        else:
            out.append(w)
            prev_adrp_rd = None
    return out


def decode_rstate_ldr_str(words):
    """Return list of (kind 'ldr'|'str', rt, offset_bytes) accessing [x20, #imm]."""
    out = []
    for w in words:
        # LDR Wt, [X20, #imm12*4]: 0xB9400000 | (imm12<<10) | (20<<5) | rt
        # STR Wt, [X20, #imm12*4]: 0xB9000000 | (imm12<<10) | (20<<5) | rt
        if (w & 0xFFC003E0) == 0xB9400280:
            imm = ((w >> 10) & 0xFFF) * 4
            out.append(("ldr", w & 31, imm))
        elif (w & 0xFFC003E0) == 0xB9000280:
            imm = ((w >> 10) & 0xFFF) * 4
            out.append(("str", w & 31, imm))
    return out


def parse_self_loop_report(log):
    m = re.search(
        r"\[JIT-SELF-LOOP\] REPORT armed=(-?\d+) blocks=(\d+) bdnz=(\d+) bc=(\d+) "
        r"bdnzc=(\d+) ctr_reg=(\d+) poll_reg=(\d+) mem_loops=(\d+) "
        r"refused_ra=(\d+) refused_regs=(\d+)",
        log,
    )
    if not m:
        raise AssertionError(f"missing [JIT-SELF-LOOP] REPORT in log:\n{log[-2000:]}")
    return {
        "armed": int(m.group(1)),
        "blocks": int(m.group(2)),
        "refused_ra": int(m.group(9)),
        "refused_regs": int(m.group(10)),
    }


def measure_child_ri_instructions(binary, prefs, home, words, extra_env):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_JIT="1",
    )
    env.update(extra_env)
    proc = subprocess.run(["/usr/bin/time", "-l", str(binary), "--config", str(prefs)],
                          env=env, capture_output=True, text=True, timeout=60)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0:
        raise RuntimeError(f"bench failed rc={proc.returncode}\n{log[-2000:]}")
    m = re.search(r"(\d+)\s+instructions retired", log)
    if not m:
        raise AssertionError(f"missing 'instructions retired' in /usr/bin/time -l:\n{log[-1000:]}")
    return int(m.group(1)), log


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=DEFAULT_BIN)
    ap.add_argument("--output", type=Path)
    args = ap.parse_args()
    binary = args.binary.resolve()

    out = args.output or Path(tempfile.mkdtemp(prefix="pin-r1-r2-"))
    out.mkdir(parents=True, exist_ok=True)
    prefs = out / "private.prefs"
    prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    home = out / "home"
    home.mkdir(exist_ok=True)

    passed = 0

    # 1. Switch / default-off / literal-1 opt-in receipt
    for env_val, expect_armed, expect_src in (
        (None, 0, "default=off"),
        ("0", 0, "env"),
        ("2", 0, "env"),
        ("true", 0, "env"),
        ("1", 1, "env"),
    ):
        extra = {} if env_val is None else {"NS_JIT_PIN_R1_R2": env_val}
        _, log = run_prog(binary, prefs, home, [li(3, 1), 0], extra_env=extra)
        want = f"[JIT-PIN-R1R2] armed={expect_armed} (NS_JIT_PIN_R1_R2; {expect_src})"
        if want not in log:
            raise AssertionError(f"switch check env={env_val}: missing '{want}'\n{log[-1000:]}")
        passed += 1
    print("pin-r1-r2 switch/default-off/opt-in: PASS (unset->0, 0->0, non-1->0, 1->1)")

    # 2. Chained non-arena blocks parity + AArch64 codegen check
    # Layout:
    #   B0 (START): seed r1=DATA_BASE+0x400, r2=DATA_BASE+0x800, stw data at r2, b B1
    #   0x00000000
    #   B1 (pc_b1): stwu r1, -32(r1); lwz r3, 0(r2); addi r1, r1, 16; b B2
    #   0x00000000
    #   B2 (pc_b2): lwz r4, 4(r2); stw r4, 0(r1); addi r1, r1, 16; mr r5, r1; mr r6, r2; 0x00000000
    b0 = (
        load_u32(1, DATA_BASE + 0x400)
        + load_u32(2, DATA_BASE + 0x800)
        + load_u32(7, 0xCAFE1111)
        + [stw(7, 2, 0)]
        + load_u32(8, 0xBEEF2222)
        + [stw(8, 2, 4), b_rel(8), 0]
    )
    pc_b1 = START + len(b0) * 4
    b1 = [stwu(1, 1, -32), lwz(3, 2, 0), addi(1, 1, 16), b_rel(8), 0]
    pc_b2 = START + (len(b0) + len(b1)) * 4
    b2 = [lwz(4, 2, 4), stw(4, 1, 0), addi(1, 1, 16), mr(5, 1), mr(6, 2), lwz(9, 1, -32), lwz(10, 1, -16), 0]
    words_chain = b0 + b1 + b2

    ref, _ = run_prog(binary, prefs, home, words_chain, route="interp")
    got_unset, log_unset = run_prog(binary, prefs, home, words_chain, dump_pcs=[pc_b1, pc_b2])
    got_off, log_off = run_prog(binary, prefs, home, words_chain, dump_pcs=[pc_b1, pc_b2],
                                extra_env={"NS_JIT_PIN_R1_R2": "0"})
    got_on, log_on = run_prog(binary, prefs, home, words_chain, dump_pcs=[pc_b1, pc_b2],
                              extra_env={"NS_JIT_PIN_R1_R2": "1"})
    keys_chain = [f"r{i}" for i in (1, 2, 3, 4, 5, 6, 9, 10)]
    assert_parity("chained-r1-r2[unset]", ref, got_unset, keys_chain)
    assert_parity("chained-r1-r2[=0]", ref, got_off, keys_chain)
    assert_parity("chained-r1-r2[=1]", ref, got_on, keys_chain)

    # Verify codegen in =1 vs =0 (and unset == =0):
    # In =1: pc_b1 prologue preloads W6 (off 4) & W7 (off 8); hot body of pc_b1 before the
    # chain epilogue has zero LDR/STR to RSTATE off 4/8; in =0/unset, RSTATE off 4/8 appears in body/exit via x21..x28.
    w_b1_on = dump_arm64_words(log_on, pc_b1)
    w_b1_off = dump_arm64_words(log_off, pc_b1)
    w_b1_unset = dump_arm64_words(log_unset, pc_b1)
    if normalise_a64_words(w_b1_unset) != normalise_a64_words(w_b1_off):
        raise AssertionError(f"default unset codegen diverged from NS_JIT_PIN_R1_R2=0: unset={w_b1_unset} off={w_b1_off}")
    accs_on = decode_rstate_ldr_str(w_b1_on)
    accs_off = decode_rstate_ldr_str(w_b1_off)
    # Prologue preload: first two rstate accesses in pc_b1 under =1 must be LDR W6 [x20,#4] and LDR W7 [x20,#8]
    if ("ldr", 6, 4) not in accs_on[:2] or ("ldr", 7, 8) not in accs_on[:2]:
        raise AssertionError(f"codegen=1: expected prologue LDR W6/W7 preloads, got {accs_on}")
    # Under =1, no GPR slot in x21..x28 should ever LDR or STR PPCR_GPR(1) or PPCR_GPR(2)
    if any(rt in range(21, 29) and off in (4, 8) for _, rt, off in accs_on):
        raise AssertionError(f"codegen=1: unexpected x21..x28 r1/r2 RSTATE access in {accs_on}")
    # Under =1, only cold exit tails (after the first PPCR_PC store, off=1052) store W6/W7
    first_pc_store_idx = next(i for i, a in enumerate(accs_on) if a[0] == "str" and a[2] == 1052)
    hot_body_accs = accs_on[2:first_pc_store_idx]
    if any(off in (4, 8) for _, _, off in hot_body_accs):
        raise AssertionError(f"codegen=1: unexpected r1/r2 RSTATE access in hot body: {hot_body_accs} (all={accs_on})")
    str_w6 = [a for a in accs_on[first_pc_store_idx:] if a == ("str", 6, 4)]
    str_w7 = [a for a in accs_on[first_pc_store_idx:] if a == ("str", 7, 8)]
    # Zero inline STR W6/W7 in both the chained epilogue (B s_epilogue_post2728_r1r2_stub)
    # and the OOL entry-poll cold tail (B s_bare_epilogue_r1r2_stub).
    if len(str_w6) != 0 or len(str_w7) != 0 or (w_b1_on[-1] & 0xFC000000) != 0x14000000 or (w_b1_on[-5] & 0xFC000000) != 0x14000000:
        raise AssertionError(f"codegen=1: expected 0 inline epilogue STR W6/W7 + shared stub branches, got {accs_on}, tail5={[hex(w) for w in w_b1_on[-5:]]}")
    # Under =0 (negative control): x21..x28 must load/store PPCR_GPR(1)/PPCR_GPR(2)
    if not any(rt in range(21, 29) and off == 4 for _, rt, off in accs_off):
        raise AssertionError(f"codegen=0 rollback failed to restore x21..x28 r1 access: {accs_off}")
    passed += 1
    print(f"pin-r1-r2 chained + codegen (=1 vs =0 rollback): PASS (words b1 on={len(w_b1_on)} off={len(w_b1_off)})")

    # 3. bl + blr + bc call/return chain sharing r1/r2
    # Main calls callee 5 times; callee updates stack r1 (stwu/addi) and reads TOC r2.
    # Setup: r1=DATA_BASE+0x600, r2=DATA_BASE+0x900, r20=0 (sum), r21=5 (limit), r22=0 (i)
    pre_call = (
        load_u32(1, DATA_BASE + 0x600)
        + load_u32(2, DATA_BASE + 0x900)
        + load_u32(7, 0x00001000)
        + [stw(7, 2, 0), li(20, 0), li(21, 5), li(22, 0), b_rel(8), 0]
    )
    # Loop header at loop_pc:
    loop_pc = START + len(pre_call) * 4
    # cmpw cr0, r22, r21; bge cr0, done (+24 bytes = 6 insns)
    # addi r22, r22, 1; bl callee (+20 bytes -> past 0x00000000); mr r23, r1; b loop_pc
    loop_body = [
        cmpw(0, 22, 21),
        bc(12, 1, 24),   # bge? wait: bi=0 LT, BO=4 (branch if false -> bge)
        addi(22, 22, 1),
        b_rel(20, lk=1), # bl callee
        mr(23, 1),
        b_rel(-20),      # b loop_pc
    ]
    # Replace index 1 with actual bge (BO=4, BI=0 -> branch if CR0.LT == 0) to exit_pc (loop_pc + 24)
    loop_body[1] = bc(4, 0, 20)
    exit_pc = loop_pc + len(loop_body) * 4
    # After loop: mr r24, r1; mr r25, r2; 0x00000000; 0x00000000 (gap for callee)
    after_loop = [mr(24, 1), mr(25, 2), 0, 0]
    # Callee: stwu r1, -32(r1); lwz r3, 0(r2); addi r3, r3, 1; stw r3, 0(r2); add r20, r20, r3; addi r1, r1, 32; addi r2, r2, 0; blr
    callee = [stwu(1, 1, -32), lwz(3, 2, 0), addi(3, 3, 1), stw(3, 2, 0), add(20, 20, 3), addi(1, 1, 32), blr(), 0]
    # Fix bl offset from loop_pc + 12 -> loop_pc + len(loop_body)*4 + len(after_loop)*4
    bl_from = loop_pc + 12
    callee_pc = START + (len(pre_call) + len(loop_body) + len(after_loop)) * 4
    loop_body[3] = b_rel(callee_pc - bl_from, lk=1)
    words_call = pre_call + loop_body + after_loop + callee

    ref, _ = run_prog(binary, prefs, home, words_call, route="interp")
    got_off, _ = run_prog(binary, prefs, home, words_call, extra_env={"NS_JIT_PIN_R1_R2": "0"})
    got_on, _ = run_prog(binary, prefs, home, words_call, extra_env={"NS_JIT_PIN_R1_R2": "1"})
    assert_parity("bl-blr-chain[=0]", ref, got_off, ["r1", "r2", "r20", "r22", "r23", "r24", "r25"])
    assert_parity("bl-blr-chain[=1]", ref, got_on, ["r1", "r2", "r20", "r22", "r23", "r24", "r25"])
    got_ic, log_ic = run_prog(binary, prefs, home, words_call,
                              extra_env={"NS_JIT_PIN_R1_R2": "1", "NS_ICOUNT_EXACT": "verify"})
    assert_parity("bl-blr-chain[=1,icount=verify]", ref, got_ic, ["r1", "r2", "r20", "r22", "r23", "r24", "r25"])
    if "ICOUNT" in log_ic and "FAIL" in log_ic:
        raise AssertionError(f"NS_ICOUNT_EXACT=verify failed:\n{log_ic[-1500:]}")
    passed += 1
    print("pin-r1-r2 bl/blr/bc chain parity + icount verify: PASS")

    # 4. Mid-block C call / isync (+ icbi) / mfmsr / FP slow-call flush + reload parity
    # Seed non-empty cache_range via dcbf+icbi on a data word, mutate r1/r2, run isync,
    # execute mfmsr, execute fdivs with 0.0 / 0.0 (NaN -> ns_jit_fp_slow_tramp), then read r1/r2.
    words_mid = (
        load_u32(1, DATA_BASE + 0x500)
        + load_u32(2, DATA_BASE + 0xA00)
        + load_u32(8, DATA_BASE + 0xB00)
        + [
            li(9, 0),
            stw(9, 8, 0),
            stw(9, 8, 4), # 0.0 double at DATA_BASE+0xB00
            lfd(1, 8, 0),
            lfd(2, 8, 0),
            addi(1, 1, -48),
            addi(2, 2, 24),
            dcbf(0, 8),
            icbi(0, 8),
            isync(),         # non-empty cache_range -> C call execute_isync -> must reload W6/W7!
            addi(1, 1, 16),
            addi(2, 2, 8),
            mfmsr(10),
            fdivs(3, 1, 2),  # 0.0 / 0.0 NaN -> ns_jit_fp_slow_tramp -> must preserve W6/W7!
            stfd(3, 8, 8),
            mr(11, 1),
            mr(12, 2),
            0,
        ]
    )
    ref, _ = run_prog(binary, prefs, home, words_mid, route="interp")
    got_off, _ = run_prog(binary, prefs, home, words_mid, extra_env={"NS_JIT_PIN_R1_R2": "0"})
    got_on, _ = run_prog(binary, prefs, home, words_mid, extra_env={"NS_JIT_PIN_R1_R2": "1"})
    assert_parity("midblock-isync-mfmsr-fpslow[=0]", ref, got_off, ["r1", "r2", "r10", "r11", "r12", "f3", "fpscr"])
    assert_parity("midblock-isync-mfmsr-fpslow[=1]", ref, got_on, ["r1", "r2", "r10", "r11", "r12", "f3", "fpscr"])
    passed += 1
    print("pin-r1-r2 mid-block isync/icbi/mfmsr/fp-slow parity: PASS")

    # 5. Self-loop reading/updating r1 and r2 alongside 8 other GPRs (r3..r10 = 10 GPRs total)
    setup_sl = (
        load_u32(1, DATA_BASE + 0x700)
        + load_u32(2, DATA_BASE + 0xB80)
        + [stw(r, 2, 0) for r in [12]]
        + [li(r, r) for r in range(3, 11)]
        + [li(11, 16), mtctr(11), b_rel(8), 0]
    )
    loop_sl_pc = START + len(setup_sl) * 4
    # Touches r1, r2, r3..r10 (10 distinct GPRs!).
    # Under =1: r1 in W6, r2 in W7, r3..r10 occupy x21..x28 (8 slots) -> ADMITTED!
    # Under =0: 10 GPRs > RA_NUM_REGS (8) -> REFUSED (refused_ra=1)!
    body_sl = [
        addi(1, 1, 4),
        lwz(3, 2, 0),
        add(3, 3, 4),
        add(5, 5, 6),
        add(7, 7, 8),
        add(9, 9, 10),
        add(10, 10, 1),
        add(4, 4, 2),
        bdnz(-32),
        0,
    ]
    words_sl = setup_sl + body_sl
    ref, _ = run_prog(binary, prefs, home, words_sl, route="interp")
    got_off, log_sl_off = run_prog(binary, prefs, home, words_sl, extra_env={"NS_JIT_PIN_R1_R2": "0"})
    got_on, log_sl_on = run_prog(binary, prefs, home, words_sl, extra_env={"NS_JIT_PIN_R1_R2": "1"})
    keys_sl = [f"r{r}" for r in range(1, 11)]
    assert_parity("self-loop-10gpr[=0]", ref, got_off, keys_sl)
    assert_parity("self-loop-10gpr[=1]", ref, got_on, keys_sl)
    rep_on = parse_self_loop_report(log_sl_on)
    rep_off = parse_self_loop_report(log_sl_off)
    if rep_on["blocks"] < 1 or rep_on["refused_ra"] != 0 or rep_on["refused_regs"] != 0:
        raise AssertionError(f"self-loop 10-GPR (=1) expected admission with refused_regs=0, got {rep_on}")
    if rep_off["refused_regs"] < 1:
        raise AssertionError(f"self-loop 10-GPR (=0) expected refused_regs>=1 negative control, got {rep_off}")
    passed += 1
    print(f"pin-r1-r2 self-loop 10-GPR capacity: PASS (on={rep_on}, off={rep_off})")

    # 6. C++ native fixture (NS_TEST_JIT_PIN_R1_R2=1 + NS_TEST_JIT_PIN_R1_R2_MMU=1)
    _, log_fx = run_prog(binary, prefs, home, [0x60000000],
                         extra_env={"NS_TEST_JIT_PIN_R1_R2": "1", "NS_JIT_PIN_R1_R2": "1"})
    if "[JIT-PIN-R1R2-SELFTEST] PASS\n" not in log_fx:
        raise AssertionError(f"C++ fixture failed:\n{log_fx[-2500:]}")
    for c in (
        "xlate-slow-exit-dirty-r1-r2",
        "arena-nonarena-boundary",
        "rev-cancel-r1-r2-slow-exit",
        "stub-exits-blr-bclr-entry-poll",
        "rev-cancel-split-r1-r2",
        "lmw-r1-ra-keep-dsi",
        "lmw-r2-ra-keep-dsi",
    ):
        if f"[JIT-PIN-R1R2-SELFTEST] case={c} PASS" not in log_fx:
            raise AssertionError(f"C++ fixture missing PASS for {c}:\n{log_fx[-2500:]}")
    _, log_mmu = run_prog(binary, prefs, home, [0x60000000],
                          extra_env={
                              "NS_USE_JIT": "1",
                              "NS_MACHINE": "newworld",
                              "NS_M18_NK_SUPERVISOR": "1",
                              "NS_M18_PAGED_MMU": "1",
                              "NS_XLATE": "1",
                              "NS_GUEST_DATA_MMU": "1",
                              "NS_TEST_JIT_PIN_R1_R2_MMU": "1",
                              "SDL_VIDEODRIVER": "dummy",
                          })
    if "[JIT-PIN-R1R2-MMU-SELFTEST] PASS\n" not in log_mmu:
        raise AssertionError(f"C++ real-PTE MMU fixture failed:\n{log_mmu[-2500:]}")
    for c in (
        "lmw-r1-straddle-dsi",
        "lmw-r2-straddle-dsi",
        "lmw-r1-ra-straddle-dsi",
        "lmw-r2-ra-straddle-dsi",
        "lmw-r1-nomulti-dsi",
        "lmw-r2-nomulti-dsi",
        "lmw-r1-ra-nomulti-dsi",
        "lmw-r2-ra-nomulti-dsi",
        "lmw-r3-ra12-nomulti-dsi",
        "lmw-r1-hit-multi",
        "lmw-r1-hit-nomulti",
    ):
        if f"[JIT-PIN-R1R2-MMU-SELFTEST] case={c} PASS" not in log_mmu:
            raise AssertionError(f"C++ real-PTE MMU fixture missing PASS for {c}:\n{log_mmu[-2500:]}")
    passed += 5
    print("pin-r1-r2 C++ native + real-PTE MMU fixtures: PASS")

    # 7. Microbenchmark: chained r1/r2 blocks (4M iterations across 3 chained blocks per iter)
    # Measures ri_instructions (=1 vs =0) with clean r1/r2 parity.
    # Setup: r1=DATA_BASE+0x800, r2=DATA_BASE+0xC00, r20=4000000, r21=0
    bm_pre = (
        load_u32(1, DATA_BASE + 0x800)
        + load_u32(2, DATA_BASE + 0xC00)
        + load_u32(7, 42)
        + [stw(7, 2, 0)]
        + load_u32(20, 4000000)
        + [li(21, 0), b_rel(8), 0]
    )
    bm_b1 = START + len(bm_pre) * 4
    bm_1 = [stwu(1, 1, -16), addi(2, 2, 4), b_rel(8), 0]
    bm_2 = [lwz(3, 2, -4), addi(1, 1, 16), b_rel(8), 0]
    bm_3 = [addi(2, 2, -4), addi(21, 21, 1), cmpw(0, 21, 20), bc(12, 0, -(len(bm_1) + len(bm_2) + 3) * 4), 0]
    words_bm = bm_pre + bm_1 + bm_2 + bm_3

    # Check parity once first
    g_bm_off, _ = run_prog(binary, prefs, home, words_bm, extra_env={"NS_JIT_PIN_R1_R2": "0"})
    g_bm_on, _ = run_prog(binary, prefs, home, words_bm, extra_env={"NS_JIT_PIN_R1_R2": "1"})
    assert_parity("microbench-chain", g_bm_off, g_bm_on, ["r1", "r2", "r3", "r21"])

    # Best-of-3 ri_instructions for noise control
    ri_off = min(measure_child_ri_instructions(binary, prefs, home, words_bm, {"NS_JIT_PIN_R1_R2": "0"})[0]
                 for _ in range(3))
    ri_on = min(measure_child_ri_instructions(binary, prefs, home, words_bm, {"NS_JIT_PIN_R1_R2": "1"})[0]
                for _ in range(3))
    delta = ri_off - ri_on
    pct = 100.0 * delta / ri_off if ri_off else 0.0
    if ri_on >= ri_off:
        raise AssertionError(f"microbench regression: ri_on={ri_on} >= ri_off={ri_off}")
    passed += 1
    print(f"pin-r1-r2 microbench (4M x 3-block r1/r2 chain): ri_off={ri_off} ri_on={ri_on} saved={delta} ({pct:.2f}%)")
    print(f"PIN-R1-R2 PASS: cases={passed} failures=0")


if __name__ == "__main__":
    main()
