#!/usr/bin/env python3
"""Live-emulator split-view and retry verification for #322.

Exercises the actual compiled SheepShaver binary (sheepshaver_glue.cpp and
ppc-cpu.cpp) on BOTH interpreter (NS_TEST_JIT=0) and AArch64 JIT
(NS_TEST_JIT=1) without boot or proprietary assets:

  1. Split physical-vs-logical SPRG3 views via DBAT1 (EA 0x10200000 -> PA
     0x10300000 under NS_M18_PAGED_MMU=1, DR=1) while DBAT0/IBAT0 identity-map
     0x10000000..0x10100000:
       - DEC (0x900, slot +0x24): equal views, zero logical slot, stale nonzero
         logical slot. Verifies physical handler entry, SRR0, SRR1, MSR, SPRG1,
         SPRG2, and in-band guest proof that logical [SPRG3+0x24] diverged.
       - EXT (0x500, slot +0x14): equal views, zero logical slot, stale nonzero
         logical slot. Verifies physical handler entry, SRR0, SRR1, MSR, SPRG1,
         SPRG2, and in-band logical divergence.
       - SC  (0xC00, slot +0x30): equal views and stale nonzero logical slot
         control; verifies physical handler, r1=handler, LR=0xc24, SPRG1/2.
       - FP Unavailable (0x800, slot +0x20) & AltiVec Unavailable (0xF20, slot
         +0x3c): differing physical vs logical slot AND differing handler-prefix
         words via DBAT2 (EA 0x10220000 -> PA 0x10320000); verifies physical
         delivery and prefix checks, plus refusal when physical prefix mismatches.
  2. Refusal controls: sentinel bases (0, 0xDEADBEEF, 0xFFFFFFFF), overflow
     (0xFFFFFFEC + 0x14), unaligned base, and sentinel slots never jump to
     guest junk.
  3. Pending-across-failure single-delivery retry: hold one identified EXT
     (NS_TEST_HOST_IRQ=1) or DEC (NS_TEST_DEC_PENDING=1) pending across a failed
     lookup (poisoned SPRG3 / sentinel slot), restore the valid physical slot,
     verify retry enters the physical handler exactly ONCE, and confirm zero
     duplicate delivery afterwards.
"""
from __future__ import annotations

import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
BIN = Path(os.environ.get("SS_BIN", HERE.parent / "src/Unix/SheepShaver"))

if platform.machine() not in ("arm64", "aarch64"):
    print("METRIC nk_phys_sprg3=skipped reason=requires_native_arm64")
    sys.exit(0)
if not BIN.is_file():
    print(f"ERROR: missing emulator binary {BIN}", file=sys.stderr)
    sys.exit(1)

# --- PowerPC encoders (big-endian 32-bit words) ---
def addi(rt, ra, si): return (14 << 26) | (rt << 21) | (ra << 16) | (si & 0xFFFF)
def li(rt, si): return addi(rt, 0, si)
def lis(rt, si): return (15 << 26) | (rt << 21) | (si & 0xFFFF)
def ori(ra, rs, ui): return (24 << 26) | (rs << 21) | (ra << 16) | (ui & 0xFFFF)
def li32(r, v): return [lis(r, (v >> 16) & 0xFFFF), ori(r, r, v & 0xFFFF)]
def lwz(rt, d, ra): return (32 << 26) | (rt << 21) | (ra << 16) | (d & 0xFFFF)
def lwzx(rt, ra, rb): return (31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (23 << 1)
def stw(rs, d, ra): return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)
def mtspr(spr, rs): return (31 << 26) | (rs << 21) | ((spr & 0x1F) << 16) | (((spr >> 5) & 0x1F) << 11) | (467 << 1)
def mfspr(rt, spr): return (31 << 26) | (rt << 21) | ((spr & 0x1F) << 16) | (((spr >> 5) & 0x1F) << 11) | (339 << 1)
def mtmsr(rs): return (31 << 26) | (rs << 21) | (146 << 1)
def mfmsr(rt): return (31 << 26) | (rt << 21) | (83 << 1)
def mr(ra, rs): return (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)
def isync(): return 0x4C00012C
def sync(): return 0x7C0004AC
def blr(): return 0x4E800020
def b_rel(delta): return (18 << 26) | (delta & 0x03FFFFFC)
def bl_rel(delta): return b_rel(delta) | 1
def sc(): return (17 << 26) | 2
def lfd(frt, d, ra): return (50 << 26) | (frt << 21) | (ra << 16) | (d & 0xFFFF)
def vor(vrt, vra, vrb): return (4 << 26) | (vrt << 21) | (vra << 16) | (vrb << 11) | 1156
def nop(): return ori(0, 0, 0)
def cmpwi(cr, ra, si): return (11 << 26) | (cr << 23) | (ra << 16) | (si & 0xFFFF)
def mfcr(rt): return (31 << 26) | (rt << 21) | (19 << 1)
def mfsrr1(rt): return mfspr(rt, 27)
def oris(ra, rs, ui): return (25 << 26) | (rs << 21) | (ra << 16) | (ui & 0xFFFF)
def mtsrr1(rs): return mtspr(27, rs)
def rfi(): return 0x4C000064

