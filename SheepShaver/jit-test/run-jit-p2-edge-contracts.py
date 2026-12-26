#!/usr/bin/env python3
"""Issue #205 Sections 1 & 2 (Phase 2): Remaining offline JIT / CPU edge contracts.

Covers 3 offline contracts with explicit negative controls / mutant kills (no boot,
no ROM, no guest disk, no speed claim):
  1. Pending FP exception with FEX already set:
     - Isolated fixture crossing mtmsr and rfi with neither enable, FE0, FE1, or
       FE0|FE1, with and without ZE.
     - Confirms derived FEX before and after crossing (including direct-write
       refusal and clear-enable controls), verifies MSR[FE0/FE1] readback and
       interp==JIT parity, and records vector entry, SRR0, and SRR1 as strictly
       [OBSERVATIONAL] (no FP exception policy change without hardware evidence).
     - Negative controls: skip-ZE, drop-FE, corrupt-SRR0.
  2. Interrupt injection at each permitted JIT loop exit:
     - Native AArch64 fixture exercising mid-loop interrupt arrival at all 6
       permitted JIT loop exits (sl-bdnz, sl-bc with sunk CR, sl-bdnzc,
       chain-2blk, indirect-blr-ras, indirect-fallthrough), verifying handler-entry
       coherence and post-rfi resume state.
     - 6 explicit skipped-poll mutants (one per exit) proving a deliberately
       skipped PPCR_SPCFLAGS poll fails the test.
     - Full-CPU Interpreter vs JIT differential sweep of a real DEC interrupt
       (ExcEnter -> custom PPC handler at 0x1000C000 -> rfi) across every
       segment exit of a segmented loop (preheader, bdnz, bc, chained, bl/blr),
       comparing handler-captured state and post-rfi return state byte-for-byte,
       plus a skipped-EE-edge negative control.
  3. Guest PC reporting across invalid opcodes and selectors + handled VM fault:
     - Child-process matrix for invalid PPC opcodes at distinct guest PCs
       (NS_ILLEGAL_OPCODE_STOP=1 and default harness mode) in interp & JIT,
       confirming exact dispatch PC before a trailing sentinel executes.
     - Bogus NATIVE_OP selector and out-of-catalog EMUL_OP selector child checks
       confirming fail-stop and exact guest dispatch PC (pc=<hex>) before the
       trailing sentinel executes, plus wrong-PC negative controls.
       (emul_op.cpp:4545 also prints EmulOp's existing 68k pc parameter, though
       all 64 6-bit execute_sheep slots are occupied so offline PPC snippets
       hit execute_emul_op()'s [NW-VM-SHADOW] REFUSED fail-stop instead.)
     - Handled VM fault resumption checks: canonical Data-MMU permission fault
       + rfi retry (interp & JIT on arm64) and production Mach past-RAM
       unassigned recovery + fatal rollback control (Darwin arm64).
     - Negative controls: wrong dispatch PC, sentinel executed, unhandled VM fault.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_BIN = HERE.parent / "src/Unix/SheepShaver"

CODE_BASE = 0x10004000
HANDLER_PC = 0x1000C000
DATA_BASE = 0x10012000


def li(rd: int, simm: int) -> int:
    return (14 << 26) | (rd << 21) | (simm & 0xFFFF)


def lis(rd: int, simm: int) -> int:
    return (15 << 26) | (rd << 21) | (simm & 0xFFFF)


def addi(rd: int, ra: int, simm: int) -> int:
    return (14 << 26) | (rd << 21) | (ra << 16) | (simm & 0xFFFF)


def ori(ra: int, rs: int, uimm: int) -> int:
    return (24 << 26) | (rs << 21) | (ra << 16) | (uimm & 0xFFFF)


def mr(ra: int, rs: int) -> int:
    return (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)


def lwz(rd: int, ra: int, d: int) -> int:
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def stw(rs: int, ra: int, d: int) -> int:
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def stfd(frs: int, ra: int, d: int) -> int:
    return (54 << 26) | (frs << 21) | (ra << 16) | (d & 0xFFFF)


def cmpw(crf: int, ra: int, rb: int) -> int:
    return (31 << 26) | (crf << 23) | (ra << 16) | (rb << 11) | (0 << 1)


def cmpwi(crf: int, ra: int, simm: int) -> int:
    return (11 << 26) | (crf << 23) | (ra << 16) | (simm & 0xFFFF)


def bc(bo: int, bi: int, bd_bytes: int) -> int:
    return (16 << 26) | (bo << 21) | (bi << 16) | (bd_bytes & 0xFFFC)


def b_rel(li_bytes: int) -> int:
    return (18 << 26) | (li_bytes & 0x03FFFFFC)


def bl_rel(li_bytes: int) -> int:
    return (18 << 26) | (li_bytes & 0x03FFFFFC) | 1


def blr() -> int:
    return 0x4E800020


def nop() -> int:
    return 0x60000000


def mtfsb0(bit: int) -> int:
    return (63 << 26) | (bit << 21) | (70 << 1)


def mtfsb1(bit: int) -> int:
    return (63 << 26) | (bit << 21) | (38 << 1)


def mffs(frd: int) -> int:
    return (63 << 26) | (frd << 21) | (583 << 1)


def mfmsr(rd: int) -> int:
    return (31 << 26) | (rd << 21) | (83 << 1)


def mtmsr(rs: int) -> int:
    return (31 << 26) | (rs << 21) | (146 << 1)


def mfcr(rd: int) -> int:
    return (31 << 26) | (rd << 21) | (19 << 1)


def mfspr(rd: int, spr: int) -> int:
    spr_enc = ((spr & 31) << 16) | (((spr >> 5) & 31) << 11)
    return (31 << 26) | (rd << 21) | spr_enc | (339 << 1)


def mtspr(spr: int, rs: int) -> int:
    spr_enc = ((spr & 31) << 16) | (((spr >> 5) & 31) << 11)
    return (31 << 26) | (rs << 21) | spr_enc | (467 << 1)


def dcbst(ra: int, rb: int) -> int:
    return (31 << 26) | (ra << 16) | (rb << 11) | (54 << 1)


def sync_op() -> int:
    return (31 << 26) | (598 << 1)


def icbi(ra: int, rb: int) -> int:
    return (31 << 26) | (ra << 16) | (rb << 11) | (982 << 1)


def isync() -> int:
    return (19 << 26) | (150 << 1)


def rfi() -> int:
    return 0x4C000064


def load_u32(rd: int, val: int) -> list[int]:
    return [lis(rd, (val >> 16) & 0xFFFF), ori(rd, rd, val & 0xFFFF)]


def is_arm64() -> bool:
    return platform.machine().lower() in ("arm64", "aarch64")


def is_darwin_arm64() -> bool:
    return platform.system() == "Darwin" and is_arm64()


def clean_env(home: Path) -> dict[str, str]:
    env = {
        k: v
        for k, v in os.environ.items()
        if not k.startswith("NS_") and not k.startswith("JIT_SELFTEST_")
    }
    env["HOME"] = str(home)
    env["SDL_VIDEODRIVER"] = "dummy"
    return env


def run_ss(
    binary: Path,
    prefs: Path,
    home: Path,
    extra: dict[str, str],
    timeout: int = 30,
) -> tuple[int, str]:
    env = clean_env(home)
    env.update(extra)
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return proc.returncode, proc.stdout + proc.stderr


def parse_regdump(text: str) -> tuple[str | None, dict[str, int]]:
    m = re.search(r"^(REGDUMP:.*)$", text, re.MULTILINE)
    if not m:
        return None, {}
    line = m.group(1)
    regs: dict[str, int] = {}
    for k, v in re.findall(r"\b([A-Z0-9]+)=([0-9a-fA-F]+)\b", line):
        regs[k] = int(v, 16)
    return line, regs


def jit_modes() -> tuple[str, ...]:
    return ("0", "1") if is_arm64() else ("0",)


# ---------------------------------------------------------------------------
# Contract 1: Pending FP exception with FEX already set
# ---------------------------------------------------------------------------

def build_fp_fex_program(
    op: str,
    ze: int,
    fe_bits: int,
    *,
    mut_skip_ze: bool = False,
    mut_drop_fe: bool = False,
    mut_corrupt_srr0: bool = False,
) -> tuple[list[int], int, int]:
    """Return (ppc_words, expected_srr0, expected_msr)."""
    target_msr = 0x2000 | (0 if mut_drop_fe else fe_bits)
    w: list[int] = [mtfsb1(5)]  # ZX (bit 5 -> 0x04000000)
    if ze and not mut_skip_ze:
        w.append(mtfsb1(27))  # ZE (bit 27 -> 0x00000010) -> derives FEX=1
    # Read pre-crossing FPSCR into r3
    w += [mffs(0), stfd(0, 1, 0x100), lwz(3, 1, 0x104)]
    if op == "mtmsr":
        seed_srr0 = 0x10005554 if mut_corrupt_srr0 else 0x10005550
        w += [
            *load_u32(6, seed_srr0),
            mtspr(26, 6),
            li(7, 0x1234),
            mtspr(27, 7),
            li(8, target_msr),
            mtmsr(8),
        ]
        expected_srr0 = 0x10005550
    else:
        # Target PC is the instruction right after rfi (6 words ahead)
        target_pc = CODE_BASE + (len(w) + 6) * 4
        seed_srr0 = target_pc + 4 if mut_corrupt_srr0 else target_pc
        w += [
            *load_u32(6, seed_srr0),
            mtspr(26, 6),
            li(7, target_msr),
            mtspr(27, 7),
            rfi(),
        ]
        expected_srr0 = target_pc
    # Post-crossing snapshot: r4=MSR, r5=SRR0, r6=SRR1, r7=FPSCR, r9=sentinel
    w += [
        mfmsr(4),
        mfspr(5, 26),
        mfspr(6, 27),
        mffs(1),
        stfd(1, 1, 0x108),
        lwz(7, 1, 0x10C),
        li(9, 0x5A5A),
    ]
    return w, expected_srr0, 0x2000 | fe_bits


def verify_fp_fex_cell(
    binary: Path,
    prefs: Path,
    home: Path,
    op: str,
    ze: int,
    mode_name: str,
    fe_bits: int,
    *,
    mut_skip_ze: bool = False,
    mut_drop_fe: bool = False,
    mut_corrupt_srr0: bool = False,
) -> tuple[bool, str, dict]:
    words, want_srr0, want_msr = build_fp_fex_program(
        op,
        ze,
        fe_bits,
        mut_skip_ze=mut_skip_ze,
        mut_drop_fe=mut_drop_fe,
        mut_corrupt_srr0=mut_corrupt_srr0,
    )
    hex_str = " ".join(f"{x:08x}" for x in words)
    base_env = {
        "NS_MACHINE": "newworld",
        "NS_EXC_BARE": "1",
        "NS_NW_DEC_PUBLISHED": "0",
        "NS_M18_NK_SUPERVISOR": "0",
        "NS_TEST_MSR": "0x00002000",
        "NS_TEST_DUMP": "1",
        "NS_TEST_HEX": hex_str,
    }
    dumps: dict[str, str] = {}
    parsed: dict[str, dict[str, int]] = {}
    for jit in jit_modes():
        rc, text = run_ss(binary, prefs, home, {**base_env, "NS_TEST_JIT": jit})
        line, regs = parse_regdump(text)
        if rc != 0 or line is None:
            return False, f"fp-fex:run-failed(jit={jit},rc={rc})", {}
        dumps[jit] = line
        parsed[jit] = regs
    if "1" in dumps and dumps["0"] != dumps["1"]:
        return False, "fp-fex:interp-jit-mismatch", {}
    r = parsed["0"]
    pre_fpscr = r["GPR3"]
    post_msr = r["GPR4"]
    srr0 = r["GPR5"]
    srr1 = r["GPR6"]
    post_fpscr = r["GPR7"]
    sentinel = r["GPR9"]
    pre_fex = (pre_fpscr >> 30) & 1
    post_fex = (post_fpscr >> 30) & 1
    want_fpscr = 0xC4000010 if ze else 0x84000000
    if pre_fex != ze or pre_fpscr != want_fpscr:
        return False, "fp-fex:derived-fex-mismatch", {}
    if post_fex != ze or post_fpscr != want_fpscr:
        return False, "fp-fex:post-fex-mismatch", {}
    if post_msr != want_msr:
        return False, "fp-fex:msr-fe-mismatch", {}
    if srr0 != want_srr0:
        return False, "fp-fex:srr0-mismatch", {}
    vec_entry = "none" if sentinel == 0x5A5A else f"vector_or_redirect(sentinel={sentinel:08x})"
    rec = {
        "op": op,
        "ze": ze,
        "msr_mode": mode_name,
        "derived_fex": pre_fex,
        "pre_fpscr": f"{pre_fpscr:08x}",
        "post_msr": f"{post_msr:08x}",
        "vector_entry": vec_entry,
        "srr0": f"{srr0:08x}",
        "srr1": f"{srr1:08x}",
        "policy": "observational-pending-hardware-evidence",
    }
    return True, "PASS", rec


def run_contract_1_fp_fex(binary: Path, prefs: Path, home: Path, results: list[dict]) -> None:
    print("=== Contract 1: Pending FP exception with FEX already set ===")
    # Architectural FEX derivation controls:
    # (a) mtfsb1 1 (direct write to FEX) must NOT forge FEX when ZE=0.
    # (b) mtfsb0 27 (clear ZE) must drop derived FEX back to 0 while keeping FX|ZX.
    ctrl_words = [
        mtfsb1(5),           # ZX=1, ZE=0 -> FPSCR=0x84000000
        mtfsb1(1),           # attempt direct write to FEX (must be ignored)
        mffs(0), stfd(0, 1, 0x100), lwz(3, 1, 0x104),
        mtfsb1(27),          # ZE=1 -> derived FEX=1 (0xC4000010)
        mffs(1), stfd(1, 1, 0x108), lwz(4, 1, 0x10C),
        mtfsb0(27),          # clear ZE -> derived FEX=0, FX|ZX remain (0x84000000)
        mffs(2), stfd(2, 1, 0x110), lwz(5, 1, 0x114),
    ]
    hex_ctrl = " ".join(f"{x:08x}" for x in ctrl_words)
    ctrl_dumps = {}
    ctrl_regs = {}
    for jit in jit_modes():
        rc, text = run_ss(
            binary, prefs, home,
            {"NS_TEST_DUMP": "1", "NS_TEST_HEX": hex_ctrl, "NS_TEST_JIT": jit},
        )
        line, regs = parse_regdump(text)
        assert rc == 0 and line is not None, ("fp-fex-controls", jit, rc)
        ctrl_dumps[jit] = line
        ctrl_regs[jit] = regs
    if "1" in ctrl_dumps:
        assert ctrl_dumps["0"] == ctrl_dumps["1"], "fp-fex-controls interp!=jit"
    cr = ctrl_regs["0"]
    assert cr["GPR3"] == 0x84000000, f"mtfsb1 1 forged FEX: {cr['GPR3']:08x}"
    assert cr["GPR4"] == 0xC4000010, f"mtfsb1 27 did not derive FEX: {cr['GPR4']:08x}"
    assert cr["GPR5"] == 0x84000000, f"mtfsb0 27 did not drop FEX: {cr['GPR5']:08x}"
    print("[FP-FEX] case=derived-fex-controls direct_write_refused=0x84000000 ze_set=0xc4000010 ze_clear=0x84000000 PASS")
    results.append({"contract": 1, "case": "derived-fex-controls", "status": "PASS"})

    modes = (("none", 0x0000), ("FE0", 0x0800), ("FE1", 0x0100), ("FE0|FE1", 0x0900))
    for op in ("mtmsr", "rfi"):
        for ze in (0, 1):
            for mode_name, fe_bits in modes:
                ok, why, rec = verify_fp_fex_cell(binary, prefs, home, op, ze, mode_name, fe_bits)
                assert ok, (op, ze, mode_name, why)
                print(
                    f"[FP-FEX] [OBSERVATIONAL] op={op} ze={ze} msr_mode={mode_name} "
                    f"derived_fex={rec['derived_fex']} post_msr={rec['post_msr']} "
                    f"vector_entry={rec['vector_entry']} srr0={rec['srr0']} srr1={rec['srr1']} PASS"
                )
                results.append({"contract": 1, "case": f"{op}-ze{ze}-{mode_name}", "status": "PASS", **rec})

    # Negative controls / mutants for Contract 1
    fp_mutants = (
        ("mutant-fex-skip-ze", "mtmsr", 1, "FE0", 0x0800, {"mut_skip_ze": True}, "fp-fex:derived-fex-mismatch"),
        ("mutant-msr-drop-fe", "mtmsr", 1, "FE0", 0x0800, {"mut_drop_fe": True}, "fp-fex:msr-fe-mismatch"),
        ("mutant-srr0-corrupt", "mtmsr", 1, "FE1", 0x0100, {"mut_corrupt_srr0": True}, "fp-fex:srr0-mismatch"),
    )
    for mname, op, ze, mlabel, fbits, kwargs, want_why in fp_mutants:
        ok, why, _ = verify_fp_fex_cell(binary, prefs, home, op, ze, mlabel, fbits, **kwargs)
        assert not ok and why == want_why, (mname, ok, why, want_why)
        print(f"[FP-FEX] {mname} EXPECTED_FAIL_CAUGHT reason={why}")
        results.append({"contract": 1, "case": mname, "status": "EXPECTED_FAIL_CAUGHT", "reason": why})


# ---------------------------------------------------------------------------
# Contract 2: Interrupt injection at each permitted JIT loop exit
# ---------------------------------------------------------------------------

def build_segmented_irq_sweep_program(
    sweep_site: str, *, mut_skip_ee: bool = False
) -> tuple[list[int], int]:
    """Build a segmented PPC loop (bdnz, bc, chained 2-blk, bl/blr) with a real
    PPC interrupt handler planted at 0x1000C000 that captures SRR0/SRR1/MSR/CR/CTR/
    GPR4/GPR6/MEM[0], records MEM[4]=0xCAFE0001, increments r28, and returns via rfi.
    Returns (ppc_words, expected_srr0_pc)."""
    handler = [
        mfspr(20, 26),            # r20 = SRR0
        mfspr(21, 27),            # r21 = SRR1
        mfmsr(22),                # r22 = handler MSR (0x1040)
        mfcr(23),                 # r23 = CR at handler entry
        mfspr(24, 9),             # r24 = CTR at handler entry
        mr(25, 4),                # r25 = loop iter counter r4
        mr(26, 6),                # r26 = loop accumulator r6
        lwz(27, 5, 0),            # r27 = MEM[0] at handler entry
        stw(27, 5, 8),            # MEM[8] = observed MEM[0]
        addi(28, 28, 1),          # r28 = handler_count++
        *load_u32(12, 0xCAFE0001),
        stw(12, 5, 4),            # MEM[4] = handler marker
        rfi(),
    ]

    w: list[int] = []
    # 1. Plant handler words at 0x1000C000 and make I-cache coherent
    w += load_u32(11, HANDLER_PC)
    for idx, hw in enumerate(handler):
        off = idx * 4
        w += [*load_u32(12, hw), stw(12, 11, off)]
    w += [li(12, 0), dcbst(11, 12), sync_op(), icbi(11, 12), isync()]
    w += [li(12, 32), dcbst(11, 12), sync_op(), icbi(11, 12), isync()]

    # 2. Initialize loop state & RAM cells
    w += [
        *load_u32(5, DATA_BASE),
        li(4, 0),
        li(6, 0),
        li(28, 0),
        stw(4, 5, 0),
        stw(4, 5, 4),
        stw(4, 5, 8),
        *load_u32(10, 0x00007072 if mut_skip_ee else 0x0000F072),  # MSR with EE=1 (or 0 for mutant)
    ]

    expected_srr0 = 0

    def emit_irq_edge() -> None:
        nonlocal expected_srr0
        w.append(mtmsr(10))
        expected_srr0 = CODE_BASE + len(w) * 4

    # Segment 0: preheader exit
    if sweep_site == "seg0_preheader":
        emit_irq_edge()

    # Segment 1: counted bdnz loop (8 iterations: r4 += 1, r6 += 3)
    w += [li(7, 8), mtspr(9, 7)]
    bdnz_top = len(w)
    w += [addi(4, 4, 1), addi(6, 6, 3), stw(4, 5, 0)]
    w.append(bc(16, 0, (bdnz_top - len(w)) * 4))  # bdnz bdnz_top
    if sweep_site == "seg1_bdnz":
        emit_irq_edge()

    # Segment 2: conditional bc loop (8 iterations: r4 += 1, r6 += 5, until r4 == 16)
    w.append(li(7, 16))
    bc_top = len(w)
    w += [addi(4, 4, 1), addi(6, 6, 5), stw(4, 5, 0), cmpw(0, 4, 7)]
    w.append(bc(4, 2, (bc_top - len(w)) * 4))  # bne cr0, bc_top
    if sweep_site == "seg2_bc":
        emit_irq_edge()

    # Segment 3: chained 2-block loop (4 iterations: r4 += 1, r6 += 7, until r4 == 20)
    w.append(li(7, 20))
    c_b1 = len(w)
    w += [addi(4, 4, 1), stw(4, 5, 0), cmpw(0, 4, 7)]
    c_beq_idx = len(w)
    w.append(0)  # placeholder beq c_done
    w.append(b_rel(8))  # jump over nop to c_b2
    w.append(nop())
    w += [addi(6, 6, 7), b_rel((c_b1 - (len(w) + 1)) * 4)]
    c_done = len(w)
    w[c_beq_idx] = bc(12, 2, (c_done - c_beq_idx) * 4)
    if sweep_site == "seg3_chained":
        emit_irq_edge()

    # Segment 4: bl / blr indirect sub-loop (4 iterations: r4 += 1, r6 += 11, until r4 == 24)
    # Save and restore LR (r19) so the harness-appended trailing blr returns to EXEC_RETURN.
    w += [mfspr(19, 8), li(7, 24)]
    blr_loop = len(w)
    bl_idx = len(w)
    w.append(0)  # placeholder bl leaf
    w += [cmpw(0, 4, 7), bc(4, 2, (blr_loop - (len(w) + 1)) * 4)]
    b_past_leaf_idx = len(w)
    w.append(0)  # placeholder b after_leaf
    leaf_idx = len(w)
    w += [addi(4, 4, 1), addi(6, 6, 11), stw(4, 5, 0), blr()]
    after_leaf = len(w)
    w[bl_idx] = bl_rel((leaf_idx - bl_idx) * 4)
    w[b_past_leaf_idx] = b_rel((after_leaf - b_past_leaf_idx) * 4)
    w.append(mtspr(8, 19))
    if sweep_site == "seg4_blr":
        emit_irq_edge()

    # Final tail: capture RAM words into r29, r30, r31 so REGDUMP diffs memory too
    w += [
        addi(4, 4, 100),  # proves post-rfi continuation completed
        lwz(29, 5, 0),    # final MEM[0]
        lwz(30, 5, 4),    # MEM[4] == 0xCAFE0001
        lwz(31, 5, 8),    # MEM[8] == MEM[0] observed at handler entry
    ]
    return w, expected_srr0


def run_contract_2_irq_loop_exits(binary: Path, prefs: Path, home: Path, results: list[dict]) -> None:
    print("=== Contract 2: Interrupt injection at each permitted JIT loop exit ===")

    # 2A: Native AArch64 JIT loop-exit poll + 6 skipped-poll mutants
    if is_arm64():
        base_fixture = {
            "NS_TEST_HEX": "60000000",
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": "1",
            "NS_TEST_JIT_CONTENT_REUSE": "1",
            "JIT_SELFTEST_IRQ_LOOP_ONLY": "1",
        }
        rc, text = run_ss(binary, prefs, home, base_fixture, timeout=60)
        assert rc == 0, ("irq-loop-native", rc, text[-2000:])
        assert "[JIT-IRQ-LOOP-SELFTEST] PASS\n" in text, ("irq-loop-native", text[-2000:])
        assert "GPR3=00000001" in text, ("irq-loop-native-gpr3", text[-1000:])
        native_cases = (
            "sl-bdnz",
            "sl-bc",
            "sl-bdnzc",
            "chain-2blk",
            "indirect-blr-ras",
            "indirect-fallthrough",
        )
        for cname in native_cases:
            m = re.search(rf"(\[JIT-IRQ-LOOP-SELFTEST\] case={re.escape(cname)} [^\n]+PASS)", text)
            assert m, (cname, text[-2000:])
            print(m.group(1))
            results.append({"contract": 2, "case": f"native-{cname}", "status": "PASS"})

        # 6 explicit skipped-poll mutants: each MUST fail with exact poll-missed reason
        poll_mutants = (
            ("skip-poll-sl-bdnz",      "FAIL reason=irq-loop:sl-bdnz:poll-missed"),
            ("skip-poll-sl-bc",        "FAIL reason=irq-loop:sl-bc:poll-missed"),
            ("skip-poll-sl-bdnzc",     "FAIL reason=irq-loop:sl-bdnzc:poll-missed"),
            ("skip-poll-chain-2blk",   "FAIL reason=irq-loop:chain-2blk:poll-missed"),
            ("skip-poll-indirect-blr", "FAIL reason=irq-loop:indirect-blr:poll-missed"),
            ("skip-poll-indirect-ft",  "FAIL reason=irq-loop:indirect-ft:poll-missed"),
        )
        for mname, want_reason in poll_mutants:
            rc, text = run_ss(
                binary, prefs, home,
                {**base_fixture, "JIT_SELFTEST_IRQ_LOOP_MUTANT": mname},
                timeout=60,
            )
            assert "[JIT-IRQ-LOOP-SELFTEST] FAIL\n" in text, (mname, rc, text[-1500:])
            assert "GPR3=00000000" in text, (mname, "expected GPR3=0")
            assert want_reason in text, (mname, want_reason, text[-1500:])
            print(f"[JIT-IRQ-LOOP-SELFTEST] mutant={mname} EXPECTED_FAIL_CAUGHT ({want_reason})")
            results.append({
                "contract": 2,
                "case": f"mutant-{mname}",
                "status": "EXPECTED_FAIL_CAUGHT",
                "reason": want_reason,
            })
    else:
        print("[JIT-IRQ-LOOP-SELFTEST] native-a64-loop-exits UNMEASURED (requires arm64/aarch64 host)")
        results.append({"contract": 2, "case": "native-a64-loop-exits", "status": "UNMEASURED"})

    # 2B: Full-CPU Interpreter vs JIT differential sweep across every segment exit
    # Expected final totals after all 4 segments + trailing +100:
    #   seg1 (bdnz):    8 iters -> r4=8,  r6=24
    #   seg2 (bc):      8 iters -> r4=16, r6=24+40=64
    #   seg3 (chained): 4 iters -> r4=20, r6=64+21=85 (last iter branches beq before B2)
    #   seg4 (bl/blr):  4 iters -> r4=24, r6=85+44=129
    #   tail (+100):    r4=124, MEM[0]=24, MEM[4]=0xCAFE0001
    sweep_specs = (
        ("seg0_preheader", 0,  0,   0),
        ("seg1_bdnz",      8,  24,  8),
        ("seg2_bc",        16, 64,  16),
        ("seg3_chained",   20, 85,  20),
        ("seg4_blr",       24, 129, 24),
    )
    for site, want_r4_irq, want_r6_irq, want_mem0_irq in sweep_specs:
        words, want_srr0 = build_segmented_irq_sweep_program(site)
        hex_str = " ".join(f"{x:08x}" for x in words)
        env = {
            "NS_MACHINE": "newworld",
            "NS_EXC_BARE": "1",
            "NS_NW_DEC_PUBLISHED": "0",
            "NS_M18_NK_SUPERVISOR": "0",
            "NS_TEST_DEC_PENDING": "1",
            "NS_TEST_MSR": "0x00007072",
            "NS_EXC_ENTRY": f"0x{HANDLER_PC:08X},0",
            "NS_TEST_EXC_STATS": "1",
            "NS_TEST_DUMP": "1",
            "NS_TEST_HEX": hex_str,
        }
        dumps = {}
        parsed = {}
        for jit in jit_modes():
            rc, text = run_ss(binary, prefs, home, {**env, "NS_TEST_JIT": jit})
            line, regs = parse_regdump(text)
            assert rc == 0 and line is not None, (site, jit, rc, text[-1500:])
            assert "delivered_dec=1" in text, (site, jit, "missing delivered_dec=1", text[-1000:])
            dumps[jit] = line
            parsed[jit] = regs
        if "1" in dumps:
            assert dumps["0"] == dumps["1"], (site, "interp vs JIT REGDUMP mismatch", dumps["0"], dumps["1"])
        r = parsed["0"]
        assert r["GPR20"] == want_srr0, (site, f"SRR0 {r['GPR20']:08x} != {want_srr0:08x}")
        assert r["GPR21"] == 0x0000F072, (site, f"SRR1 {r['GPR21']:08x}")
        assert r["GPR22"] == 0x00001040, (site, f"handler MSR {r['GPR22']:08x}")
        assert r["GPR25"] == want_r4_irq, (site, f"handler r4 {r['GPR25']} != {want_r4_irq}")
        assert r["GPR26"] == want_r6_irq, (site, f"handler r6 {r['GPR26']} != {want_r6_irq}")
        assert r["GPR27"] == want_mem0_irq, (site, f"handler MEM[0] {r['GPR27']} != {want_mem0_irq}")
        assert r["GPR28"] == 1, (site, f"handler_count {r['GPR28']} != 1")
        assert r["GPR4"] == 124, (site, f"post-rfi r4 {r['GPR4']} != 124")
        assert r["GPR6"] == 129, (site, f"post-rfi r6 {r['GPR6']} != 129")
        assert r["GPR29"] == 24, (site, f"final MEM[0] {r['GPR29']} != 24")
        assert r["GPR30"] == 0xCAFE0001, (site, f"MEM[4] {r['GPR30']:08x}")
        assert r["GPR31"] == want_mem0_irq, (site, f"MEM[8] {r['GPR31']} != {want_mem0_irq}")
        print(
            f"[IRQ-SWEEP] site={site} srr0={r['GPR20']:08x} srr1={r['GPR21']:08x} "
            f"handler_r4={r['GPR25']} final_r4={r['GPR4']} interp==jit PASS"
        )
        results.append({"contract": 2, "case": f"sweep-{site}", "status": "PASS", "srr0": f"{want_srr0:08x}"})

    # Negative control for 2B: omit EE 0->1 enable -> handler never fires, caught by assertion
    mut_words, _ = build_segmented_irq_sweep_program("seg2_bc", mut_skip_ee=True)
    rc, text = run_ss(
        binary, prefs, home,
        {
            "NS_MACHINE": "newworld",
            "NS_EXC_BARE": "1",
            "NS_NW_DEC_PUBLISHED": "0",
            "NS_M18_NK_SUPERVISOR": "0",
            "NS_TEST_DEC_PENDING": "1",
            "NS_TEST_MSR": "0x00007072",
            "NS_EXC_ENTRY": f"0x{HANDLER_PC:08X},0",
            "NS_TEST_EXC_STATS": "1",
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": "0",
            "NS_TEST_HEX": " ".join(f"{x:08x}" for x in mut_words),
        },
    )
    _, mr_regs = parse_regdump(text)
    assert rc == 0 and mr_regs.get("GPR28") == 0 and mr_regs.get("GPR30") == 0, ("mutant-skip-ee", rc, mr_regs)
    print("[IRQ-SWEEP] mutant=skip-ee-edge EXPECTED_FAIL_CAUGHT (handler_count=0, marker=0)")
    results.append({
        "contract": 2,
        "case": "mutant-irq-sweep-skip-ee",
        "status": "EXPECTED_FAIL_CAUGHT",
        "reason": "handler_count=0",
    })


# ---------------------------------------------------------------------------
# Contract 3: Guest PC reporting across invalid opcodes & selectors + VM fault
# ---------------------------------------------------------------------------

def check_invalid_opcode_stop(
    binary: Path,
    prefs: Path,
    home: Path,
    prefix_words: list[int],
    bad_op: int,
    jit: str,
    *,
    expect_pc: int | None = None,
) -> tuple[bool, str]:
    words = [*prefix_words, bad_op, li(4, 0x7777)]
    want_pc = expect_pc if expect_pc is not None else (CODE_BASE + len(prefix_words) * 4)
    rc, text = run_ss(
        binary, prefs, home,
        {
            "NS_TEST_HEX": " ".join(f"{x:08x}" for x in words),
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": jit,
            "NS_ILLEGAL_OPCODE_STOP": "1",
        },
    )
    if rc == 0:
        return False, "diag-pc:expected-abort"
    stop_tok = f"[ILLEGAL-OPCODE] STOP NS_ILLEGAL_OPCODE_STOP=1: undecoded word pc={want_pc:08x} op={bad_op:08x}"
    if stop_tok not in text:
        return False, "diag-pc:wrong-pc-caught"
    if "[ILLEGAL-OPCODE] when=fatal generic=1" not in text:
        return False, "diag-pc:missing-fatal-rescue"
    if "REGDUMP:" in text:
        return False, "diag-pc:sentinel-or-regdump-ran"
    return True, "PASS"


def check_invalid_opcode_nonstop_sentinel(
    binary: Path,
    prefs: Path,
    home: Path,
    prefix_words: list[int],
    op_word: int,
    jit: str,
) -> tuple[bool, str]:
    words = [*prefix_words, op_word, li(4, 0x7777)]
    want_pc = CODE_BASE + len(prefix_words) * 4
    rc, text = run_ss(
        binary, prefs, home,
        {
            "NS_TEST_HEX": " ".join(f"{x:08x}" for x in words),
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": jit,
        },
    )
    line, regs = parse_regdump(text)
    if rc != 0 or line is None:
        return False, "diag-pc:nonstop-run-failed"
    if regs.get("GPR4") != 0:
        return False, "diag-pc:sentinel-ran-caught"
    hit_tok = f"[ILLEGAL-OPCODE] hit #1 pc={want_pc:08x} op={op_word:08x}"
    if hit_tok not in text:
        return False, "diag-pc:missing-hit-pc"
    if regs.get("GPR3") != 0x1111:
        return False, "diag-pc:prefix-not-executed"
    return True, "PASS"


def check_selector_fail_stop(
    binary: Path,
    prefs: Path,
    home: Path,
    prefix_words: list[int],
    op_word: int,
    expect_tok: str,
    expect_nonzero_rc: bool,
    jit: str,
    *,
    expect_pc: int | None = None,
    exact_pc_suffix: bool = False,
) -> tuple[bool, str]:
    words = [*prefix_words, op_word, li(4, 0x7777)]
    want_pc = expect_pc if expect_pc is not None else (CODE_BASE + len(prefix_words) * 4)
    rc, text = run_ss(
        binary, prefs, home,
        {
            "NS_TEST_HEX": " ".join(f"{x:08x}" for x in words),
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": jit,
        },
    )
    if "REGDUMP:" in text:
        return False, "diag-pc:sentinel-or-regdump-ran"
    if expect_nonzero_rc and rc == 0:
        return False, "diag-pc:expected-abort"
    pc_tok = f"pc={want_pc:08x}"
    if exact_pc_suffix:
        matched = f"{expect_tok} {pc_tok}" in text
    else:
        matched = any(
            expect_tok in line and re.search(rf"\b{re.escape(pc_tok)}\b", line)
            for line in text.splitlines()
        )
    if not matched:
        return False, "diag-pc:wrong-selector-pc-caught"
    return True, "PASS"


def run_contract_3_diagnostic_pc(binary: Path, prefs: Path, home: Path, results: list[dict]) -> None:
    print("=== Contract 3: Guest PC reporting across invalid opcodes/selectors & handled VM fault ===")

    # 3A: Invalid PPC opcodes at distinct guest PCs in child processes (interp & JIT)
    invalid_cases = (
        ("illegal-pc-4004", [li(3, 0x1111)], 0x04000000),
        ("illegal-pc-4008", [li(3, 0x1111), nop()], 0x00000000),
        ("illegal-pc-4010", [li(3, 0x1111), nop(), nop(), nop()], 0x7C0007FE),
    )
    for cname, prefix, bad_op in invalid_cases:
        want_pc = CODE_BASE + len(prefix) * 4
        for jit in jit_modes():
            ok, why = check_invalid_opcode_stop(binary, prefs, home, prefix, bad_op, jit)
            assert ok, (cname, jit, why)
            ok2, why2 = check_invalid_opcode_nonstop_sentinel(binary, prefs, home, prefix, bad_op, jit)
            assert ok2, (cname, "nonstop", jit, why2)
        print(f"[DIAG-PC] case={cname} pc={want_pc:08x} op={bad_op:08x} stop_and_nonstop=PASS")
        results.append({"contract": 3, "case": cname, "status": "PASS", "pc": f"{want_pc:08x}"})

    # 3B: Bogus NATIVE_OP selector (sel=63 -> 0x1800ffc2) & out-of-catalog EMUL_OP
    # selector (0x1800003b = PPC_OP_NW_VM_SHADOW_PUBLISH refused outside preconditions).
    # Both now emit exact guest dispatch PC (`pc=<hex>`). Note: emul_op.cpp:4545 also
    # prints EmulOp's existing 68k `pc` parameter, though all 64 6-bit execute_sheep
    # slots are occupied so offline PPC snippets cannot reach that default arm.
    for sel_name, prefix, word, expect_tok, expect_nonzero_rc, exact_suffix in (
        (
            "bogus-native-op-4004",
            [li(3, 0x1111)],
            0x1800FFC2,  # primary 6, NATIVE_OP sel=63, low bits=2
            "FATAL: NATIVE_OP called with bogus selector 63",
            False,
            True,
        ),
        (
            "bogus-native-op-4008",
            [li(3, 0x1111), nop()],
            0x1800FFC2,
            "FATAL: NATIVE_OP called with bogus selector 63",
            False,
            True,
        ),
        (
            "out-of-catalog-emul-op-4004",
            [li(3, 0x1111)],
            0x1800003B,  # primary 6, emul_op=56 (outside 0..55 catalog; refuses & aborts)
            "[NW-VM-SHADOW] REFUSED",
            True,
            False,
        ),
        (
            "out-of-catalog-emul-op-4008",
            [li(3, 0x1111), nop()],
            0x1800003B,
            "[NW-VM-SHADOW] REFUSED",
            True,
            False,
        ),
    ):
        want_pc = CODE_BASE + len(prefix) * 4
        for jit in jit_modes():
            ok, why = check_selector_fail_stop(
                binary, prefs, home, prefix, word, expect_tok,
                expect_nonzero_rc, jit, exact_pc_suffix=exact_suffix,
            )
            assert ok, (sel_name, jit, why)
        print(
            f"[DIAG-PC] case={sel_name} pc={want_pc:08x} "
            f"fail_stop=PASS sentinel_blocked=PASS pc_reported=1 PASS"
        )
        results.append({
            "contract": 3,
            "case": sel_name,
            "status": "PASS",
            "pc": f"{want_pc:08x}",
        })

    # Negative controls for Contract 3B: wrong dispatch PC must fail
    for mname, prefix, word, expect_tok, expect_nonzero_rc, exact_suffix, wrong_pc in (
        (
            "mutant-wrong-native-op-pc",
            [li(3, 0x1111)],
            0x1800FFC2,
            "FATAL: NATIVE_OP called with bogus selector 63",
            False,
            True,
            CODE_BASE + 8,
        ),
        (
            "mutant-wrong-emul-op-pc",
            [li(3, 0x1111)],
            0x1800003B,
            "[NW-VM-SHADOW] REFUSED",
            True,
            False,
            CODE_BASE + 8,
        ),
    ):
        ok_mut, why_mut = check_selector_fail_stop(
            binary, prefs, home, prefix, word, expect_tok,
            expect_nonzero_rc, "0", expect_pc=wrong_pc, exact_pc_suffix=exact_suffix,
        )
        assert not ok_mut and why_mut == "diag-pc:wrong-selector-pc-caught", (mname, ok_mut, why_mut)
        print(f"[DIAG-PC] mutant={mname} EXPECTED_FAIL_CAUGHT ({why_mut})")
        results.append({
            "contract": 3,
            "case": mname,
            "status": "EXPECTED_FAIL_CAUGHT",
            "reason": why_mut,
        })

    # 3C: Handled VM fault still resumes cleanly
    # (i) Canonical Data-MMU permission fault + rfi retry (arm64, interp & JIT)
    if is_arm64():
        for jit in ("0", "1"):
            raw_path = home / f"data_mmu_rfi_jit{jit}.raw"
            if raw_path.exists():
                raw_path.unlink()
            rc, text = run_ss(
                binary, prefs, home,
                {
                    "NS_TEST_HEX": "90830000",
                    "NS_TEST_DATA_MMU": "stw-protection-rfi",
                    "NS_TEST_DATA_MMU_OUT": str(raw_path),
                    "NS_GUEST_DATA_MMU": "1",
                    "NS_TEST_DUMP": "1",
                    "NS_TEST_JIT": jit,
                    "NS_USE_JIT": jit,
                },
            )
            assert rc == 0 and raw_path.exists(), ("vm-fault-rfi", jit, rc, text[-1000:])
            raw_line = raw_path.read_text().strip()
            for tok in (
                "scenario=stw-protection-rfi",
                "srr0=10004000",
                "low_word=a1b2c3d4",
                "pc=10008000",
                "handler_count=00000001",
            ):
                assert tok in raw_line, ("vm-fault-rfi", jit, tok, raw_line)
            assert "REGDUMP:" in text, ("vm-fault-rfi-regdump", jit)
        print("[DIAG-PC] case=vm-fault-stw-protection-rfi interp=PASS jit=PASS")
        results.append({"contract": 3, "case": "vm-fault-stw-protection-rfi", "status": "PASS"})
    else:
        print("[DIAG-PC] case=vm-fault-stw-protection-rfi UNMEASURED (requires arm64/aarch64)")
        results.append({"contract": 3, "case": "vm-fault-stw-protection-rfi", "status": "UNMEASURED"})

    # (ii) Production SIGSEGV/Mach handled past-RAM fault resumes cleanly (Darwin arm64)
    if is_darwin_arm64():
        # lis/ori r4, 0x9421ffc0; lhz r4, 20(r4); li r5, 7
        past_ram_hex = "3C809421 6084FFC0 A0840014 38A00007"
        rc, text = run_ss(
            binary, prefs, home,
            {
                "NS_TEST_FAULT_HANDLER": "1",
                "NS_TEST_HEX": past_ram_hex,
                "NS_TEST_DUMP": "1",
                "NS_TEST_JIT": "1",
            },
        )
        line, regs = parse_regdump(text)
        assert rc == 0 and line is not None, ("past-ram-resume", rc, text[-1000:])
        assert regs.get("GPR4") == 0 and regs.get("GPR5") == 7, ("past-ram-resume-regs", regs)
        assert "\nSIGSEGV\n" not in text, "past-ram-resume emitted fatal SIGSEGV"
        print("[DIAG-PC] case=mach-handled-past-ram-resume rc=0 GPR4=00000000 GPR5=00000007 PASS")
        results.append({"contract": 3, "case": "mach-handled-past-ram-resume", "status": "PASS"})

        # Negative control: rollback NS_PAST_RAM_UNASSIGNED=0 -> fatal exit 70, no resume
        rc_mut, text_mut = run_ss(
            binary, prefs, home,
            {
                "NS_TEST_FAULT_HANDLER": "1",
                "NS_PAST_RAM_UNASSIGNED": "0",
                "NS_TEST_HEX": past_ram_hex,
                "NS_TEST_DUMP": "1",
                "NS_TEST_JIT": "1",
            },
        )
        assert rc_mut == 70 and "REGDUMP:" not in text_mut, ("mutant-vm-fault-unhandled", rc_mut)
        print("[DIAG-PC] mutant=vm-fault-unhandled-rollback EXPECTED_FAIL_CAUGHT (rc=70, no REGDUMP)")
        results.append({
            "contract": 3,
            "case": "mutant-vm-fault-unhandled",
            "status": "EXPECTED_FAIL_CAUGHT",
            "reason": "rc=70,no-resume",
        })
    else:
        print("[DIAG-PC] case=mach-handled-past-ram-resume UNMEASURED (requires Darwin arm64 Mach exceptions)")
        results.append({"contract": 3, "case": "mach-handled-past-ram-resume", "status": "UNMEASURED"})

    # 3D: Negative controls for invalid-opcode PC and sentinel discrimination
    ok_wrong_pc, why_wrong_pc = check_invalid_opcode_stop(
        binary, prefs, home, [li(3, 0x1111)], 0x04000000, "0", expect_pc=CODE_BASE
    )
    assert not ok_wrong_pc and why_wrong_pc == "diag-pc:wrong-pc-caught", (ok_wrong_pc, why_wrong_pc)
    print(f"[DIAG-PC] mutant=wrong-dispatch-pc EXPECTED_FAIL_CAUGHT ({why_wrong_pc})")
    results.append({
        "contract": 3,
        "case": "mutant-wrong-dispatch-pc",
        "status": "EXPECTED_FAIL_CAUGHT",
        "reason": why_wrong_pc,
    })

    ok_sent, why_sent = check_invalid_opcode_nonstop_sentinel(
        binary, prefs, home, [li(3, 0x1111)], nop(), "0"
    )
    assert not ok_sent and why_sent == "diag-pc:sentinel-ran-caught", (ok_sent, why_sent)
    print(f"[DIAG-PC] mutant=sentinel-ran EXPECTED_FAIL_CAUGHT ({why_sent})")
    results.append({
        "contract": 3,
        "case": "mutant-sentinel-ran",
        "status": "EXPECTED_FAIL_CAUGHT",
        "reason": why_sent,
    })


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=DEFAULT_BIN)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.exists():
        print(f"ERROR: missing SheepShaver binary at {binary}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="ss-jit-p2-edge-") as tmp_str:
        out = args.output or Path(tmp_str)
        out.mkdir(parents=True, exist_ok=True)
        prefs = out / "private.prefs"
        prefs.write_text(
            "nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n"
        )
        home = out / "home"
        home.mkdir(exist_ok=True)
        results: list[dict] = []

        run_contract_1_fp_fex(binary, prefs, home, results)
        run_contract_2_irq_loop_exits(binary, prefs, home, results)
        run_contract_3_diagnostic_pc(binary, prefs, home, results)

        passed = sum(1 for r in results if r["status"] == "PASS")
        caught = sum(1 for r in results if r["status"] == "EXPECTED_FAIL_CAUGHT")
        unmeasured = sum(1 for r in results if r["status"] == "UNMEASURED")
        summary = {
            "status": "PASS",
            "binary": str(binary),
            "platform": f"{platform.system()}/{platform.machine()}",
            "passed": passed,
            "mutants_caught": caught,
            "unmeasured": unmeasured,
            "guest": "UNRUN",
            "speed": "UNMEASURED",
            "cases": results,
        }
        if args.output:
            (out / "result.json").write_text(json.dumps(summary, indent=2) + "\n")
        print(
            f"JIT-P2-EDGE-CONTRACTS PASS passed={passed} mutants_caught={caught} "
            f"unmeasured={unmeasured} (guest=UNRUN speed=UNMEASURED)"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
