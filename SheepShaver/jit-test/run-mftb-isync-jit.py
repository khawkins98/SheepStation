#!/usr/bin/env python3
"""Verify Wave 5 Phase 5B native mftb/mftbu + isync fast-skip vs non-empty cache_range SMC.

Checks:
1. isync inline fast-skip (cache_range.start == cache_range.end):
   - exact GPR/CR parity vs interpreter and NS_JIT_ISYNC_FAST=0 rollback,
   - [JIT-SELF-LOOP] REPORT isync_fast >= 2, isync_cold == 0 when armed,
   - ARM64 dump confirms inline LDP+EOR+CBNZ (0xA9404610, 0xCA110210),
   - zero divergences under NS_JIT_VERIFY=1.
2. isync non-empty cache_range cold-exit SMC invalidation:
   - icbi + isync overwrites live target function and invalidates cached JIT block,
   - icbi at EA == 0 (cache_range.start == 0, cache_range.end == 32) takes isync cold exit
     rather than treating start == 0 as empty,
   - [JIT-SELF-LOOP] REPORT isync_cold >= 1.
3. mftb (TBR=268) + mftbu (TBR=269) native trampoline lowering:
   - exact TBU / XER[CA] / CR0 / FPR / VR parity vs interpreter and NS_JIT_MFTB=0 rollback,
   - live NZCV (CR0 + XER[CA]) and FPR/VR preserved across pk_guest_tb() call,
   - monotonicity (tb2 >= tb1 > 0), mftb_sites >= 3 (and 0 under NS_JIT_MFTB=0),
   - zero divergences under NS_JIT_VERIFY=1 for mftbu + XER[CA]/CR0/FPR/VR.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"

START = 0x10004000
DATA = 0x10010000


def li(rd, simm):
    return (14 << 26) | (rd << 21) | (simm & 0xFFFF)


def lis(rd, simm):
    return (15 << 26) | (rd << 21) | (simm & 0xFFFF)


def ori(ra, rs, uimm):
    return (24 << 26) | (rs << 21) | (ra << 16) | (uimm & 0xFFFF)


def addi(rd, ra, simm):
    return (14 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def addic(rd, ra, simm):
    return (12 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def addze(rd, ra):
    return (31 << 26) | (rd << 21) | (ra << 16) | (202 << 1)


def cmpwi(crf, ra, simm):
    return (11 << 26) | (crf << 23) | (ra << 16) | (simm & 0xFFFF)


def stw(rs, ra, d):
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def lwz(rd, ra, d):
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lfs(fd, ra, d):
    return (48 << 26) | (fd << 21) | (ra << 16) | (d & 0xFFFF)


def stfs(fs, ra, d):
    return (52 << 26) | (fs << 21) | (ra << 16) | (d & 0xFFFF)


def fadd(fd, fa, fb):
    return (63 << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (21 << 1)


def vspltisw(vd, simm5):
    return (4 << 26) | (vd << 21) | ((simm5 & 0x1F) << 16) | 908


def vadduwm(vd, va, vb):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | 128


def mftb(rd, tbr=268):
    tbr_enc = ((tbr & 0x1F) << 5) | ((tbr >> 5) & 0x1F)
    return (31 << 26) | (rd << 21) | (tbr_enc << 11) | (371 << 1)


def mftbu(rd):
    return mftb(rd, 269)


def isync():
    return (19 << 26) | (150 << 1)


def sync():
    return (31 << 26) | (598 << 1)


def dcbst(ra, rb):
    return (31 << 26) | (ra << 16) | (rb << 11) | (54 << 1)


def icbi(ra, rb):
    return (31 << 26) | (ra << 16) | (rb << 11) | (982 << 1)


def b_rel(li_bytes, lk=0):
    return (18 << 26) | (li_bytes & 0x03FFFFFC) | lk


def bc(bo, bi, bd_bytes):
    return (16 << 26) | (bo << 21) | (bi << 16) | (bd_bytes & 0xFFFC)


def blr():
    return 0x4E800020


def load_u32(rd, val):
    return [lis(rd, (val >> 16) & 0xFFFF), ori(rd, rd, val & 0xFFFF)]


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


def run_prog(binary, prefs, home, words, *, route="jit", dump_pc=None, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env["NS_TEST_JIT"] = "1"
        if dump_pc is not None:
            env["NS_JIT_DUMP_ARM64"] = f"{dump_pc:08x}"
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=30)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    return parse_regdump(log), log


def parse_tail_counters(log):
    m = re.search(
        r"\[JIT-SELF-LOOP\] REPORT .*?"
        r"mftb_sites=(\d+) isync_fast=(\d+) isync_cold=(\d+)(?: mftb_pair=(\d+))?",
        log,
    )
    if not m:
        raise AssertionError(f"missing mftb/isync counters in [JIT-SELF-LOOP] REPORT:\n{log[-2000:]}")
    return {
        "mftb_sites": int(m.group(1)),
        "isync_fast": int(m.group(2)),
        "isync_cold": int(m.group(3)),
        "mftb_pair": int(m.group(4)) if m.group(4) is not None else 0,
    }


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
    raise AssertionError(f"missing ARM64 dump for {site_pc:08x}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=BIN)
    args = ap.parse_args()
    binary = args.binary.resolve()

    out = Path(tempfile.mkdtemp(prefix="mftb-isync-jit-"))
    prefs = out / "private.prefs"
    prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    home = out / "home"
    home.mkdir()

    # 1. isync inline fast-skip (empty cache_range) + rollback + codegen + NS_JIT_VERIFY=1
    w_isync = [
        li(3, 10),
        isync(),
        addi(3, 3, 32),
        isync(),
        cmpwi(0, 3, 42),
        bc(4, 2, 12),   # bne cr0, +12
        li(4, 0x123),
        b_rel(8),
        li(4, 0x999),
        0x00000000,
    ]
    ref_i, _ = run_prog(binary, prefs, home, w_isync, route="interp")
    on_i, log_on_i = run_prog(binary, prefs, home, w_isync, route="jit", dump_pc=START)
    off_i, log_off_i = run_prog(
        binary, prefs, home, w_isync, route="jit", extra_env={"NS_JIT_ISYNC_FAST": "0"}
    )
    ver_i, log_ver_i = run_prog(
        binary, prefs, home, w_isync, route="jit", extra_env={"NS_JIT_VERIFY": "1"}
    )
    for tag, got in (("on", on_i), ("off", off_i), ("verify", ver_i)):
        for k in ("r3", "r4", "cr"):
            if ref_i[k] != got[k]:
                raise AssertionError(f"isync-empty ({tag}) mismatch on {k}: {ref_i[k]} vs {got[k]}")
    if "[VERIFY] DIVERGENCE" in log_ver_i:
        raise AssertionError(f"isync-empty NS_JIT_VERIFY=1 divergence:\n{log_ver_i[-2000:]}")
    cnt_on_i = parse_tail_counters(log_on_i)
    cnt_off_i = parse_tail_counters(log_off_i)
    if cnt_on_i["isync_fast"] < 2 or cnt_on_i["isync_cold"] != 0:
        raise AssertionError(f"isync-empty expected fast>=2,cold=0; got {cnt_on_i}")
    if cnt_off_i["isync_fast"] != 0:
        raise AssertionError(f"isync-empty rollback expected fast=0; got {cnt_off_i}")
    a64_i = dump_arm64_words(log_on_i, START)
    if 0xA9404610 not in a64_i or 0xCA110210 not in a64_i:
        raise AssertionError(f"isync-empty ARM64 dump missing LDP+EOR check: {[hex(x) for x in a64_i]}")
    print(f"PASS isync-empty: fast={cnt_on_i['isync_fast']} cold={cnt_on_i['isync_cold']} r4={on_i['r4']}")

    # 2. Non-empty cache_range SMC invalidation (icbi + isync) AND ea == 0 corner case
    p = []
    p.append(None)  # 0: bl target
    p.append(addi(5, 3, 0))
    p += [0, 0]     # 2, 3: load_u32(4, target_pc)
    p += load_u32(8, li(3, 0x2222))
    p += [stw(8, 4, 0), dcbst(0, 4), sync(), icbi(0, 4), isync()]
    bl2_idx = len(p)
    p.append(None)  # bl2_idx: bl target
    p += [addi(6, 3, 0), li(9, 0), icbi(0, 9), isync(), li(7, 0x77), b_rel(12)]
    target_idx = len(p)
    target_pc = START + target_idx * 4
    p[2], p[3] = load_u32(4, target_pc)
    p[0] = b_rel((target_idx - 0) * 4, lk=1)
    p[bl2_idx] = b_rel((target_idx - bl2_idx) * 4, lk=1)
    p += [li(3, 0x1111), blr(), 0x00000000]

    ref_s, _ = run_prog(binary, prefs, home, p, route="interp")
    on_s, log_on_s = run_prog(binary, prefs, home, p, route="jit")
    off_s, _ = run_prog(binary, prefs, home, p, route="jit", extra_env={"NS_JIT_ISYNC_FAST": "0"})
    for tag, got in (("on", on_s), ("off", off_s)):
        for k in ("r5", "r6", "r7"):
            if ref_s[k] != got[k]:
                raise AssertionError(f"isync-smc ({tag}) mismatch on {k}: {ref_s[k]} vs {got[k]}")
    if on_s["r5"] != "00001111" or on_s["r6"] != "00002222" or on_s["r7"] != "00000077":
        raise AssertionError(f"isync-smc unexpected values: {on_s}")
    cnt_s = parse_tail_counters(log_on_s)
    if cnt_s["isync_cold"] < 2:
        raise AssertionError(f"isync-smc expected >=2 cold exits (incl. ea=0), got {cnt_s}")
    print(f"PASS isync-smc: r5={on_s['r5']} r6={on_s['r6']} r7={on_s['r7']} cold={cnt_s['isync_cold']}")

    # 3. mftb (268) / mftbu (269) + CR0 + XER[CA] + FPR + VR preservation + rollback + NS_JIT_VERIFY=1
    w_tb = (
        load_u32(10, DATA)
        + load_u32(11, 0x3FC00000)  # 1.5f
        + [stw(11, 10, 0), lfs(1, 10, 0), vspltisw(2, 3)]
        + [li(3, 5), cmpwi(0, 3, 5)]        # CR0[EQ]=1 in NZCV
        + load_u32(12, 0xFFFFFFFF)
        + [addic(13, 12, 2)]                # sets XER[CA]=1 (unsigned carry), XER[SO] untouched
        + [mftbu(4), mftb(5), fadd(3, 1, 1), mftb(6), mftbu(7)]
        + [vadduwm(4, 2, 2), mftb(8)]
        + [addze(14, 15)]                   # consumes XER[CA] across mftb!
        + [bc(12, 2, 12), li(16, 0xAA), b_rel(8), li(16, 0x55)]  # beq cr0 -> r16=0xAA
        + [stfs(3, 10, 4), lwz(17, 10, 4)]
        + [0x00000000]
    )
    # Use a deterministic verify subset with mftbu + CA/CR0/FPR/VR (no TBL wall-clock jitter).
    w_tb_det = (
        load_u32(10, DATA)
        + load_u32(11, 0x3FC00000)
        + [stw(11, 10, 0), lfs(1, 10, 0), vspltisw(2, 3)]
        + [li(3, 5), cmpwi(0, 3, 5)]
        + load_u32(12, 0xFFFFFFFF)
        + [addic(13, 12, 2)]
        + [mftbu(4), fadd(3, 1, 1), mftbu(7), vadduwm(4, 2, 2), mftbu(8)]
        + [addze(14, 15)]
        + [bc(12, 2, 12), li(16, 0xAA), b_rel(8), li(16, 0x55)]
        + [stfs(3, 10, 4), lwz(17, 10, 4)]
        + [0x00000000]
    )

    ref_t, _ = run_prog(binary, prefs, home, w_tb, route="interp")
    on_t, log_on_t = run_prog(binary, prefs, home, w_tb, route="jit")
    off_t, log_off_t = run_prog(binary, prefs, home, w_tb, route="jit", extra_env={"NS_JIT_MFTB": "0"})

    for tag, got in (("on", on_t), ("off", off_t)):
        for k in ("r4", "r7", "r13", "r14", "r16", "r17", "v2", "v4", "f1", "f3", "cr", "xer"):
            if ref_t[k] != got[k]:
                raise AssertionError(f"mftb ({tag}) mismatch on {k}: {ref_t[k]} vs {got[k]}")
    tb1 = (int(on_t["r4"], 16) << 32) | int(on_t["r5"], 16)
    tb2 = (int(on_t["r7"], 16) << 32) | int(on_t["r6"], 16)
    tb3 = (int(on_t["r7"], 16) << 32) | int(on_t["r8"], 16)
    if not (0 <= tb1 <= tb2 <= tb3):
        raise AssertionError(f"mftb non-monotonic: tb1={tb1} tb2={tb2} tb3={tb3}")
    cnt_on_t = parse_tail_counters(log_on_t)
    cnt_off_t = parse_tail_counters(log_off_t)
    if cnt_on_t["mftb_sites"] < 5 or cnt_off_t["mftb_sites"] != 0:
        raise AssertionError(f"mftb site count mismatch: on={cnt_on_t} off={cnt_off_t}")

    ref_td, _ = run_prog(binary, prefs, home, w_tb_det, route="interp")
    ver_td, log_ver_td = run_prog(binary, prefs, home, w_tb_det, route="jit", extra_env={"NS_JIT_VERIFY": "1"})
    if "[VERIFY] DIVERGENCE" in log_ver_td:
        raise AssertionError(f"mftbu NS_JIT_VERIFY=1 divergence:\n{log_ver_td[-2000:]}")
    for k in ("r4", "r7", "r8", "r14", "r16", "r17", "v2", "v4", "f1", "f3", "cr", "xer"):
        if ref_td[k] != ver_td[k]:
            raise AssertionError(f"mftbu verify mismatch on {k}: {ref_td[k]} vs {ver_td[k]}")

    print(f"PASS mftb/mftbu: sites={cnt_on_t['mftb_sites']} tb1={tb1:#x} tb3={tb3:#x} (verify=0-div)")

    # 4. Contiguous UpTime()-style triple mftbu; mftb; mftbu coalescing (NS_JIT_MFTB_PAIR)
    #    plus shift-by-32 check on TBR=268 (r5) to prove bits 63:32 of host register are zero.
    srw_op = (31 << 26) | (5 << 21) | (18 << 16) | (19 << 11) | (536 << 1)
    w_pair = (
        [li(19, 32)]
        + [mftbu(4), mftb(5), mftbu(6)]
        + [srw_op]
        + [mftbu(7), mftb(8), mftbu(9), mftb(10)]  # 4th op breaks reuse cap (<2)
        + [0x00000000]
    )
    ref_p, _ = run_prog(binary, prefs, home, w_pair, route="interp")
    on_p, log_on_p = run_prog(binary, prefs, home, w_pair, route="jit", dump_pc=START)
    off_p, log_off_p = run_prog(
        binary, prefs, home, w_pair, route="jit", extra_env={"NS_JIT_MFTB_PAIR": "0"}
    )
    a64_p = dump_arm64_words(log_on_p, START)
    # Check RA destination slots (X21..X28): prologue uses MOV X20, X0 (0xAA0003F4).
    mov32_w0 = [w for w in a64_p if (w & 0xFFFFFFE0) == 0x2A0003E0 and (w & 0x1F) >= 21]
    mov64_x0 = [w for w in a64_p if (w & 0xFFFFFFE0) == 0xAA0003E0 and (w & 0x1F) >= 21]
    bl_calls = [w for w in a64_p if (w & 0xFC000000) == 0x94000000]
    if len(mov32_w0) < 3 or mov64_x0:
        raise AssertionError(
            f"mftb-pair expected >=3 32-bit MOV Wd,W0 and zero 64-bit ORR Xd,XZR,X0: "
            f"mov32={[hex(x) for x in mov32_w0]} mov64={[hex(x) for x in mov64_x0]}"
        )
    if len(bl_calls) != 3:
        raise AssertionError(
            f"mftb-pair expected strictly 3 BL calls (1 for 3-op group + 2 for 4-op group), "
            f"got {len(bl_calls)}: {[hex(x) for x in bl_calls]}"
        )
    for tag, got in (("on", on_p), ("off", off_p)):
        if got["r4"] != got["r6"]:
            raise AssertionError(f"mftb-pair ({tag}) r4 != r6 across coalesced snapshot: {got['r4']} vs {got['r6']}")
        if got["r18"] != "00000000":
            raise AssertionError(f"mftb-pair ({tag}) srw r5>>32 leaked upper host bits: r18={got['r18']}")
        if ref_p["r4"] != got["r4"]:
            raise AssertionError(f"mftb-pair ({tag}) TBU mismatch vs interp: {ref_p['r4']} vs {got['r4']}")
        tb_first = (int(got["r4"], 16) << 32) | int(got["r5"], 16)
        tb_second = (int(got["r7"], 16) << 32) | int(got["r8"], 16)
        tb_fourth = (int(got["r9"], 16) << 32) | int(got["r10"], 16)
        if not (0 <= tb_first <= tb_second <= tb_fourth):
            raise AssertionError(f"mftb-pair ({tag}) non-monotonic: {tb_first} -> {tb_second} -> {tb_fourth}")
    cnt_on_p = parse_tail_counters(log_on_p)
    cnt_off_p = parse_tail_counters(log_off_p)
    if cnt_on_p["mftb_pair"] < 4:
        raise AssertionError(f"mftb-pair expected mftb_pair>=4 (2+2 across 3+4 seqs), got {cnt_on_p}")
    if cnt_off_p["mftb_pair"] != 0:
        raise AssertionError(f"mftb-pair rollback expected mftb_pair=0, got {cnt_off_p}")
    print(f"PASS mftb-pair: sites={cnt_on_p['mftb_sites']} pair={cnt_on_p['mftb_pair']} off_pair={cnt_off_p['mftb_pair']}")
    print("MFTB-ISYNC-JIT PASS: cases=4 failures=0")


if __name__ == "__main__":
    main()