SPR_LR = 8
SPR_SRR0 = 26
SPR_SRR1 = 27
SPR_SPRG0 = 272
SPR_SPRG1 = 273
SPR_SPRG2 = 274
SPR_SPRG3 = 275
SPR_IBAT0U, SPR_IBAT0L = 528, 529
SPR_DBAT0U, SPR_DBAT0L = 536, 537
SPR_DBAT1U, SPR_DBAT1L = 538, 539
SPR_DBAT2U, SPR_DBAT2L = 540, 541

CODE_BASE = 0x10004000
PHYS_TBL = 0x10200000
LOG_TBL = 0x10300000
PHYS_HND = 0x10220000
LOG_HND = 0x10320000
PHYS_EXT_HND = 0x10030000
PHYS_DEC_HND = 0x10031000
PHYS_SC_HND = 0x10032000
STALE_HND = 0x10040000

# Shared 7-word prefixes matching vec_unavailable_nk.h
FP_PREFIX = [
    mfspr(1, SPR_SPRG0), stw(11, -0x290, 1), stw(6, -0x28C, 1),
    lwz(6, -4, 1), lwz(11, 0xE88, 6), addi(11, 11, 1), stw(11, 0xE88, 6),
]
VEC_PREFIX = [
    mtspr(SPR_LR, 1), mfspr(1, SPR_SPRG0), stw(8, -0x280, 1),
    stw(13, -0x284, 1), mfspr(8, SPR_LR), mfcr(13), cmpwi(0, 8, 0xF20),
]

def emit_store_words(base_reg, offset, words, val_reg=10):
    out = []
    for i, w in enumerate(words):
        out += li32(val_reg, w) + [stw(val_reg, offset + 4 * i, base_reg)]
    return out

def handler_stub(tag_val, incr_reg=None, use_rfi=False):
    """Capture MSR/SRR0/SRR1/SPRG1/SPRG2/r1/LR, mark r25=tag_val (or r25+=1),
    restore r1=SPRG1 and return via SPRG2 (or rfi restoring SRR1, e.g. EE=1)."""
    seq = [
        mr(28, 1),                 # r28 = entry r1
        mfspr(29, SPR_LR),         # r29 = entry LR
        mfmsr(20),                 # r20 = handler MSR
        mfspr(21, SPR_SRR0),       # r21 = saved SRR0
        mfspr(22, SPR_SRR1),       # r22 = saved SRR1
        mfspr(23, SPR_SPRG1),      # r23 = saved SPRG1
        mfspr(24, SPR_SPRG2),      # r24 = saved SPRG2
    ]
    if incr_reg is not None:
        seq.append(addi(incr_reg, incr_reg, 1))
    else:
        seq += li32(25, tag_val)
    if use_rfi:
        seq += [
            mr(1, 23),                 # restore caller r1
            mtspr(SPR_SRR0, 24),       # return through SPRG2 (continuation)
            mtspr(SPR_SRR1, 22),       # restore interrupted MSR (keeps EE=1 active)
            rfi(),
        ]
    else:
        seq += [
            mr(1, 23),                 # restore caller r1
            mtspr(SPR_LR, 24),         # return through SPRG2 (continuation)
            blr(),
        ]
    return seq

