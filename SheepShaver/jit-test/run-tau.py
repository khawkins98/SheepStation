#!/usr/bin/env python3
"""run-tau.py -- #323: Experimental MPC7400 TAU (THRM1..THRM3) test lane.

Covers:
  1. Default-OFF switch (unset and NS_EXPERIMENTAL_TAU=0) negative controls and
     startup [TAU] receipt gate.
  2. Single-model JIT->interp delegation (NS_TEST_JIT=1 NS_JIT_DEBUG_PC=10004000
     showing FALLBACK->inline-interp for all THRM1..3 mfspr/mtspr) and REGDUMP
     parity across NS_USE_JIT=0, NS_USE_JIT=1, and NS_TEST_JIT=1.
  3. Cold reset values, RO/reserved/writable masks, and MPC7400UM Section 10.5.2
     TIV/TIN clear rules on mtspr THRMn vs mtspr THRM3.
  4. TID=0 and TID=1 comparison polarity across <, ==, > at two controlled
     temperatures (45C and 60C) on both THRM1 and THRM2, interp == JIT.
  5. Guest-time SITV delay (TIV=0 initially, TIV=1 only after >= interval TB
     ticks with MSR[EE]=0) and disabled negative controls (E=0, V=0).
  6. Thermal Management Interrupt (0x01700) lifecycle via NS_TEST_TAU_STUB=1
     (EE=0 latched -> EE=1 mtmsr delivered -> handler clear + rfi resume ->
     no re-delivery), interp == JIT, plus TIE=0 negative control.
  7. Reset clearing via NS_TEST_TAU_RESET=1 (nonzero state + pending IRQ cleared
     and post-reset mfspr reads 0).
  8. Snapshot restore refusal before storage mutation (--restore-snapshot with
     NS_EXPERIMENTAL_TAU=1 exits 2 with status=refused and creates no dir).
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
SS_DIR = os.path.dirname(SCRIPT_DIR)
BIN = os.path.join(SS_DIR, "src", "Unix", "SheepShaver")

SPR_THRM1 = 1020
SPR_THRM2 = 1021
SPR_THRM3 = 1022

THRM_TIN = 0x80000000
THRM_TIV = 0x40000000
THRM_THRESH_SHIFT = 23
THRM_TID = 0x00000004
THRM_TIE = 0x00000002
THRM_V = 0x00000001
THRM3_SITV_SHIFT = 1
THRM3_E = 0x00000001


def thrm_cfg(thresh_c, tid=0, tie=0, valid=1):
    return ((thresh_c & 0x7F) << THRM_THRESH_SHIFT) | (tid << 2) | (tie << 1) | valid


def thrm3_cfg(sitv, enable=1):
    return ((sitv & 0x1FFF) << THRM3_SITV_SHIFT) | enable


def spr_enc(spr):
    return ((spr & 0x1F) << 5) | ((spr >> 5) & 0x1F)


class PPCBuilder:
    def __init__(self):
        self.words = []

    def emit(self, w):
        self.words.append(w & 0xFFFFFFFF)

    def lis(self, rD, simm):
        self.emit((15 << 26) | (rD << 21) | (simm & 0xFFFF))

    def ori(self, rA, rS, uimm):
        self.emit((24 << 26) | (rS << 21) | (rA << 16) | (uimm & 0xFFFF))

    def addi(self, rD, rA, simm):
        self.emit((14 << 26) | (rD << 21) | (rA << 16) | (simm & 0xFFFF))

    def li(self, rD, simm):
        self.addi(rD, 0, simm)

    def li32(self, rD, val):
        self.lis(rD, (val >> 16) & 0xFFFF)
        self.ori(rD, rD, val & 0xFFFF)

    def mfspr(self, rD, spr):
        self.emit((31 << 26) | (rD << 21) | (spr_enc(spr) << 11) | (339 << 1))

    def mtspr(self, spr, rS):
        self.emit((31 << 26) | (rS << 21) | (spr_enc(spr) << 11) | (467 << 1))

    def mftb(self, rD):
        # TBR 268 -> ((12 << 5) | 8) = 0x188
        self.emit((31 << 26) | (rD << 21) | (spr_enc(268) << 11) | (371 << 1))

    def mfmsr(self, rD):
        self.emit((31 << 26) | (rD << 21) | (83 << 1))

    def mtmsr(self, rS):
        self.emit((31 << 26) | (rS << 21) | (146 << 1))

    def isync(self):
        self.emit((19 << 26) | (150 << 1))

    def nop(self):
        self.ori(0, 0, 0)

    def subf(self, rD, rA, rB):
        self.emit((31 << 26) | (rD << 21) | (rA << 16) | (rB << 11) | (40 << 1))

    def andis_(self, rA, rS, uimm):
        self.emit((29 << 26) | (rS << 21) | (rA << 16) | (uimm & 0xFFFF))

    def cmplw(self, rA, rB):
        self.emit((31 << 26) | (rA << 16) | (rB << 11) | (32 << 1))

    def bc_rel(self, bo, bi, offset_words):
        rel_bytes = (offset_words * 4) & 0xFFFC
        self.emit((16 << 26) | (bo << 21) | (bi << 16) | rel_bytes)

    def beq(self, offset_words):
        self.bc_rel(12, 2, offset_words)

    def blt(self, offset_words):
        self.bc_rel(12, 0, offset_words)

    def emit_tb_wait(self, min_ticks, scratch_t0=28, scratch_t1=29, scratch_lim=30):
        # Spin until mftb() - t0 >= min_ticks, then reset the scratch registers and CR0 so
        # REGDUMP remains deterministic across interp and JIT runs. CR0 is EQ when the timebase
        # lands exactly on min_ticks and GT when it passes it.
        self.li32(scratch_lim, min_ticks)
        self.mftb(scratch_t0)
        loop_idx = len(self.words)
        self.mftb(scratch_t1)
        self.subf(scratch_t1, scratch_t0, scratch_t1)
        self.cmplw(scratch_t1, scratch_lim)
        self.blt(loop_idx - len(self.words))
        self.li(scratch_t0, 0)
        self.li(scratch_t1, 0)
        self.li(scratch_lim, 0)
        self.cmplw(scratch_t0, scratch_t1)

    def hex_str(self):
        return " ".join(f"{w:08X}" for w in self.words)


class Runner:
    def __init__(self):
        self.passed = 0
        self.failed = 0

    def check(self, cond, name, detail=""):
        if cond:
            self.passed += 1
            print(f"TAU-TEST {name} PASS{': ' + detail if detail else ''}")
        else:
            self.failed += 1
            print(f"TAU-TEST {name} FAIL{': ' + detail if detail else ''}")

    def run_vec(self, hex_str, env_extra=None):
        env = os.environ.copy()
        for k in list(env.keys()):
            if k.startswith("NS_EXPERIMENTAL_TAU") or k.startswith("NS_TEST_"):
                del env[k]
        env["NS_MACHINE"] = "newworld"
        env["NS_TEST_MACHINE_CONFIG"] = "1"
        env["NS_TEST_DUMP"] = "1"
        env["NS_TEST_HEX"] = hex_str
        if env_extra:
            env.update(env_extra)
        proc = subprocess.run([BIN], env=env, capture_output=True, text=True, timeout=30)
        out = proc.stdout + proc.stderr
        reg_line = ""
        regs = {}
        for line in out.splitlines():
            if line.startswith("REGDUMP:"):
                reg_line = line
                for tok in line.split()[1:]:
                    if "=" in tok:
                        k, v = tok.split("=", 1)
                        regs[k] = v
                break
        return proc.returncode, out, reg_line, regs


def main():
    if not os.path.exists(BIN) or not os.access(BIN, os.X_OK):
        print(f"ERROR: {BIN} not built -- run 'make build-ss' first", file=sys.stderr)
        print("METRIC tau pass=0 fail=0 total=0")
        return 1

    r = Runner()

    # 1. Switch-OFF negative controls (unset and =0) + Switch-ON receipt
    b_neg = PPCBuilder()
    b_neg.li32(3, 0x20000007)
    b_neg.li32(4, 0x10000003)
    b_neg.li32(5, 0x00003FFF)
    b_neg.mtspr(SPR_THRM1, 3)
    b_neg.mtspr(SPR_THRM2, 4)
    b_neg.mtspr(SPR_THRM3, 5)
    b_neg.mfspr(10, SPR_THRM1)
    b_neg.mfspr(11, SPR_THRM2)
    b_neg.mfspr(12, SPR_THRM3)

    for mode_name, mode_env in [("interp", {"NS_USE_JIT": "0"}), ("jit", {"NS_USE_JIT": "1"})]:
        for tau_val in [None, "0"]:
            tag = "unset" if tau_val is None else "off"
            extra = dict(mode_env)
            if tau_val is not None:
                extra["NS_EXPERIMENTAL_TAU"] = tau_val
            rc, out, _, regs = r.run_vec(b_neg.hex_str(), extra)
            ok = (
                rc == 0
                and regs.get("GPR10") == "00000000"
                and regs.get("GPR11") == "00000000"
                and regs.get("GPR12") == "00000000"
                and "[TAU]" not in out
            )
            r.check(ok, f"switch_off.{tag}.{mode_name}",
                    f"r10={regs.get('GPR10')} r11={regs.get('GPR11')} r12={regs.get('GPR12')}")

    # 2. Single-model JIT->interp fallback verification (NS_JIT_DEBUG_PC) + parity
    # compile_one ends a block at its first FALLBACK->inline-interp instruction, so
    # verify all 6 THRM1..3 mtspr/mfspr instructions individually at 10004000, then
    # run a combined sequence across NS_USE_JIT=0, NS_USE_JIT=1, and NS_TEST_JIT=1.
    fallback_insns = []
    for spr_num in [SPR_THRM1, SPR_THRM2, SPR_THRM3]:
        b_wr = PPCBuilder()
        b_wr.li32(3, 0x00000001)
        b_wr.mtspr(spr_num, 3)
        fallback_insns.append((f"mtspr_{spr_num}", b_wr.hex_str(), b_wr.words[-1]))
        b_rd = PPCBuilder()
        b_rd.mfspr(10, spr_num)
        fallback_insns.append((f"mfspr_{spr_num}", b_rd.hex_str(), b_rd.words[-1]))

    all_fb_ok = True
    receipt_ok = False
    for name_op, hex_op, word_op in fallback_insns:
        rc_fb, out_fb, _, _ = r.run_vec(hex_op, {
            "NS_EXPERIMENTAL_TAU": "1",
            "NS_TEST_JIT": "1",
            "NS_JIT_DEBUG_PC": "10004000",
        })
        want_tok = f"op={word_op:08x}"
        hit = any("compile_one FALLBACK->inline-interp" in ln and want_tok in ln
                  for ln in out_fb.splitlines())
        if "[TAU] experimental MPC7400 TAU enabled (synthetic temp=45C)" in out_fb:
            receipt_ok = True
        if rc_fb != 0 or not hit:
            all_fb_ok = False
    r.check(
        all_fb_ok and receipt_ok,
        "jit_debug_fallback_all_6",
        f"all_6={all_fb_ok} receipt={receipt_ok}",
    )

    b_dbg = PPCBuilder()
    b_dbg.li32(3, thrm_cfg(20, tid=0, tie=0, valid=1))
    b_dbg.li32(4, thrm_cfg(30, tid=1, tie=0, valid=1))
    b_dbg.li32(5, thrm3_cfg(1, enable=1))
    b_dbg.mtspr(SPR_THRM1, 3)
    b_dbg.mtspr(SPR_THRM2, 4)
    b_dbg.mtspr(SPR_THRM3, 5)
    b_dbg.emit_tb_wait(60)
    b_dbg.mfspr(10, SPR_THRM1)
    b_dbg.mfspr(11, SPR_THRM2)
    b_dbg.mfspr(12, SPR_THRM3)

    _, out_d, line_d, _ = r.run_vec(b_dbg.hex_str(), {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_JIT": "1",
    })
    _, _, line_interp, regs_interp = r.run_vec(b_dbg.hex_str(), {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_USE_JIT": "0",
    })
    _, _, line_jit, regs_jit = r.run_vec(b_dbg.hex_str(), {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_USE_JIT": "1",
    })
    r.check(
        bool(line_interp) and line_interp == line_jit == line_d
        and regs_interp.get("GPR10") == f"{(thrm_cfg(20) | THRM_TIV | THRM_TIN):08x}"
        and regs_interp.get("GPR11") == f"{(thrm_cfg(30, tid=1) | THRM_TIV):08x}"
        and regs_interp.get("GPR12") == f"{thrm3_cfg(1):08x}",
        "single_model_3way_parity",
        f"r10={regs_interp.get('GPR10')} r11={regs_interp.get('GPR11')} r12={regs_interp.get('GPR12')}",
    )

    # 3. Cold reset values, RO/reserved/writable masks, and TIV/TIN clear rules
    b_mask = PPCBuilder()
    b_mask.mfspr(10, SPR_THRM1)  # cold 0
    b_mask.mfspr(11, SPR_THRM2)  # cold 0
    b_mask.mfspr(12, SPR_THRM3)  # cold 0
    b_mask.li32(3, 0xFFFFFFFF)
    b_mask.li32(4, 0xFFFFFFFE)
    b_mask.mtspr(SPR_THRM1, 3)
    b_mask.mtspr(SPR_THRM2, 3)
    b_mask.mtspr(SPR_THRM3, 4)   # E=0
    b_mask.mfspr(13, SPR_THRM1)  # 3F800007
    b_mask.mfspr(14, SPR_THRM2)  # 3F800007
    b_mask.mfspr(15, SPR_THRM3)  # 00003FFE
    # Settle both THRM1 and THRM2 with TIV=1, TIN=1 (temp=45 > thresh=20)
    b_mask.li32(3, thrm_cfg(20, tid=0, tie=0, valid=1))
    b_mask.mtspr(SPR_THRM1, 3)
    b_mask.mtspr(SPR_THRM2, 3)
    b_mask.li32(4, thrm3_cfg(1, enable=1))
    b_mask.mtspr(SPR_THRM3, 4)
    b_mask.emit_tb_wait(60)
    b_mask.mfspr(16, SPR_THRM1)  # settled TIV|TIN
    # Raise SITV to 8191 (~9.1 us) before testing single-channel clear on THRM1
    b_mask.li32(4, thrm3_cfg(8191, enable=1))
    b_mask.mtspr(SPR_THRM3, 4)   # clears both
    # Wait briefly (<5 us)?? No, re-settle with SITV=1 first, then set THRM3? Wait:
    # writing THRM3 itself clears BOTH! To test THRM1 clear leaving THRM2 intact,
    # THRM3 must already have large SITV BEFORE THRM2 settles? No: if SITV=8191 (~9us),
    # settling takes 9us, THEN THRM2 has TIV=1, THEN writing THRM1 clears THRM1 while
    # THRM2 remains TIV=1 and THRM1 must wait another 9us (well over 1us read time)!
    b_mask.emit_tb_wait(500)     # > 228 TB ticks -> both settle at SITV=8191!
    b_mask.mfspr(17, SPR_THRM2)  # THRM2 settled TIV|TIN
    b_mask.mtspr(SPR_THRM1, 3)   # clears THRM1 only, re-arms THRM1 for 228 TB ticks
    b_mask.mfspr(18, SPR_THRM1)  # THRM1 TIV=0, TIN=0 immediately!
    b_mask.mfspr(19, SPR_THRM2)  # THRM2 STILL TIV=1, TIN=1!
    # Re-settle THRM1, then mtspr THRM3 clears BOTH THRM1 and THRM2 simultaneously
    b_mask.emit_tb_wait(500)
    b_mask.mfspr(20, SPR_THRM1)  # both settled again
    b_mask.mtspr(SPR_THRM3, 4)   # mtspr THRM3 clears BOTH
    b_mask.mfspr(21, SPR_THRM1)  # THRM1 TIV=0, TIN=0
    b_mask.mfspr(22, SPR_THRM2)  # THRM2 TIV=0, TIN=0

    _, _, line_m_i, regs_m_i = r.run_vec(b_mask.hex_str(), {"NS_EXPERIMENTAL_TAU": "1", "NS_USE_JIT": "0"})
    _, _, line_m_j, regs_m_j = r.run_vec(b_mask.hex_str(), {"NS_EXPERIMENTAL_TAU": "1", "NS_USE_JIT": "1"})
    settled_20 = f"{(thrm_cfg(20) | THRM_TIV | THRM_TIN):08x}"
    cleared_20 = f"{thrm_cfg(20):08x}"
    mask_ok = (
        bool(line_m_i) and line_m_i == line_m_j
        and regs_m_i.get("GPR10") == "00000000"
        and regs_m_i.get("GPR11") == "00000000"
        and regs_m_i.get("GPR12") == "00000000"
        and regs_m_i.get("GPR13") == "3f800007"
        and regs_m_i.get("GPR14") == "3f800007"
        and regs_m_i.get("GPR15") == "00003ffe"
        and regs_m_i.get("GPR16") == settled_20
        and regs_m_i.get("GPR17") == settled_20
        and regs_m_i.get("GPR18") == cleared_20
        and regs_m_i.get("GPR19") == settled_20
        and regs_m_i.get("GPR20") == settled_20
        and regs_m_i.get("GPR21") == cleared_20
        and regs_m_i.get("GPR22") == cleared_20
    )
    r.check(mask_ok, "masks_and_tiv_tin_clear_rules",
            f"eq={line_m_i == line_m_j} r13={regs_m_i.get('GPR13')} r18={regs_m_i.get('GPR18')} r19={regs_m_i.get('GPR19')} r21={regs_m_i.get('GPR21')} r22={regs_m_i.get('GPR22')}")

    # 4. TID=0 and TID=1 across <, ==, > at controlled temperatures 45C and 60C on THRM1 & THRM2
    for temp_c in [45, 60]:
        thresh_lt = temp_c - 1   # temp > thresh
        thresh_eq = temp_c       # temp == thresh
        thresh_gt = temp_c + 1   # temp < thresh
        for spr_name, spr_num in [("thrm1", SPR_THRM1), ("thrm2", SPR_THRM2)]:
            b_cmp = PPCBuilder()
            b_cmp.li32(5, thrm3_cfg(1, enable=1))
            b_cmp.mtspr(SPR_THRM3, 5)
            # 6 configurations: (thresh_lt, thresh_eq, thresh_gt) x (tid=0, tid=1)
            cases = [
                (thresh_lt, 0, True),   # 45 > 44 -> TIN=1
                (thresh_eq, 0, False),  # 45 == 45 -> TIN=0
                (thresh_gt, 0, False),  # 45 < 46 -> TIN=0
                (thresh_lt, 1, False),  # 45 > 44 -> TIN=0
                (thresh_eq, 1, False),  # 45 == 45 -> TIN=0
                (thresh_gt, 1, True),   # 45 < 46 -> TIN=1
            ]
            expected = []
            for idx, (th, tid, want_tin) in enumerate(cases):
                val = thrm_cfg(th, tid=tid, tie=0, valid=1)
                b_cmp.li32(3, val)
                b_cmp.mtspr(spr_num, 3)
                b_cmp.emit_tb_wait(60)
                b_cmp.mfspr(10 + idx, spr_num)
                expected.append((10 + idx, val | THRM_TIV | (THRM_TIN if want_tin else 0)))

            _, _, li, ri = r.run_vec(b_cmp.hex_str(), {
                "NS_EXPERIMENTAL_TAU": "1",
                "NS_EXPERIMENTAL_TAU_TEMP_C": str(temp_c),
                "NS_USE_JIT": "0",
            })
            _, _, lj, rj = r.run_vec(b_cmp.hex_str(), {
                "NS_EXPERIMENTAL_TAU": "1",
                "NS_EXPERIMENTAL_TAU_TEMP_C": str(temp_c),
                "NS_USE_JIT": "1",
            })
            vals_ok = all(ri.get(f"GPR{reg}") == f"{exp:08x}" for reg, exp in expected)
            r.check(bool(li) and li == lj and vals_ok,
                    f"compare_{spr_name}_temp{temp_c}C",
                    f"eq={li == lj} got={[ri.get(f'GPR{k}') for k, _ in expected]}")

    # 5. Guest-time SITV delay (MSR[EE]=0) + disabled negative controls (E=0, V=0)
    # Run the critical window in two passes: pass 0 uses SITV=1 to warm JIT code cache
    # entries for every block in the window; pass 1 uses SITV=8191 (~9.12 us = 228 TB ticks)
    # with zero cold JIT compiles between mtspr THRM3 and the immediate mfspr THRM1 read.
    b_sitv = PPCBuilder()
    b_sitv.li32(3, thrm_cfg(20, tid=0, tie=0, valid=1))
    b_sitv.li32(4, thrm3_cfg(1, enable=1))       # pass 0: SITV=1
    b_sitv.li32(5, thrm3_cfg(8191, enable=1))    # pass 1: SITV=8191
    b_sitv.li(27, 0)                             # pass counter 0 -> 1
    pass_idx = len(b_sitv.words)
    b_sitv.mtspr(SPR_THRM1, 3)
    b_sitv.mftb(14)                # t0, before the THRM3 write that starts the interval
    b_sitv.mtspr(SPR_THRM3, 4)                   # pass 0 uses r4=SITV(1); pass 1 updates r4:=r5
    b_sitv.mfspr(10, SPR_THRM1)    # immediate read: TIV MUST be 0 on pass 1
    b_sitv.li(13, 0)               # loop count
    loop_idx = len(b_sitv.words)
    b_sitv.addi(13, 13, 1)
    b_sitv.mfspr(11, SPR_THRM1)    # poll THRM1
    b_sitv.andis_(0, 11, 0x4000)   # test TIV (bit 1 -> high half bit 14 = 0x4000)
    b_sitv.beq(loop_idx - len(b_sitv.words))
    b_sitv.mftb(15)                # t1
    b_sitv.subf(12, 14, 15)        # delta = t1 - t0 (must be >= 228 TB ticks on pass 1)
    b_sitv.addi(27, 27, 1)
    b_sitv.addi(4, 5, 0)           # r4 = SITV=8191 for pass 1
    b_sitv.li(6, 2)
    b_sitv.cmplw(27, 6)
    b_sitv.blt(pass_idx - len(b_sitv.words))

    for mode_name, jit_val in [("interp", "0"), ("jit", "1")]:
        rc_s, _, _, regs_s = r.run_vec(b_sitv.hex_str(), {
            "NS_EXPERIMENTAL_TAU": "1",
            "NS_TEST_MSR": "00000000",
            "NS_USE_JIT": jit_val,
        })
        r10 = int(regs_s.get("GPR10", "0"), 16)
        r11 = int(regs_s.get("GPR11", "0"), 16)
        r12 = int(regs_s.get("GPR12", "0"), 16)
        r13 = int(regs_s.get("GPR13", "0"), 16)
        r.check(
            rc_s == 0
            and (r10 & THRM_TIV) == 0
            and (r11 & (THRM_TIV | THRM_TIN)) == (THRM_TIV | THRM_TIN)
            and r12 >= 228,
            f"sitv_guest_time_delay.{mode_name}",
            f"init_r10={r10:08x} final_r11={r11:08x} tb_delta={r12} polls={r13}",
        )

    # Disabled negative controls (E=0, and E=1 + V=0) after > 1000 TB ticks
    b_dis = PPCBuilder()
    b_dis.li32(3, thrm_cfg(20, tid=0, tie=1, valid=1))
    b_dis.li32(4, thrm3_cfg(1, enable=0))   # E=0
    b_dis.mtspr(SPR_THRM1, 3)
    b_dis.mtspr(SPR_THRM3, 4)
    b_dis.emit_tb_wait(1000)
    b_dis.mfspr(10, SPR_THRM1)
    b_dis.li32(3, thrm_cfg(20, tid=0, tie=1, valid=0))  # V=0
    b_dis.li32(4, thrm3_cfg(1, enable=1))               # E=1
    b_dis.mtspr(SPR_THRM1, 3)
    b_dis.mtspr(SPR_THRM3, 4)
    b_dis.emit_tb_wait(1000)
    b_dis.mfspr(11, SPR_THRM1)
    _, _, ldi, rdi = r.run_vec(b_dis.hex_str(), {"NS_EXPERIMENTAL_TAU": "1", "NS_USE_JIT": "0"})
    _, _, ldj, _ = r.run_vec(b_dis.hex_str(), {"NS_EXPERIMENTAL_TAU": "1", "NS_USE_JIT": "1"})
    r.check(
        bool(ldi) and ldi == ldj
        and rdi.get("GPR10") == f"{thrm_cfg(20, tie=1, valid=1):08x}"
        and rdi.get("GPR11") == f"{thrm_cfg(20, tie=1, valid=0):08x}",
        "disabled_e0_v0_negative_controls",
        f"r10={rdi.get('GPR10')} r11={rdi.get('GPR11')}",
    )

    # 6. Thermal Management Interrupt (0x01700) lifecycle + TIE=0 control
    def build_irq_test(tie):
        b = PPCBuilder()
        b.li32(20, 0xDEADBEEF)
        b.li32(3, thrm_cfg(20, tid=0, tie=tie, valid=1))
        b.li32(4, thrm3_cfg(1, enable=1))
        b.mtspr(SPR_THRM1, 3)
        b.mtspr(SPR_THRM3, 4)
        b.emit_tb_wait(60)
        b.mfspr(10, SPR_THRM1)     # TIV=1, TIN=1 latched while EE=0
        b.li32(11, 0x11111111)
        b.mfmsr(3)
        b.ori(3, 3, 0x8000)        # set MSR[EE]=1
        b.mtmsr(3)
        b.isync()
        for _ in range(6):
            b.nop()
        b.li32(12, 0x22222222)
        return b.hex_str()

    irq_hex = build_irq_test(tie=1)
    rc_ii, out_ii, l_ii, r_ii = r.run_vec(irq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "1",
        "NS_TEST_MSR": "00000000",
        "NS_USE_JIT": "0",
    })
    rc_ij, out_ij, l_ij, r_ij = r.run_vec(irq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "1",
        "NS_TEST_MSR": "00000000",
        "NS_JIT_NO_ROM": "1",
        "NS_USE_JIT": "1",
    })
    want_latched = f"{(thrm_cfg(20, tie=1, valid=1) | THRM_TIV | THRM_TIN):08x}"
    r20 = int(r_ii.get("GPR20", "deadbeef"), 16)
    r21 = int(r_ii.get("GPR21", "0"), 16)
    r22 = int(r_ii.get("GPR22", "0"), 16)
    irq_ok = (
        rc_ii == 0 and rc_ij == 0 and bool(l_ii) and l_ii == l_ij
        and r_ii.get("GPR10") == want_latched
        and r_ii.get("GPR11") == "11111111"
        and r_ii.get("GPR12") == "22222222"
        and (r20 & 0x8000) == 0             # handler entered with EE=0
        and 0x10004000 <= r21 < 0x10004200  # SRR0 saved valid resume PC
        and (r22 & 0x8000) != 0             # SRR1 captured EE=1
        and r_ii.get("GPR23") == want_latched
        and r_ii.get("GPR25") == "00000000" # stub cleared THRM1
    )
    r.check(irq_ok, "thermal_irq_0x01700_lifecycle_interp_eq_jit",
            f"eq={l_ii == l_ij} r20={r20:08x} r21={r21:08x} r22={r22:08x} r23={r_ii.get('GPR23')} r25={r_ii.get('GPR25')}")

    # IP=1 (0xFFF01700) thermal interrupt lifecycle, interp == JIT
    rc_ip_i, _, l_ip_i, r_ip_i = r.run_vec(irq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "2",
        "NS_TEST_MSR": "0x00000040",
        "NS_USE_JIT": "0",
    })
    rc_ip_j, _, l_ip_j, _ = r.run_vec(irq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "2",
        "NS_TEST_MSR": "0x00000040",
        "NS_JIT_NO_ROM": "1",
        "NS_USE_JIT": "1",
    })
    ip_r20 = int(r_ip_i.get("GPR20", "deadbeef"), 16)
    ip_r21 = int(r_ip_i.get("GPR21", "0"), 16)
    ip_r22 = int(r_ip_i.get("GPR22", "0"), 16)
    ip_ok = (
        rc_ip_i == 0 and rc_ip_j == 0 and bool(l_ip_i) and l_ip_i == l_ip_j
        and r_ip_i.get("GPR10") == want_latched
        and r_ip_i.get("GPR11") == "11111111"
        and r_ip_i.get("GPR12") == "22222222"
        and (ip_r20 & 0x8040) == 0x0040     # handler entered with EE=0, IP=1
        and 0x10004000 <= ip_r21 < 0x10004200
        and (ip_r22 & 0x8040) == 0x8040     # SRR1 captured EE=1, IP=1
        and r_ip_i.get("GPR23") == want_latched
        and r_ip_i.get("GPR25") == "00000000"
    )
    r.check(ip_ok, "thermal_irq_ip1_0xfff01700_lifecycle_interp_eq_jit",
            f"eq={l_ip_i == l_ip_j} r20={ip_r20:08x} r21={ip_r21:08x} r22={ip_r22:08x}")

    noirq_hex = build_irq_test(tie=0)
    _, _, l_ni, r_ni = r.run_vec(noirq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "1",
        "NS_TEST_MSR": "00000000",
        "NS_USE_JIT": "0",
    })
    _, _, l_nj, _ = r.run_vec(noirq_hex, {
        "NS_EXPERIMENTAL_TAU": "1",
        "NS_TEST_TAU_STUB": "1",
        "NS_TEST_MSR": "00000000",
        "NS_JIT_NO_ROM": "1",
        "NS_USE_JIT": "1",
    })
    r.check(
        bool(l_ni) and l_ni == l_nj
        and r_ni.get("GPR20") == "deadbeef"
        and r_ni.get("GPR12") == "22222222",
        "thermal_irq_tie0_masked",
        f"r20={r_ni.get('GPR20')} r12={r_ni.get('GPR12')}",
    )

    # 7. Reset clearing via NS_TEST_TAU_RESET=1
    b_rst = PPCBuilder()
    b_rst.li32(3, thrm_cfg(20, tid=0, tie=1, valid=1))
    b_rst.li32(4, thrm3_cfg(1, enable=1))
    b_rst.mtspr(SPR_THRM1, 3)
    b_rst.mtspr(SPR_THRM2, 3)
    b_rst.mtspr(SPR_THRM3, 4)
    b_rst.emit_tb_wait(60)
    b_rst.mfspr(13, SPR_THRM1)  # drives tau_update() so tau_irq_pending=1 while MSR[EE]=0

    for mode_name, jit_val in [("interp", "0"), ("jit", "1")]:
        rc_r, out_r, _, regs_r = r.run_vec(b_rst.hex_str(), {
            "NS_EXPERIMENTAL_TAU": "1",
            "NS_TEST_MSR": "00000000",
            "NS_TEST_TAU_RESET": "1",
            "NS_USE_JIT": jit_val,
        })
        r.check(
            rc_r == 0
            and "[TAU-RESET] pre_nonzero=1 post_zero=1" in out_r
            and regs_r.get("GPR10") == "00000000"
            and regs_r.get("GPR11") == "00000000"
            and regs_r.get("GPR12") == "00000000",
            f"tau_reset_clears_state.{mode_name}",
            f"r10={regs_r.get('GPR10')} r11={regs_r.get('GPR11')} r12={regs_r.get('GPR12')}",
        )

    # 8. Snapshot save & restore refusal before storage creation/mutation
    tmp_root = tempfile.mkdtemp(prefix="ss-tau-snap-")
    try:
        nonexistent_bundle = os.path.join(tmp_root, "never-created", "snap-dir")
        env_snap = os.environ.copy()
        env_snap["NS_EXPERIMENTAL_TAU"] = "1"
        proc_s = subprocess.run(
            [BIN, "--restore-snapshot", nonexistent_bundle],
            env=env_snap,
            capture_output=True,
            text=True,
            timeout=30,
        )
        snap_out = proc_s.stdout + proc_s.stderr
        r.check(
            proc_s.returncode == 2
            and "[SNAPSHOT-RESTORE] status=refused" in snap_out
            and "TAU" in snap_out
            and not os.path.exists(os.path.join(tmp_root, "never-created")),
            "snapshot_restore_refusal_before_storage_mutation",
            f"rc={proc_s.returncode} exists={os.path.exists(nonexistent_bundle)}",
        )
        env_snap_off = os.environ.copy()
        env_snap_off["NS_EXPERIMENTAL_TAU"] = "0"
        proc_off = subprocess.run(
            [BIN, "--restore-snapshot", nonexistent_bundle],
            env=env_snap_off,
            capture_output=True,
            text=True,
            timeout=30,
        )
        snap_off_out = proc_off.stdout + proc_off.stderr
        r.check(
            "TAU" not in snap_off_out
            and not os.path.exists(os.path.join(tmp_root, "never-created")),
            "snapshot_restore_off_does_not_trip_tau_refusal",
            f"rc={proc_off.returncode}",
        )

        # Runtime SaveSnapshotInternal() / ss_snapshot_save_to_bundle() refusal checks
        nop_hex = "60000000"
        nonexistent_save = os.path.join(tmp_root, "never-saved", "bundle")
        rc_sv, out_sv, _, _ = r.run_vec(nop_hex, {
            "NS_EXPERIMENTAL_TAU": "1",
            "NS_TEST_TAU_SNAPSHOT_SAVE": nonexistent_save,
        })
        r.check(
            rc_sv == 0
            and "[TAU-SNAP-SAVE] ok=0 " in out_sv
            and "[SNAPSHOT-SAVE] status=refused reason=Experimental PowerPC 7400 TAU" in out_sv
            and '"ok":false' in out_sv
            and "Experimental PowerPC 7400 TAU" in out_sv
            and not os.path.exists(os.path.join(tmp_root, "never-saved")),
            "snapshot_save_refusal_nonexistent_dir_not_created",
            f"exists={os.path.exists(os.path.join(tmp_root, 'never-saved'))}",
        )

        existing_dir = os.path.join(tmp_root, "existing-bundle")
        os.makedirs(existing_dir)
        sentinel_path = os.path.join(existing_dir, "sentinel.txt")
        with open(sentinel_path, "w", encoding="utf-8") as fh:
            fh.write("untouched-tau-sentinel\n")
        rc_ex, out_ex, _, _ = r.run_vec(nop_hex, {
            "NS_EXPERIMENTAL_TAU": "1",
            "NS_TEST_TAU_SNAPSHOT_SAVE": existing_dir,
        })
        with open(sentinel_path, "r", encoding="utf-8") as fh:
            sentinel_after = fh.read()
        r.check(
            rc_ex == 0
            and "[TAU-SNAP-SAVE] ok=0 " in out_ex
            and "[SNAPSHOT-SAVE] status=refused reason=Experimental PowerPC 7400 TAU" in out_ex
            and sentinel_after == "untouched-tau-sentinel\n"
            and sorted(os.listdir(existing_dir)) == ["sentinel.txt"],
            "snapshot_save_refusal_existing_dir_untouched",
            f"entries={os.listdir(existing_dir)}",
        )

        rc_sv_off, out_sv_off, _, _ = r.run_vec(nop_hex, {
            "NS_EXPERIMENTAL_TAU": "0",
            "NS_TEST_TAU_SNAPSHOT_SAVE": nonexistent_save,
        })
        snap_save_lines = [ln for ln in out_sv_off.splitlines() if ln.startswith("[SNAPSHOT-SAVE]")]
        r.check(
            rc_sv_off == 0
            and "[TAU-SNAP-SAVE] ok=0 " in out_sv_off
            and len(snap_save_lines) == 1
            and "status=refused reason=" in snap_save_lines[0]
            and "Experimental PowerPC 7400 TAU" not in snap_save_lines[0]
            and "TAU" not in snap_save_lines[0],
            "snapshot_save_off_does_not_trip_tau_refusal",
            snap_save_lines[0] if snap_save_lines else "missing [SNAPSHOT-SAVE]",
        )
    finally:
        shutil.rmtree(tmp_root, ignore_errors=True)

    total = r.passed + r.failed
    print(f"METRIC tau pass={r.passed} fail={r.failed} total={total}")
    return 0 if r.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
