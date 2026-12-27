#!/usr/bin/env python3
"""Targeted regression suite for PR D: PowerPC MMU, deferred icbi, and exceptions.

Asset-free, no boot. Exercises both interpreter (NS_USE_JIT=0) and AArch64 JIT
(NS_TEST_JIT=1) paths against the built SheepShaver binary:

  1. Deferred icbi coherency (NO isync!) across context-synchronizing and
     MMU-mutating instructions: mtmsr, rfi, mtsr, mtsrin, tlbie, tlbia,
     mtspr SDR1, mtspr IBAT0U, mtspr DBAT0U.
  2. mtspr/mfspr round-trip for SPR_DSISR (18) and SPR_DAR (19).
  3. Unaligned lwarx and stwcx. Alignment interrupt 0x600 (DAR, DSISR, SRR0,
     zero register/CR0/memory/reservation mutation) under NS_TEST_ALIGN_STUB=1,
     plus flagless aligned fast-path preservation of CR0.
  4. Reservation invalidation on MMU remap: tlbie, tlbia, mtsr, mtsrin,
     mtspr SDR1, and mtspr DBAT0U clear reserve_valid so a following stwcx.
     fails (CR0.EQ=0, memory untouched), with a nop control confirming the
     reservation otherwise succeeds.
"""

from __future__ import annotations

import argparse
import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path

CODE = 0x10004000
DATA = 0x10006000
BE_MSR = 0x00003030  # FP|ME|IR|DR, IP=0 (alignment vector = physical 0x600)


# ---- Minimal PPC32 assembler ----
def D(op, rt, ra, d):
    return (op << 26) | ((rt & 31) << 21) | ((ra & 31) << 16) | (d & 0xFFFF)


def X(rt, ra, rb, xo, rc=0):
    return (31 << 26) | ((rt & 31) << 21) | ((ra & 31) << 16) | ((rb & 31) << 11) | ((xo & 0x3FF) << 1) | rc


def li(rt, v):
    return D(14, rt, 0, v)


def lis(rt, v):
    return D(15, rt, 0, v)


def ori(ra, rs, v):
    return D(24, rs, ra, v)


def addi(rt, ra, v):
    return D(14, rt, ra, v)


def lwz(rt, ra, d):
    return D(32, rt, ra, d)


def stw(rs, ra, d):
    return D(36, rs, ra, d)


def cmpw(ra, rb):
    return X(0, ra, rb, 0)


def mfcr(rt):
    return X(rt, 0, 0, 19)


def mfmsr(rt):
    return X(rt, 0, 0, 83)


def mtmsr(rs):
    return X(rs, 0, 0, 146)


def mtsr(sr, rs):
    return X(rs, sr & 15, 0, 210)


def mtsrin(rs, rb):
    return X(rs, 0, rb, 242)


def tlbie(rb):
    return X(0, 0, rb, 306)


def tlbia():
    return X(0, 0, 0, 370)


def icbi(ra, rb):
    return X(0, ra, rb, 982)


def lwarx(rt, ra, rb):
    return X(rt, ra, rb, 20)


def stwcx(rs, ra, rb):
    return X(rs, ra, rb, 150, 1)


def spr_field(spr):
    return ((spr & 31) << 5) | (spr >> 5)


def mfspr(rt, spr):
    return (31 << 26) | ((rt & 31) << 21) | (spr_field(spr) << 11) | (339 << 1)


def mtspr(spr, rs):
    return (31 << 26) | ((rs & 31) << 21) | (spr_field(spr) << 11) | (467 << 1)


def b_rel(words_delta, lk=0):
    return (18 << 26) | (((words_delta * 4) & 0x03FFFFFC)) | lk


RFI = (19 << 26) | (50 << 1)
BLR = (19 << 26) | (20 << 21) | (16 << 1)
NOP = ori(0, 0, 0)

SPR_LR = 8
SPR_DSISR = 18
SPR_DAR = 19
SPR_SDR1 = 25
SPR_SRR0 = 26
SPR_SRR1 = 27
SPR_IBAT0U = 528
SPR_DBAT0U = 536


def set32(r, v):
    return [lis(r, (v >> 16) & 0xFFFF), ori(r, r, v & 0xFFFF)]