def setup_bats():
    """IBAT0 & DBAT0: 0x10000000..0x10100000 -> 1:1 (1 MiB, BL=0x0007).
    DBAT1: EA 0x10200000..0x10220000 -> PA 0x10300000 (128 KiB, BL=0x0000).
    DBAT2: EA 0x10220000..0x10240000 -> PA 0x10320000 (128 KiB, BL=0x0000)."""
    return (
        li32(14, 0x1000001F) + li32(15, 0x10000002)
        + [mtspr(SPR_IBAT0U, 14), mtspr(SPR_IBAT0L, 15),
           mtspr(SPR_DBAT0U, 14), mtspr(SPR_DBAT0L, 15)]
        + li32(14, 0x10200003) + li32(15, 0x10300002)
        + [mtspr(SPR_DBAT1U, 14), mtspr(SPR_DBAT1L, 15)]
        + li32(14, 0x10220003) + li32(15, 0x10320002)
        + [mtspr(SPR_DBAT2U, 14), mtspr(SPR_DBAT2L, 15), sync(), isync()]
    )

def run_ss(home: Path, hex_words: list[int], jit: bool, extra_env: dict[str, str], timeout_s=15):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update({
        "HOME": str(home),
        "SDL_VIDEODRIVER": "dummy",
        "NS_MACHINE": "newworld",
        "NS_TEST_MACHINE_CONFIG": "1",
        "NS_EXC_BARE": "1",
        "NS_NW_DEC_PUBLISHED": "1",
        "NS_M18_NK_SUPERVISOR": "1",
        "NS_M18_PAGED_MMU": "1",
        "NS_XLATE": "1",
        "NS_GUEST_DATA_MMU": "1",
        "NS_M18_BAT_ARENA": "0",
        "NS_TEST_DUMP": "1",
        "NS_TEST_JIT": "1" if jit else "0",
        "NS_USE_JIT": "1" if jit else "0",
        "NS_TEST_MSR": "0x00001000",  # DR=0, IR=0, EE=0, ME=1 for initial physical plant
        "NS_TEST_HEX": " ".join(f"{w:08x}" for w in hex_words),
    })
    env.update(extra_env)
    p = subprocess.run(
        [str(BIN), "--config", str(home / "prefs")],
        env=env, capture_output=True, text=True, timeout=timeout_s,
    )
    out = (p.stdout or "") + (p.stderr or "")
    dumps = [l for l in out.splitlines() if l.startswith("REGDUMP:")]
    regs = {}
    if dumps:
        for tok in dumps[-1].split()[1:]:
            if "=" in tok:
                k, v = tok.split("=", 1)
                regs[k] = v
    return p.returncode, regs, out

def gpr(regs, n):
    return int(regs[f"GPR{n}"], 16)

def build_async_split_program(slot_offset: int, phys_handler: int, phys_tag: int, log_slot: int) -> tuple[list[int], int, int]:
    """Build program for DEC (slot 0x24) or EXT (slot 0x14) split-view test."""
    # Plant handlers at PHYS_EXT_HND/PHYS_DEC_HND and STALE_HND while DR=0,
    # populate PHYS_TBL + slot and LOG_TBL + slot, enable DR/IR, read logical
    # slot into r26, set LR=continuation, enable EE=1 and spin on `b .`.
    p = []
    # Preserve harness return LR in r31
    p += [mfspr(31, SPR_LR)]
    # Establish NanoKernel identity (SDR1=0x10052001 -> KDP=0x10050000, SPRG0=KDP)
    p += li32(11, 0x10050000) + [mtspr(25, 11)]
    p += li32(11, 0x1004E000) + [mtspr(SPR_SPRG0, 11)]
    # Plant physical handler and stale handler
    p += li32(12, phys_handler) + emit_store_words(12, 0, handler_stub(phys_tag))
    p += li32(12, STALE_HND) + emit_store_words(12, 0, handler_stub(0xDEADDEAD))
    # Plant physical and logical SPRG3 slot words
    p += li32(12, PHYS_TBL) + li32(10, phys_handler) + [stw(10, slot_offset, 12)]
    p += li32(13, LOG_TBL) + li32(10, log_slot) + [stw(10, slot_offset, 13)]
    p += [mtspr(SPR_SPRG3, 12)]
    p += setup_bats()
    # Switch to DR=1, IR=1, EE=0, FP=1, ME=1 (0x00003032)
    p += li32(10, 0x00003032) + [mtmsr(10), isync()]
    # Read logical [SPRG3 + slot_offset] under DR=1 into r26 (witnesses split view)
    p += [b_rel(4)]
    witness_pc = CODE_BASE + 4 * len(p)
    p += [li(16, slot_offset), lwzx(26, 12, 16), b_rel(4)]
    # Set LR = continuation (8 words past bl .+4: mflr + addi + mtlr + li32 + mtmsr + isync + b .)
    p += [bl_rel(4), mfspr(30, SPR_LR), addi(30, 30, 8 * 4), mtspr(SPR_LR, 30)]
    p += li32(10, 0x0000B032) + [mtmsr(10), isync()]
    b_self_pc = CODE_BASE + 4 * len(p)
    p += [b_rel(0)]
    # continuation: disable EE/DR/IR and restore harness LR
    p += [li32(10, 0x00001000)[0], li32(10, 0x00001000)[1], mtmsr(10), isync()]
    p += [mtspr(SPR_LR, 31), blr()]
    return p, b_self_pc, witness_pc

def build_sc_split_program(log_slot: int) -> tuple[list[int], int]:
    p = [mfspr(31, SPR_LR)]
    # KDP at 0x10050000 (SDR1=0x10052001 -> live_kdp=0x10050000) with KDP+0x390 = STALE_HND
    p += li32(11, 0x10050000) + [mtspr(25, 11)]
    p += li32(11, 0x1004E000) + li32(10, STALE_HND) + [stw(10, 0x390, 11), mtspr(SPR_SPRG0, 11)]
    p += li32(12, PHYS_SC_HND) + emit_store_words(12, 0, handler_stub(0x33333333))
    p += li32(12, STALE_HND) + emit_store_words(12, 0, handler_stub(0xDEADDEAD))
    p += li32(12, PHYS_TBL) + li32(10, PHYS_SC_HND) + [stw(10, 0x30, 12)]
    p += li32(13, LOG_TBL) + li32(10, log_slot) + [stw(10, 0x30, 13)]
    p += [mtspr(SPR_SPRG3, 12)]
    p += setup_bats()
    p += li32(10, 0x00003032) + [mtmsr(10), isync(), b_rel(4)]
    witness_pc = CODE_BASE + 4 * len(p)
    p += [li(16, 0x30), lwzx(26, 12, 16), b_rel(4)]
    p += [bl_rel(4), mfspr(30, SPR_LR), addi(30, 30, 4 * 4), mtspr(SPR_LR, 30)]
    p += [sc()]
    p += li32(10, 0x00001000) + [mtmsr(10), isync(), mtspr(SPR_LR, 31), blr()]
    return p, witness_pc