def align_dsisr(insn):
    """PEM Table 6-14 alignment DSISR (IBM bit numbers)."""
    bit = lambda n: (insn >> (31 - n)) & 1
    put = lambda dsbit, v: v << (31 - dsbit)
    ds = 0
    for k in range(10):
        ds |= put(22 + k, bit(6 + k))
    if insn >> 26 == 31:
        ds |= put(15, bit(29)) | put(16, bit(30)) | put(17, bit(25))
        for k in range(4):
            ds |= put(18 + k, bit(21 + k))
    else:
        ds |= put(17, bit(5))
        for k in range(4):
            ds |= put(18 + k, bit(1 + k))
    return ds


def run_hex(binary: Path, words: list[int], jit: bool, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env["NS_TEST_DUMP"] = "1"
    env["NS_TEST_HEX"] = " ".join(f"{w:08X}" for w in words)
    if jit:
        env["NS_TEST_JIT"] = "1"
        env["NS_USE_JIT"] = "1"
    else:
        env["NS_TEST_JIT"] = "0"
        env["NS_USE_JIT"] = "0"
    if extra_env:
        env.update(extra_env)
    with tempfile.TemporaryDirectory(prefix="ss-ppc-mmu-exc-") as home_dir:
        env["HOME"] = home_dir
        prefs_path = os.path.join(home_dir, "prefs")
        with open(prefs_path, "w") as pf:
            pf.write("ramsize 16777216\n")
        proc = subprocess.run(
            [str(binary), "--config", prefs_path],
            env=env,
            capture_output=True,
            text=True,
            timeout=30,
        )
    out = proc.stdout + proc.stderr
    m = re.search(r"^REGDUMP:.*$", out, re.M)
    regdump = dict(kv.split("=", 1) for kv in m.group(0).split()[1:]) if m else None
    return proc.returncode, out, regdump


def build_icbi_sync_program(sync_kind: str) -> list[int]:
    """Call helper (warming decode-cache & JIT), patch helper, icbi (NO isync!),
    execute sync_kind, then call helper again. Expect r10=1 (old), r11=2 (new).
    """
    # Layout:
    #   main: save LR in r30; bl helper -> r10=r3; patch helper[0] to `li r3, 2`;
    #         icbi 0, r29; <sync_seq>; bl helper -> r11=r3; restore LR; blr
    #   helper (placed at +32 words, 32-byte aligned):
    #         li r3, 1; blr
    sync_seq: list[int]
    if sync_kind == "mtmsr":
        sync_seq = [mfmsr(6), mtmsr(6)]
    elif sync_kind == "mtsr":
        sync_seq = [li(6, 0), mtsr(12, 6)]
    elif sync_kind == "mtsrin":
        sync_seq = [li(6, 0), lis(7, 0xC000), mtsrin(6, 7)]
    elif sync_kind == "tlbie":
        sync_seq = [tlbie(29)]
    elif sync_kind == "tlbia":
        sync_seq = [tlbia()]
    elif sync_kind == "mtsdr1":
        sync_seq = [li(6, 0), mtspr(SPR_SDR1, 6)]
    elif sync_kind == "mtibat":
        sync_seq = [li(6, 0), mtspr(SPR_IBAT0U, 6)]
    elif sync_kind == "mtdbat":
        sync_seq = [li(6, 0), mtspr(SPR_DBAT0U, 6)]
    elif sync_kind == "rfi":
        sync_seq = []  # filled below with target address
    else:
        raise ValueError(sync_kind)

    helper_idx = 32
    helper_addr = CODE + helper_idx * 4

    w: list[int] = [mfspr(30, SPR_LR)]
    w += set32(29, helper_addr)
    w.append(b_rel(helper_idx - len(w), lk=1))  # 1st call: warms cache/JIT -> r3 = 1
    w.append(ori(10, 3, 0))                     # r10 = 1
    w += set32(5, li(3, 2))                     # patched word: `li r3, 2`
    w.append(stw(5, 29, 0))                     # overwrite helper[0]
    w.append(icbi(0, 29))                       # deferred icbi (NO isync!)
    if sync_kind == "rfi":
        # rfi jumps to the instruction immediately after itself, flushing deferred icbi.
        rfi_resume_addr = CODE + (len(w) + 6) * 4
        w += set32(6, rfi_resume_addr)
        w.append(mtspr(SPR_SRR0, 6))
        w.append(mfmsr(7))
        w.append(mtspr(SPR_SRR1, 7))
        w.append(RFI)
    else:
        w += sync_seq
    w.append(b_rel(helper_idx - len(w), lk=1))  # 2nd call: must see patched `li r3, 2`
    w.append(ori(11, 3, 0))                     # r11 = 2
    w.append(mtspr(SPR_LR, 30))
    w.append(BLR)
    assert len(w) <= helper_idx
    w += [NOP] * (helper_idx - len(w))
    w += [li(3, 1), BLR]
    return w


def build_mtdsisr_mtdar_program() -> list[int]:
    w = (
        set32(5, 0x42001234)
        + set32(6, 0xDEADBEEF)
        + [
            mtspr(SPR_DSISR, 5),
            mtspr(SPR_DAR, 6),
            mfspr(10, SPR_DSISR),
            mfspr(11, SPR_DAR),
            BLR,
        ]
    )
    return w


def build_lwarx_align_program() -> tuple[list[int], int, int]:
    """Seed reservation at DATA, execute unaligned lwarx at DATA+2 (must trap 0x600
    without mutating r28 or reservation), then verify aligned stwcx. at DATA succeeds.
    """
    fault_insn = lwarx(28, 31, 8)
    w = (
        set32(31, DATA)
        + set32(5, 0xCAFEBABE)
        + [stw(5, 31, 0), li(9, 0), li(8, 2)]
        + set32(28, 0x11223344)
        + set32(6, 0x55667788)
        + [lwarx(10, 31, 9)]  # valid reservation at DATA
    )
    fault_pc = CODE + len(w) * 4
    w += [
        fault_insn,          # unaligned EA=DATA+2 -> 0x600; align stub advances SRR0+=4
        stwcx(6, 31, 9),     # prior reservation at DATA must still succeed!
        mfcr(11),
        lwz(12, 31, 0),
        BLR,
    ]
    return w, fault_pc, fault_insn


def build_stwcx_align_program() -> tuple[list[int], int, int]:
    """Seed reservation at DATA and CR0=GT, execute unaligned stwcx. at DATA+2
    (must trap 0x600 without mutating CR0, memory, or reservation), then verify
    CR0 stayed GT and subsequent aligned stwcx. at DATA succeeds.
    """
    fault_insn = stwcx(6, 31, 8)
    w = (
        set32(31, DATA)
        + set32(5, 0xCAFEBABE)
        + [stw(5, 31, 0), li(9, 0), li(8, 2), li(14, 10), li(15, 3)]
        + set32(6, 0x55667788)
        + [lwarx(10, 31, 9), cmpw(14, 15)]  # CR0 = GT (0x40000000)
    )
    fault_pc = CODE + len(w) * 4
    w += [
        fault_insn,          # unaligned EA=DATA+2 -> 0x600; must NOT touch CR0 or reserve!
        mfcr(13),            # snapshot CR0 right after returning from 0x600
        stwcx(6, 31, 9),     # prior reservation at DATA must still succeed!
        mfcr(11),
        lwz(12, 31, 0),
        BLR,
    ]
    return w, fault_pc, fault_insn


def build_reserve_remap_program(remap_kind: str) -> list[int]:
    """lwarx at DATA -> remap_kind -> stwcx. at DATA. Return CR0 in r11 and [DATA] in r12."""
    w = (
        set32(31, DATA)
        + set32(5, 0xAAAA1111)
        + set32(6, 0xBBBB2222)
        + [stw(5, 31, 0), li(9, 0), lwarx(10, 31, 9)]
    )
    if remap_kind == "nop":
        w.append(NOP)
    elif remap_kind == "tlbie":
        w.append(tlbie(31))
    elif remap_kind == "tlbia":
        w.append(tlbia())
    elif remap_kind == "mtsr":
        w += [li(7, 0), mtsr(12, 7)]
    elif remap_kind == "mtsrin":
        w += [li(7, 0), lis(8, 0xC000), mtsrin(7, 8)]
    elif remap_kind == "mtsdr1":
        w += [li(7, 0), mtspr(SPR_SDR1, 7)]
    elif remap_kind == "mtdbat":
        w += [li(7, 0), mtspr(SPR_DBAT0U, 7)]
    else:
        raise ValueError(remap_kind)
    w += [stwcx(6, 31, 9), mfcr(11), lwz(12, 31, 0), BLR]
    return w


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, required=True)
    args = ap.parse_args()
    if not args.binary.is_file():
        print(f"ppc-mmu-exceptions: FAIL missing binary {args.binary}", file=sys.stderr)
        return 1

    passed = failed = 0

    run_jit = platform.machine() in ("arm64", "aarch64")
    modes = ("interp", "jit") if run_jit else ("interp",)

    def check_case(name: str, words: list[int], expect: dict[str, str], extra_env=None,
                   require_jit_native: bool = True):
        nonlocal passed, failed
        dumps = {}
        for mode in modes:
            rc, out, rd = run_hex(args.binary, words, mode == "jit", extra_env)
            errs = []
            if rc != 0:
                errs.append(f"rc={rc}")
            if rd is None:
                errs.append("no-REGDUMP")
            else:
                for k, v in expect.items():
                    if rd.get(k) != v:
                        errs.append(f"{k}={rd.get(k)}(want {v})")
            if mode == "jit" and require_jit_native:
                m = re.search(r"native blocks executed=(\d+)", out)
                if not m or int(m.group(1)) < 1:
                    errs.append("no-native-block")
            dumps[mode] = rd
            if errs:
                failed += 1
                print(f"PPC-MMU-EXC {name}.{mode} FAIL: {' '.join(errs)}", file=sys.stderr)
            else:
                passed += 1
                print(f"PPC-MMU-EXC {name}.{mode} PASS")
        if run_jit:
            if dumps["interp"] != dumps["jit"]:
                failed += 1
                print(f"PPC-MMU-EXC {name}.cross FAIL interp != jit REGDUMP", file=sys.stderr)
            else:
                passed += 1

    # 1. Deferred icbi coherency (NO isync!) across all context-sync & MMU ops
    for kind in ("mtmsr", "rfi", "mtsr", "mtsrin", "tlbie", "tlbia", "mtsdr1", "mtibat", "mtdbat"):
        check_case(
            f"icbi-flush-{kind}",
            build_icbi_sync_program(kind),
            {"GPR10": "00000001", "GPR11": "00000002"},
        )

    # 2. mtdsisr / mtdar round-trip
    check_case(
        "mtdsisr-mtdar",
        build_mtdsisr_mtdar_program(),
        {"GPR10": "42001234", "GPR11": "deadbeef"},
    )

    # 3. Unaligned lwarx / stwcx. Alignment 0x600
    align_env = {
        "NS_TEST_ALIGN_STUB": "1",
        "NS_TEST_MSR": f"0x{BE_MSR:08x}",
        "NS_JIT_NO_ROM": "1",
    }
    w_lw, pc_lw, insn_lw = build_lwarx_align_program()
    check_case(
        "align-lwarx",
        w_lw,
        {
            "GPR20": f"{DATA + 2:08x}",
            "GPR21": f"{align_dsisr(insn_lw):08x}",
            "GPR22": f"{pc_lw:08x}",
            "GPR28": "11223344",
            "GPR10": "cafebabe",
            "GPR11": "20000000",
            "GPR12": "55667788",
        },
        extra_env=align_env,
    )
    w_st, pc_st, insn_st = build_stwcx_align_program()
    check_case(
        "align-stwcx",
        w_st,
        {
            "GPR20": f"{DATA + 2:08x}",
            "GPR21": f"{align_dsisr(insn_st):08x}",
            "GPR22": f"{pc_st:08x}",
            "GPR13": "40000000",  # CR0.GT untouched by trapping stwcx.
            "GPR10": "cafebabe",
            "GPR11": "20000000",  # prior reservation still valid
            "GPR12": "55667788",
        },
        extra_env=align_env,
    )

    # 4. Reservation invalidation on MMU remap + nop control
    check_case(
        "reserve-control-nop",
        build_reserve_remap_program("nop"),
        {"GPR10": "aaaa1111", "GPR11": "20000000", "GPR12": "bbbb2222"},
    )
    for kind in ("tlbie", "tlbia", "mtsr", "mtsrin", "mtsdr1", "mtdbat"):
        check_case(
            f"reserve-clear-{kind}",
            build_reserve_remap_program(kind),
            {"GPR10": "aaaa1111", "GPR11": "00000000", "GPR12": "aaaa1111"},
        )

    print(f"METRIC ppc-mmu-exceptions pass={passed} fail={failed} total={passed + failed}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