def build_unavail_split_program(is_fp: bool, log_slot: int, corrupt_phys_prefix: bool) -> tuple[list[int], int, int]:
    """Build FP (0x800) or AltiVec (0xF20) split-view program.
    Physical handler lives at PHYS_HND (EA 0x10220000); logical DBAT2 maps that EA
    to LOG_HND (PA 0x10320000), whose prefix words are poisoned."""
    slot_off = 0x20 if is_fp else 0x3C
    prefix = FP_PREFIX if is_fp else VEC_PREFIX
    tag = 0x80080000 if is_fp else 0xF20F2000
    # Note: handler stub runs with IR=DR=0 (ExcEnter clears IR/DR), so physical
    # instructions at PHYS_HND execute directly! Put the 7-word prefix (checked by
    # ns_vec_gate_read32) followed by a branch into handler_stub at PHYS_HND + 0x40.
    p = [mfspr(31, SPR_LR)]
    # KDP at 0x10050000 so the 7-word FP/VEC prefix stw/lwz against SPRG0 does not
    # touch unbacked memory when it runs! Also set [KDP-4] = KDP and [KDP-0x14] = ctx.
    # Establish NanoKernel identity (SDR1=0x10052001 -> KDP=0x10050000, SPRG0=KDP)
    p += li32(11, 0x10050000) + [mtspr(25, 11)]
    p += li32(11, 0x1004E000) + li32(10, 0x10051000) + [stw(11, -4, 11), stw(10, -0x14, 11), mtspr(SPR_SPRG0, 11)]
    # Plant physical handler prefix at PHYS_HND + jump to handler_stub at +0x40
    phys_words = list(prefix)
    if corrupt_phys_prefix:
        phys_words[0] = nop()
    # Notice: after the 7 prefix words, branch over to +0x40! Wait: FP_PREFIX stores
    # r11, r6, reads [KDP+0xe88], increments it; VEC_PREFIX sets LR=r1, r8=r1, r13=CR.
    # For the test, keep the prefix words at PHYS_HND and jump at +0x1c to +0x40.
    phys_words.append(b_rel(0x40 - 4 * len(phys_words)))
    p += li32(12, PHYS_HND) + emit_store_words(12, 0, phys_words)
    p += emit_store_words(12, 0x40, handler_stub(tag))
    # Plant corrupted logical prefix at LOG_HND (same EA 0x10220000 via DBAT2)
    bad_prefix = [nop()] * len(prefix)
    p += li32(13, LOG_HND) + emit_store_words(13, 0, bad_prefix)
    # Also plant stale nonzero handler at STALE_HND (with valid prefix so a logical
    # reader would actually resolve and jump into STALE_HND!)
    stale_words = list(prefix) + [b_rel(0x40 - 4 * len(prefix))]
    p += li32(13, STALE_HND) + emit_store_words(13, 0, stale_words)
    p += emit_store_words(13, 0x40, handler_stub(0xDEADDEAD))
    # Plant physical and logical SPRG3 slot words
    p += li32(12, PHYS_TBL) + li32(10, PHYS_HND) + [stw(10, slot_off, 12)]
    p += li32(13, LOG_TBL) + li32(10, log_slot) + [stw(10, slot_off, 13)]
    p += [mtspr(SPR_SPRG3, 12)]
    p += setup_bats()
    # MSR: DR=1, IR=1, ME=1, FP=0, VEC=0 (0x00001032)
    p += li32(10, 0x00001032) + [mtmsr(10), isync(), b_rel(4)]
    witness_pc = CODE_BASE + 4 * len(p)
    p += [li(16, slot_off), lwzx(26, 12, 16)]       # logical [SPRG3+slot]
    p += li32(14, PHYS_HND) + [li(16, 0), lwzx(27, 14, 16), b_rel(4)]  # logical word 0 of handler
    # Set LR = continuation (past the gated instruction). Since handler returns via
    # SPRG2 (LR), the gated instruction is skipped when handler returns.
    p += [bl_rel(4), mfspr(30, SPR_LR), addi(30, 30, 4 * 4), mtspr(SPR_LR, 30)]
    gated_pc = CODE_BASE + 4 * len(p)
    p += [lfd(1, 0, 1) if is_fp else vor(0, 0, 0)]
    p += li32(10, 0x00001000) + [mtmsr(10), isync(), mtspr(SPR_LR, 31), blr()]
    return p, witness_pc, gated_pc

def build_retry_program(is_ext: bool) -> tuple[list[int], int]:
    """Hold one pending EXT or DEC across failed lookups with EE=1 (poisoned SPRG3
    and zero slot), confirm guest forward progress without JIT livelock, then repair
    physical SPRG3+slot and verify exactly ONE delivery and zero duplicates."""
    slot_off = 0x14 if is_ext else 0x24
    phys_hnd = PHYS_EXT_HND if is_ext else PHYS_DEC_HND
    p = [mfspr(31, SPR_LR)]
    p += li32(11, 0x10050000) + [mtspr(25, 11)]
    p += li32(11, 0x1004E000) + [mtspr(SPR_SPRG0, 11)]
    p += li32(25, 0)  # delivery counter = 0
    p += li32(12, phys_hnd) + emit_store_words(12, 0, handler_stub(0, incr_reg=25, use_rfi=True))
    # Phase 1: poisoned SPRG3 = 0xDEADBEEF, raise EE=1 across nops -> must log STOP
    # and advance without livelocking on either interpreter or AArch64 JIT.
    p += li32(12, 0xDEADBEEF) + [mtspr(SPR_SPRG3, 12)]
    p += li32(10, 0x00009032) + [mtmsr(10), isync(), nop(), nop(), nop()]
    # Phase 2: valid SPRG3 = PHYS_TBL, but slot = 0 (sentinel), raise EE=1 -> must log
    # second STOP and still advance cleanly with r25 == 0.
    p += li32(10, 0x00001032) + [mtmsr(10), isync()]
    p += li32(12, PHYS_TBL) + li32(10, 0) + [stw(10, slot_off, 12), mtspr(SPR_SPRG3, 12)]
    p += li32(10, 0x00009032) + [mtmsr(10), isync(), nop(), nop(), nop()]
    # Phase 3: repair physical slot while EE=1. In the NS_TEST_HEX harness without the
    # host sched_pump timer thread running, mtdec supplies the retry kick for DEC while
    # EXT retries on the EE 0->1 edge. Spin on `b .`; handler increments r25 once and
    # returns via rfi (restoring EE=1 in MSR) to continuation.
    if is_ext:
        p += li32(10, 0x00001032) + [mtmsr(10), isync()]
        p += li32(10, phys_hnd) + [stw(10, slot_off, 12)]
        p += [bl_rel(4), mfspr(30, SPR_LR), addi(30, 30, 8 * 4), mtspr(SPR_LR, 30)]
        p += li32(10, 0x00009032) + [mtmsr(10), isync()]
    else:
        p += li32(10, phys_hnd) + [stw(10, slot_off, 12)]
        p += [bl_rel(4), mfspr(30, SPR_LR), addi(30, 30, 8 * 4), mtspr(SPR_LR, 30)]
        p += li32(10, 0x80000010) + [mtspr(22, 10), isync()]
    b_self_pc = CODE_BASE + 4 * len(p)
    p += [b_rel(0)]
    # Continuation: rfi restored EE=1 (also re-assert EE=1 via mtmsr) across trailing
    # nops so an unacknowledged/re-latched interrupt would fire a duplicate, then
    # snapshot MSR into r19 to prove EE=1 was live during the trailing window.
    p += li32(10, 0x00009032) + [mtmsr(10), isync(), nop(), nop(), nop(), mfmsr(19)]
    p += li32(10, 0x00001000) + [mtmsr(10), isync(), mtspr(SPR_LR, 31), blr()]
    return p, b_self_pc

def main():
    home = Path(tempfile.mkdtemp(prefix="ss-nk-phys-sprg3-"))
    (home / "prefs").write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    failures = []
    passed = 0

    def check(name: str, cond: bool, detail: str = ""):
        nonlocal passed
        if cond:
            passed += 1
            print(f"NK-PHYS-SPRG3 {name} PASS{' ' + detail if detail else ''}")
        else:
            failures.append(f"{name}: {detail}")
            print(f"NK-PHYS-SPRG3 {name} FAIL {detail}")

    for jit in (False, True):
        mode = "jit" if jit else "interp"

        # 1. DEC and EXT split-view tests
        for kind, slot_off, phys_hnd, tag, knob in (
            ("dec", 0x24, PHYS_DEC_HND, 0x22222222, "NS_TEST_DEC_PENDING"),
            ("ext", 0x14, PHYS_EXT_HND, 0x11111111, "NS_TEST_HOST_IRQ"),
        ):
            for arm, log_val in (
                ("equal", phys_hnd),
                ("zero-logical", 0),
                ("stale-logical", STALE_HND),
            ):
                prog, b_self, w_pc = build_async_split_program(slot_off, phys_hnd, tag, log_val)
                rc, regs, out = run_ss(home, prog, jit, {
                    knob: "1",
                    "NS_JIT_INTERP_RANGE": f"{w_pc:08x}-{w_pc + 8:08x}",
                })
                ok = (
                    rc == 0
                    and regs
                    and gpr(regs, 25) == tag
                    and gpr(regs, 26) == log_val
                    and gpr(regs, 21) in (b_self - 4, b_self)
                    and (gpr(regs, 22) & 0xFFFF) == 0xB032
                    and (gpr(regs, 20) & 0x8030) == 0  # EE/IR/DR cleared on entry
                    and gpr(regs, 23) == 0x10FFC000    # SPRG1 = caller r1
                    and gpr(regs, 24) == gpr(regs, 30) # SPRG2 = caller LR
                )
                check(f"{kind}.{arm}.{mode}", ok,
                      f"rc={rc} r25={regs.get('GPR25')} r26={regs.get('GPR26')} "
                      f"srr0={regs.get('GPR21')} msr={regs.get('GPR20')}")

        # 2. SC split-view control
        for arm, log_val in (("equal", PHYS_SC_HND), ("stale-logical", STALE_HND)):
            prog, w_pc = build_sc_split_program(log_val)
            rc, regs, out = run_ss(home, prog, jit, {
                "NS_JIT_INTERP_RANGE": f"{w_pc:08x}-{w_pc + 8:08x}",
            })
            ok = (
                rc == 0
                and regs
                and gpr(regs, 25) == 0x33333333
                and gpr(regs, 26) == log_val
                and gpr(regs, 28) == PHYS_SC_HND  # stub r1 = handler
                and gpr(regs, 29) == 0x00000C24   # stub LR = 0xc24
                and gpr(regs, 23) == 0x10FFC000   # SPRG1 = caller r1
                and gpr(regs, 24) == gpr(regs, 30) # SPRG2 = caller LR
            )
            check(f"sc.{arm}.{mode}", ok,
                  f"rc={rc} r25={regs.get('GPR25')} r26={regs.get('GPR26')} "
                  f"r1={regs.get('GPR28')} lr={regs.get('GPR29')}")

        # 3. 0x800 FP & 0xF20 AltiVec split-view slot + handler-prefix audit
        for kind, is_fp, gate_env, tag, log_line in (
            ("fp800", True, "NS_FP_GATE", 0x80080000, "[FP-GATE] F800 #1 kind=fp"),
            ("vecf20", False, "NS_VEC_GATE", 0xF20F2000, "[VEC-GATE] F20 #1 kind=shared"),
        ):
            for arm, log_val in (
                ("zero-logical", 0),
                ("stale-logical", STALE_HND),
                ("equal-slot-bad-log-prefix", PHYS_HND),
            ):
                prog, w_pc, g_pc = build_unavail_split_program(is_fp, log_val, corrupt_phys_prefix=False)
                rc, regs, out = run_ss(home, prog, jit, {
                    gate_env: "1",
                    "NS_LAZY_GATE_SPLIT": "1",
                    "NS_JIT_INTERP_RANGE": f"{w_pc:08x}-{w_pc + 20:08x}",
                })
                ok = (
                    rc == 0
                    and regs
                    and gpr(regs, 25) == tag
                    and gpr(regs, 26) == log_val
                    and gpr(regs, 27) == nop()   # proves logical handler view was corrupted!
                    and gpr(regs, 21) == g_pc    # SRR0 = gated instruction
                    and (gpr(regs, 22) & 0xFFFF) == 0x1032
                    and (gpr(regs, 20) & 0x8030) == 0
                    and gpr(regs, 23) == 0x10FFC000
                    and gpr(regs, 24) == gpr(regs, 30)
                    and log_line in out
                )
                check(f"{kind}.{arm}.{mode}", ok,
                      f"rc={rc} r25={regs.get('GPR25')} r26={regs.get('GPR26')} r27={regs.get('GPR27')} srr0={regs.get('GPR21')}")

            # Negative control: corrupted PHYSICAL prefix must refuse + disarm (not enter handler)
            prog, w_pc, _ = build_unavail_split_program(is_fp, STALE_HND, corrupt_phys_prefix=True)
            rc, regs, out = run_ss(home, prog, jit, {
                gate_env: "1",
                "NS_LAZY_GATE_SPLIT": "1",
                "NS_JIT_INTERP_RANGE": f"{w_pc:08x}-{w_pc + 20:08x}",
            })
            ok = (
                rc == 0
                and regs
                and gpr(regs, 25) != tag
                and gpr(regs, 25) != 0xDEADDEAD
                and "DISARMED:" in out
            )
            check(f"{kind}.bad-phys-prefix-refused.{mode}", ok,
                  f"rc={rc} r25={regs.get('GPR25')}")

        # 4. Pending-across-failure single-delivery retry (EXT and DEC)
        for kind, is_ext, knob in (
            ("ext-retry", True, "NS_TEST_HOST_IRQ"),
            ("dec-retry", False, "NS_TEST_DEC_PENDING"),
        ):
            prog, b_self = build_retry_program(is_ext)
            rc, regs, out = run_ss(home, prog, jit, {knob: "1", "NS_TEST_EXC_STATS": "1"})
            stop_tok = "EXT-injection STOP" if is_ext else "DEC-injection STOP"
            # Note: OpenPIC IACK/EOI acknowledgement is unit-tested in test_exc_inject.cpp;
            # here EXCSTAT proves host-irq latch consumption (edges=1 consumed=1 pending=0).
            stats_ok = (
                ("delivered_ext=1" in out and "edges=1 consumed=1" in out and "pending=0" in out)
                if is_ext else ("delivered_dec=1" in out)
            )
            ok = (
                rc == 0
                and regs
                and gpr(regs, 25) == 1
                and gpr(regs, 21) in (b_self - 4, b_self)
                and (gpr(regs, 19) & 0x8000) == 0x8000
                and out.count(stop_tok) >= 2
                and stats_ok
            )
            check(f"{kind}.{mode}", ok,
                  f"rc={rc} deliveries(r25)={regs.get('GPR25')} cont_msr(r19)={regs.get('GPR19')} "
                  f"srr0={regs.get('GPR21')} stops={out.count(stop_tok)}")

        # 5. Live bad-base / overflow / unaligned SPRG3 refusal controls (no jump to junk)
        for bad_name, bad_sprg3 in (
            ("zero", 0),
            ("deadbeef", 0xDEADBEEF),
            ("all-f", 0xFFFFFFFF),
            ("ext-overflow", 0xFFFFFFEC),
            ("unaligned", PHYS_TBL + 2),
        ):
            p_bad = [mfspr(31, SPR_LR)]
            p_bad += li32(11, 0x10050000) + [mtspr(25, 11)]
            p_bad += li32(11, 0x1004E000) + li32(10, 0x10051000) + [stw(11, -4, 11), stw(10, -0x14, 11), mtspr(SPR_SPRG0, 11)]
            p_bad += li32(25, 0)
            p_bad += li32(12, PHYS_EXT_HND) + emit_store_words(12, 0, handler_stub(0, incr_reg=25))
            # Populate valid FP/VEC handler prefixes + stubs at PHYS_HND / PHYS_HND+0x1000
            fp_bad_words = list(FP_PREFIX) + [b_rel(0x40 - 4 * len(FP_PREFIX))]
            vec_bad_words = list(VEC_PREFIX) + [b_rel(0x40 - 4 * len(VEC_PREFIX))]
            p_bad += li32(12, PHYS_HND) + emit_store_words(12, 0, fp_bad_words)
            p_bad += emit_store_words(12, 0x40, handler_stub(0, incr_reg=25))
            p_bad += li32(12, PHYS_HND + 0x1000) + emit_store_words(12, 0, vec_bad_words)
            p_bad += emit_store_words(12, 0x40, handler_stub(0, incr_reg=25))
            # Plant nonzero valid handler pointers at low-memory [0x0] (wrap target for
            # 0xFFFFFFEC+0x14), [0x14] (SPRG3=0 EXT), [0x20] (SPRG3=0 FP), and [0x3c]
            # (SPRG3=0 VEC) so refusal must reject before dereferencing low memory.
            p_bad += li32(10, PHYS_EXT_HND) + [stw(10, 0x0, 0), stw(10, 0x14, 0)]
            p_bad += li32(10, PHYS_HND) + [stw(10, 0x20, 0)]
            p_bad += li32(10, PHYS_HND + 0x1000) + [stw(10, 0x3C, 0)]
            p_bad += li32(12, bad_sprg3) + [mtspr(SPR_SPRG3, 12)]
            p_bad += li32(10, 0x00009032) + [mtmsr(10), isync(), nop(), nop()]
            # Also verify FP/VEC unavailable with bad SPRG3 refuses cleanly without jumping
            p_bad += [lfd(1, 0, 1), vor(0, 0, 0)]
            p_bad += li32(10, 0x00001000) + [mtmsr(10), isync(), mtspr(SPR_LR, 31), blr()]
            rc, regs, out = run_ss(home, p_bad, jit, {
                "NS_TEST_HOST_IRQ": "1",
                "NS_FP_GATE": "1",
                "NS_VEC_GATE": "1",
            })
            ok = (
                rc == 0
                and regs
                and gpr(regs, 25) == 0
                and "EXT-injection STOP" in out
                and "[FP-GATE] UNRESOLVED" in out
                and "[VEC-GATE] UNRESOLVED" in out
            )
            check(f"bad-sprg3.{bad_name}.{mode}", ok,
                  f"rc={rc} r25={regs.get('GPR25')}")

    total = passed + len(failures)
    score = (passed * 100 // total) if total else 0
    print(f"METRIC pass={passed} fail={len(failures)} total={total} score={score}")
    if failures:
        sys.exit(1)

if __name__ == "__main__":
    main()
