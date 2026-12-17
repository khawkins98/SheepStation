#!/usr/bin/env python3
"""Multi-family NS_TEST_HEX differential fuzzer and binary-split shrinker.

Generates deterministic PowerPC instruction sequences across GPR/CR/XER, scalar
FP/FPSCR, AltiVec/VMX, memory, and forward-branch families, runs them in batch
mode (NS_TEST_HEX_FILE) through SheepShaver's AArch64 JIT vs interpreter
(NS_USE_JIT=0 or NS_JIT_INTERP_RANGE), optionally cross-checks FP/VMX estimates
with SheepShaver/tools/isa_fp_oracle.py, and reduces any divergence to a
minimal failing sequence via generic binary-split delta minimization.

Leaves SheepShaver/jit-test/pragmatic-differential.py untouched.

Clean-room Tier 2 technique inspiration (zero code imported): Ptolemy v1.0-gold
(dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
guest/antiochus/cpu/{pef.py,build-pef.sh,fuzz.py,capsule.py,generate.py,oracle.py},
GPL-2.0-or-later):
  - Multi-family randomized differential execution across FP, VMX, CR/XER,
    memory, and branches;
  - Generic binary-split shrink() preserving the first divergent register field;
  - External oracle cross-check hook to catch shared JIT+interpreter defects.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
from typing import Callable

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
TOOLS = ROOT / "tools"
DEFAULT_BINARY = ROOT / "src/Unix/SheepShaver"

if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import isa_fp_oracle  # noqa: E402

FAMILIES = ("gpr_cr_xer", "fp", "vmx", "memory", "branch")
REGDUMP_FIELDS = (
    tuple(f"GPR{i}" for i in range(32))
    + ("CR", "LR", "CTR", "XER")
    + tuple(f"FPR{i}" for i in range(32))
    + tuple(f"VR{i}" for i in range(32))
)
TEST_CODE_RANGE = "10004000-10008000"


class XorShift32:
    """Deterministic 32-bit PRNG (seed-stable across Python versions)."""

    def __init__(self, seed: int) -> None:
        self.state = (seed ^ 0x9E3779B9) & 0xFFFFFFFF
        if self.state == 0:
            self.state = 0x6D2B79F5

    def next(self) -> int:
        x = self.state
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.state = x & 0xFFFFFFFF
        return self.state

    def choice(self, seq):
        return seq[self.next() % len(seq)]


# --- PPC instruction encoders (clean-room, big-endian 32-bit words) ---

def _li(r: int, imm: int) -> int:
    return 0x38000000 | (r << 21) | (imm & 0xFFFF)


def _lis(r: int, imm: int) -> int:
    return 0x3C000000 | (r << 21) | (imm & 0xFFFF)


def _addi(rd: int, ra: int, imm: int) -> int:
    return 0x38000000 | (rd << 21) | (ra << 16) | (imm & 0xFFFF)


def _addis(rd: int, ra: int, imm: int) -> int:
    return 0x3C000000 | (rd << 21) | (ra << 16) | (imm & 0xFFFF)


def _ori(ra: int, rs: int, imm: int) -> int:
    return 0x60000000 | (rs << 21) | (ra << 16) | (imm & 0xFFFF)


def _xori(ra: int, rs: int, imm: int) -> int:
    return 0x68000000 | (rs << 21) | (ra << 16) | (imm & 0xFFFF)


def _andi_rc(ra: int, rs: int, imm: int) -> int:
    return 0x70000000 | (rs << 21) | (ra << 16) | (imm & 0xFFFF)


def _xform_31(rd: int, ra: int, rb: int, xo: int, oe: int = 0, rc: int = 0) -> int:
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (oe << 10) | (xo << 1) | rc


def _cmp(op: int, crfd: int, ra: int, simm: int) -> int:
    return (op << 26) | (crfd << 23) | (ra << 16) | (simm & 0xFFFF)


def _cmp_reg(xo: int, crfd: int, ra: int, rb: int) -> int:
    return (31 << 26) | (crfd << 23) | (ra << 16) | (rb << 11) | (xo << 1)


def _rlwinm(ra: int, rs: int, sh: int, mb: int, me: int, rc: int = 0) -> int:
    return (21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc


def _rlwimi(ra: int, rs: int, sh: int, mb: int, me: int, rc: int = 0) -> int:
    return (20 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc


def _mtcrf(crm: int, rs: int) -> int:
    return 0x7C000120 | (rs << 21) | (crm << 12)


def _mcrxr(crfd: int) -> int:
    return (31 << 26) | (crfd << 23) | (512 << 1)


def _mfspr(rd: int, spr: int) -> int:
    spr_enc = ((spr & 0x1F) << 16) | (((spr >> 5) & 0x1F) << 11)
    return (31 << 26) | (rd << 21) | spr_enc | (339 << 1)


def _mtspr(spr: int, rs: int) -> int:
    spr_enc = ((spr & 0x1F) << 16) | (((spr >> 5) & 0x1F) << 11)
    return (31 << 26) | (rs << 21) | spr_enc | (467 << 1)


def _lwz(rd: int, d: int, ra: int) -> int:
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def _stw(rs: int, d: int, ra: int) -> int:
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def _lbz(rd: int, d: int, ra: int) -> int:
    return (34 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def _stb(rs: int, d: int, ra: int) -> int:
    return (38 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def _lhz(rd: int, d: int, ra: int) -> int:
    return (40 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def _lha(rd: int, d: int, ra: int) -> int:
    return (42 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def _sth(rs: int, d: int, ra: int) -> int:
    return (44 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def _lfs(fd: int, d: int, ra: int) -> int:
    return (48 << 26) | (fd << 21) | (ra << 16) | (d & 0xFFFF)


def _lfd(fd: int, d: int, ra: int) -> int:
    return (50 << 26) | (fd << 21) | (ra << 16) | (d & 0xFFFF)


def _stfs(fs: int, d: int, ra: int) -> int:
    return (52 << 26) | (fs << 21) | (ra << 16) | (d & 0xFFFF)


def _stfd(fs: int, d: int, ra: int) -> int:
    return (54 << 26) | (fs << 21) | (ra << 16) | (d & 0xFFFF)


def _aform_fp(op: int, fd: int, fa: int, fb: int, fc: int, xo: int, rc: int = 0) -> int:
    return (op << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (fc << 6) | (xo << 1) | rc


def _xform_fp(op: int, fd: int, fb: int, xo: int, rc: int = 0) -> int:
    return (op << 26) | (fd << 21) | (fb << 11) | (xo << 1) | rc


def _fcmp(crfd: int, fa: int, fb: int, xo: int) -> int:
    return (63 << 26) | (crfd << 23) | (fa << 16) | (fb << 11) | (xo << 1)


def _mtfsfi(crfd: int, imm: int, rc: int = 0) -> int:
    return (63 << 26) | (crfd << 23) | (imm << 12) | (134 << 1) | rc


def _mffs(fd: int, rc: int = 0) -> int:
    return (63 << 26) | (fd << 21) | (583 << 1) | rc


def _vx(vd: int, va: int, vb: int, xo: int, rc: int = 0) -> int:
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (rc << 10) | xo


def _va(vd: int, va: int, vb: int, vc: int, xo: int) -> int:
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def _lvx(vd: int, ra: int, rb: int) -> int:
    return (31 << 26) | (vd << 21) | (ra << 16) | (rb << 11) | (103 << 1)


def _stvx(vs: int, ra: int, rb: int) -> int:
    return (31 << 26) | (vs << 21) | (ra << 16) | (rb << 11) | (231 << 1)


def _b_rel(delta_words: int, lk: int = 0) -> int:
    return (18 << 26) | ((delta_words * 4) & 0x03FFFFFC) | lk


def _bc_rel(bo: int, bi: int, delta_words: int, lk: int = 0) -> int:
    return (16 << 26) | (bo << 21) | (bi << 16) | ((delta_words * 4) & 0xFFFC) | lk


def _load32(reg: int, val: int) -> list[int]:
    return [_lis(reg, (val >> 16) & 0xFFFF), _ori(reg, reg, val & 0xFFFF)]


def _load_f64(freg: int, bits: int, scratch_off: int) -> list[int]:
    return [
        *_load32(3, (bits >> 32) & 0xFFFFFFFF),
        _stw(3, scratch_off, 1),
        *_load32(3, bits & 0xFFFFFFFF),
        _stw(3, scratch_off + 4, 1),
        _lfd(freg, scratch_off, 1),
    ]


def build_preamble(seed: int) -> list[int]:
    """Deterministic setup for r11/r12 scratch bases, GPR, CR, XER, CTR, FPR, VR."""
    rng = XorShift32(seed)
    words: list[int] = [
        _mfspr(27, 8),        # preserve terminal LR (0x10008000) across bl in body
        _addi(11, 1, 0x200),  # general memory scratch [r11 + 0..0xfc]
        _addi(12, 1, 0x400),  # 16-byte aligned VMX scratch [r12 + 0..0x70]
        _li(10, 0x20),        # bounded index offset for indexed ops
    ]
    # Seed general memory scratch [r11 + 0..0x7c]
    for off in range(0, 0x80, 4):
        words.extend(_load32(3, rng.next()))
        words.append(_stw(3, off, 11))

    # Seed VMX scratch vectors (finite floats + byte lanes + permute masks)
    vmx_seeds = [
        (0x3F800000, 0x40000000, 0xBF800000, 0x40400000),  # 1.0, 2.0, -1.0, 3.0
        (0x3F000000, 0x40200000, 0xC0000000, 0x3E800000),  # 0.5, 2.5, -2.0, 0.25
        (0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F),  # permute/byte lanes
        (0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E1F),
        (0x7F8001FF, 0x40C01090, 0x7E8102FE, 0x41C11191),
        (0x00000000, 0x00000000, 0x00000000, 0x00010000),  # VSCR[NJ]=1
    ]
    for idx, vec in enumerate(vmx_seeds):
        base = idx * 16
        for lane, val in enumerate(vec):
            words.extend(_load32(3, val))
            words.append(_stw(3, base + lane * 4, 12))
    for vreg in range(1, 7):
        words.extend([_li(3, (vreg - 1) * 16), _lvx(vreg, 12, 3)])
    # Set VSCR[NJ]=1 from v6 and mark v1..v6 in VRSAVE
    words.append(_vx(0, 0, 6, 1604))  # mtvscr v6
    words.extend(_load32(3, 0x7E000000))
    words.append(_mtspr(256, 3))

    # Seed f1..f6 with varied finite/denormal/signed IEEE doubles
    fp_seeds = [
        0x3FF8000000000000,  # 1.5
        0x4004000000000000,  # 2.5
        0xC00A000000000000,  # -3.25
        0x3FE0000000000000,  # 0.5
        0x3FF0000000000001,  # 1 + eps
        0x8000000000000000,  # -0.0
    ]
    for idx, bits in enumerate(fp_seeds, start=1):
        words.extend(_load_f64(idx, bits, 0x100 + idx * 8))
    words.extend([_mtfsfi(0, 0), _mtfsfi(1, 0), _mtfsfi(2, 0), _mtfsfi(3, 0), _mtfsfi(7, seed & 3)])

    # Seed CR, XER, CTR, LR, and working GPRs r3..r9 (r10=0x20, r11, r12 preserved)
    words.extend(_load32(3, rng.next()))
    words.append(_mtcrf(0xFF, 3))
    words.extend(_load32(3, rng.next() & 0xE000007F))
    words.append(_mtspr(1, 3))   # XER
    words.extend(_load32(3, (rng.next() % 4) + 1))
    words.append(_mtspr(9, 3))   # CTR
    for gpr in range(3, 10):
        words.extend(_load32(gpr, rng.next()))
    return words


def build_epilogue() -> list[int]:
    """Expose scratch memory, LR, FPSCR, and VSCR into REGDUMP-visible slots."""
    return [
        _mfspr(26, 8),         # snapshot body LR before restoring terminal LR
        _mtspr(8, 27),         # restore terminal LR so appended blr returns cleanly
        _mffs(31),
        _vx(31, 0, 0, 1540),   # mfvscr v31
        _lwz(28, 0, 11),
        _lwz(29, 4, 11),
        _lwz(30, 8, 11),
        _lwz(31, 12, 11),
    ]


def _gen_gpr_cr_xer(rng: XorShift32) -> int:
    regs = (3, 4, 5, 6, 7, 8, 9)
    rd, ra, rb = rng.choice(regs), rng.choice(regs), rng.choice(regs)
    kind = rng.next() % 8
    if kind == 0:
        return _addi(rd, ra, rng.next() & 0xFFFF)
    if kind == 1:
        return rng.choice((_ori, _xori, _andi_rc))(ra, rd, rng.next() & 0xFFFF)
    if kind == 2:
        xo = rng.choice((266, 10, 138, 40, 8, 136, 202, 234, 200, 232))
        oe = rng.next() & 1
        rc = rng.next() & 1
        return _xform_31(rd, ra, rb, xo, oe=oe, rc=rc)
    if kind == 3:
        xo = rng.choice((28, 60, 124, 316, 284, 412, 444, 476, 235, 75, 11, 24, 536, 792))
        return _xform_31(ra, rd, rb, xo, rc=rng.next() & 1)
    if kind == 4:
        xo = rng.choice((104, 26, 954, 922))
        return _xform_31(rd, ra, 0, xo, rc=rng.next() & 1 if xo == 104 else 0)
    if kind == 5:
        sh = rng.next() & 31
        mb = rng.next() & 31
        me = rng.next() & 31
        return rng.choice((_rlwinm, _rlwimi))(ra, rd, sh, mb, me, rng.next() & 1)
    if kind == 6:
        if rng.next() & 1:
            return _cmp(rng.choice((10, 11)), rng.next() & 7, ra, rng.next() & 0xFFFF)
        return _cmp_reg(rng.choice((0, 32)), rng.next() & 7, ra, rb)
    if rng.next() & 1:
        return _mtcrf(1 << (rng.next() & 7), rd)
    return _mcrxr(rng.next() & 7)


def _gen_fp(rng: XorShift32) -> int:
    fregs = (1, 2, 3, 4, 5, 6)
    fd, fa, fb, fc = (rng.choice(fregs) for _ in range(4))
    kind = rng.next() % 7
    if kind == 0:
        op = rng.choice((59, 63))
        xo = rng.choice((20, 21, 18))  # fsub/fadd/fdiv
        return _aform_fp(op, fd, fa, fb, 0, xo, rc=rng.next() & 1)
    if kind == 1:
        op = rng.choice((59, 63))
        return _aform_fp(op, fd, fa, 0, fc, 25, rc=rng.next() & 1)  # fmul(s)
    if kind == 2:
        op = rng.choice((59, 63))
        xo = rng.choice((28, 29, 30, 31))  # fmsub/fmadd/fnmsub/fnmadd
        return _aform_fp(op, fd, fa, fb, fc, xo, rc=rng.next() & 1)
    if kind == 3:
        xo = rng.choice((12, 14, 15, 40, 72, 136, 264))  # frsp/fctiw/fctiwz/fneg/fmr/fnabs/fabs
        return _xform_fp(63, fd, fb, xo, rc=rng.next() & 1)
    if kind == 4:
        return _aform_fp(63, fd, fa, fb, fc, 23, rc=rng.next() & 1)  # fsel
    if kind == 5:
        if rng.next() & 1:
            return _fcmp(rng.next() & 7, fa, fb, rng.choice((0, 32)))
        return _mtfsfi(7, rng.next() & 3)
    off = 0x100 + (rng.next() % 16) * 8
    return rng.choice((_lfs, _lfd, _stfs, _stfd))(fd, off, 1)


def _gen_vmx(rng: XorShift32) -> int:
    vregs = (1, 2, 3, 4, 5, 6)
    vd, va, vb, vc = (rng.choice(vregs) for _ in range(4))
    kind = rng.next() % 5
    if kind == 0:
        xo = rng.choice((
            10, 74, 1034, 1098,  # vaddfp, vsubfp, vmaxfp, vminfp
            394, 458, 330, 266,  # vexptefp, vlogefp, vrsqrtefp, vrefp
            522, 586, 650, 714,  # vrfin, vrfiz, vrfip, vrfim
            198, 454, 710, 966,  # vcmpeqfp, vcmpgefp, vcmpgtfp, vcmpbfp
        ))
        rc = 1 if xo in (198, 454, 710, 966) and (rng.next() & 1) else 0
        if xo in (394, 458, 330, 266, 522, 586, 650, 714):
            va = 0
        return _vx(vd, va, vb, xo, rc=rc)
    if kind == 1:
        xo = rng.choice((46, 47, 42, 43))  # vmaddfp, vnmsubfp, vsel, vperm
        return _va(vd, va, vb, vc, xo)
    if kind == 2:
        xo = rng.choice((0, 64, 128, 1024, 1088, 1152, 512, 576, 640, 768, 832, 896))
        return _vx(vd, va, vb, xo)
    if kind == 3:
        xo = rng.choice((12, 268, 396, 14, 78, 142, 206, 270, 334, 462, 1028, 1092, 1156, 1220))
        return _vx(vd, va, vb, xo)
    # Bounded 16-byte aligned VMX load/store using r12 (base) and r0/r10 (offset 0 or 0x20)
    idx_reg = 0 if (rng.next() & 1) else 10
    return rng.choice((_lvx, _stvx))(vd, 12, idx_reg)


def _gen_memory(rng: XorShift32) -> int:
    regs = (3, 4, 5, 6, 7, 8, 9)
    rd = rng.choice(regs)
    kind = rng.next() % 4
    if kind == 0:
        off = (rng.next() % 32) * 4
        return rng.choice((_lwz, _stw))(rd, off, 11)
    if kind == 1:
        off = (rng.next() % 64) * 2
        return rng.choice((_lhz, _lha, _sth))(rd, off, 11)
    if kind == 2:
        off = rng.next() % 128
        return rng.choice((_lbz, _stb))(rd, off, 11)
    # Indexed / byte-reversed load/store at [r11 + (0 or r10=0x20)]
    rb = 0 if (rng.next() & 1) else 10
    xo = rng.choice((23, 151, 534, 662))  # lwzx, stwx, lwbrx, stwbrx
    return _xform_31(rd, 11, rb, xo)


def _gen_branch(rng: XorShift32, remaining: int) -> int:
    delta = 1 + (rng.next() % min(4, remaining))
    kind = rng.next() % 3
    if kind == 0:
        return _b_rel(delta, lk=0)
    if kind == 1:
        bo = rng.choice((4, 12, 16, 18, 20))
        bi = rng.next() & 31
        return _bc_rel(bo, bi, delta, lk=0)
    return _b_rel(delta, lk=1)  # forward bl (updates LR, continues into body)


def branch_target_in_bounds(words: list[int]) -> bool:
    """Reject candidates whose relative branches jump backward or past epilogue entry."""
    n = len(words)
    for idx, w in enumerate(words):
        op = (w >> 26) & 0x3F
        if op == 18:
            li = w & 0x03FFFFFC
            if li & 0x02000000:
                li -= 0x04000000
            target = idx + (li // 4)
            if li <= 0 or target > n:
                return False
        elif op == 16:
            bd = w & 0xFFFC
            if bd & 0x8000:
                bd -= 0x10000
            target = idx + (bd // 4)
            if bd <= 0 or target > n:
                return False
    return True


def generate_case(seed: int, families: tuple[str, ...] = FAMILIES, length: int = 24) -> dict:
    rng = XorShift32(seed)
    body: list[int] = []
    for i in range(length):
        fam = families[(seed + i + rng.next()) % len(families)]
        remaining = length - i
        if fam == "gpr_cr_xer":
            body.append(_gen_gpr_cr_xer(rng))
        elif fam == "fp":
            body.append(_gen_fp(rng))
        elif fam == "vmx":
            body.append(_gen_vmx(rng))
        elif fam == "memory":
            body.append(_gen_memory(rng))
        elif fam == "branch":
            body.append(_gen_branch(rng, remaining))
        else:
            raise ValueError(f"unknown family: {fam}")
    return {
        "seed": seed,
        "families": list(families),
        "preamble": build_preamble(seed),
        "body": body,
        "epilogue": build_epilogue(),
    }


def assemble_hex(case: dict, body: list[int] | None = None) -> str:
    words = case["preamble"] + (case["body"] if body is None else body) + case["epilogue"]
    return " ".join(f"{w & 0xFFFFFFFF:08x}" for w in words)


def parse_batch_regdumps(stderr_text: str) -> dict[str, tuple[dict[str, str], str]]:
    results: dict[str, str] = {}
    current_name: str | None = None
    current_lines: list[str] = []
    for line in stderr_text.splitlines():
        m = re.match(r"^=== VECTOR (\S+) ===$", line)
        if m:
            if current_name is not None:
                results[current_name] = "\n".join(current_lines)
            current_name = m.group(1)
            current_lines = []
        elif current_name is not None:
            current_lines.append(line)
    if current_name is not None:
        results[current_name] = "\n".join(current_lines)

    parsed: dict[str, tuple[dict[str, str], str]] = {}
    for name, block in results.items():
        m = re.search(r"REGDUMP: (.*)", block)
        if not m:
            raise RuntimeError(f"missing REGDUMP for {name}:\n{block}")
        fields = dict(tok.split("=", 1) for tok in m.group(1).split())
        parsed[name] = (fields, block)
    return parsed


def compare_regdumps(
    jit_fields: dict[str, str],
    ref_fields: dict[str, str],
) -> list[tuple[str, str, str]]:
    """Return [(field, jit_val, ref_val)] in canonical field order."""
    diffs: list[tuple[str, str, str]] = []
    for field in REGDUMP_FIELDS:
        jv = jit_fields.get(field)
        rv = ref_fields.get(field)
        if jv != rv:
            diffs.append((field, str(jv), str(rv)))
    return diffs


def run_batch_hex(
    binary: Path,
    hex_entries: list[tuple[str, str]],
    *,
    mode: str,
    interp_range: str = TEST_CODE_RANGE,
    timeout: int = 120,
) -> dict[str, tuple[dict[str, str], str]]:
    with tempfile.TemporaryDirectory(prefix="ss-mf-fuzz-") as d:
        tmp = Path(d)
        prefs = tmp / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        hex_file = tmp / "vectors.hex"
        hex_file.write_text("".join(f"{name}\t{hx}\n" for name, hx in hex_entries))
        home = tmp / "home"
        home.mkdir()

        env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        env.update(
            HOME=str(home),
            NS_TEST_HEX_FILE=str(hex_file),
            NS_TEST_DUMP="1",
        )
        if mode == "jit":
            env["NS_USE_JIT"] = "0"
            env["NS_TEST_JIT"] = "1"
        elif mode == "interp":
            env["NS_USE_JIT"] = "0"
        elif mode == "range":
            env["NS_USE_JIT"] = "0"
            env["NS_TEST_JIT"] = "1"
            env["NS_JIT_INTERP_RANGE"] = interp_range
        else:
            raise ValueError(f"unsupported mode: {mode}")

        proc = subprocess.run(
            [str(binary), "--config", str(prefs)],
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"SheepShaver mode={mode} failed rc={proc.returncode}:\n{proc.stderr}")
        return parse_batch_regdumps(proc.stderr)


def evaluate_batch_cases(
    binary: Path,
    cases: list[dict],
    *,
    interp_mode: str = "interp",
    mutant_word: int | None = None,
) -> list[dict]:
    entries = [(f"case_{c['seed']}", assemble_hex(c)) for c in cases]
    jit_parsed = run_batch_hex(binary, entries, mode="jit")
    ref_parsed = run_batch_hex(binary, entries, mode=interp_mode)

    outcomes: list[dict] = []
    for c in cases:
        name = f"case_{c['seed']}"
        j_fields, j_block = jit_parsed[name]
        r_fields, _ = ref_parsed[name]
        if "native blocks executed=0" in j_block or "reached_sentinel=1" not in j_block:
            raise RuntimeError(f"{name}: JIT arm did not execute native sentinel:\n{j_block}")
        if mutant_word is not None and mutant_word in c["body"]:
            j_fields = dict(j_fields)
            j_fields["GPR3"] = f"{(int(j_fields['GPR3'], 16) ^ 0x1) & 0xFFFFFFFF:08x}"
        diffs = compare_regdumps(j_fields, r_fields)
        outcomes.append({
            "case": c,
            "diverged": bool(diffs),
            "first_field": diffs[0][0] if diffs else None,
            "diffs": diffs,
        })
    return outcomes


def shrink(
    words: list[int],
    test_fn: Callable[[list[int]], tuple[bool, str | None]],
    *,
    max_evals: int = 512,
    preserve_field: bool = True,
) -> tuple[list[int], dict]:
    """Generic binary-split chunk removal preserving first divergent REGDUMP field."""
    evals = 1
    ok, target_field = test_fn(words)
    if not ok:
        return list(words), {
            "shrunk": False,
            "initial_len": len(words),
            "final_len": len(words),
            "evals": evals,
            "first_field": None,
            "complete": True,
        }

    current = list(words)
    chunk = max(1, len(current) // 2)
    complete = True
    while len(current) > 1 and chunk >= 1:
        removed_any = False
        idx = 0
        while idx < len(current) and len(current) > 1:
            if evals >= max_evals:
                complete = False
                break
            candidate = current[:idx] + current[idx + chunk:]
            if not candidate or not branch_target_in_bounds(candidate):
                idx += chunk
                continue
            evals += 1
            cand_ok, cand_field = test_fn(candidate)
            if cand_ok and (not preserve_field or target_field is None or cand_field == target_field):
                current = candidate
                removed_any = True
                if len(current) <= 1:
                    break
                chunk = min(chunk, max(1, len(current) // 2))
            else:
                idx += chunk
        if not complete or len(current) <= 1:
            break
        if not removed_any:
            if chunk == 1:
                break
            chunk = max(1, chunk // 2)

    return current, {
        "shrunk": len(current) < len(words),
        "initial_len": len(words),
        "final_len": len(current),
        "evals": evals,
        "first_field": target_field,
        "complete": complete,
    }


def make_live_shrink_predicate(
    binary: Path,
    case: dict,
    *,
    interp_mode: str = "interp",
    mutant_word: int | None = None,
) -> Callable[[list[int]], tuple[bool, str | None]]:
    def _test(candidate_body: list[int]) -> tuple[bool, str | None]:
        trial = dict(case, body=candidate_body)
        res = evaluate_batch_cases(
            binary, [trial], interp_mode=interp_mode, mutant_word=mutant_word
        )[0]
        return res["diverged"], res["first_field"]
    return _test


def run_fp_oracle_crosscheck(binary: Path) -> tuple[bool, str]:
    """Cross-check live scalar fres/frsqrte & AltiVec FP against pure-Fraction isa_fp_oracle."""
    runner_script = HERE / "run-isa-fp-oracles.py"
    if not runner_script.is_file():
        return False, f"missing {runner_script}"
    proc = subprocess.run(
        [sys.executable, str(runner_script), "--binary", str(binary), "--routes", "interp", "jit"],
        capture_output=True,
        text=True,
        timeout=180,
    )
    summary_lines = [ln for ln in proc.stdout.splitlines() if ln.startswith("ISA-FP-ORACLE")]
    ok = proc.returncode == 0 and len(summary_lines) == 2
    detail = "; ".join(summary_lines) if summary_lines else (proc.stdout + proc.stderr).strip()
    return ok, detail


def verify_isa_fp_oracle_smoke() -> bool:
    """Offline sanity check that isa_fp_oracle is wired and rejects mismatches."""
    bad, _ = isa_fp_oracle.check_altivec_fp_case(
        "vaddfp", 0x1041180A,
        (0x3F800000, 0x40000000, 0x40400000, 0x40800000),
        (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
        (0, 0, 0, 0),
        0x00010001, 0xA5C39E51,
        (0x40000000, 0x40400000, 0x40800000, 0x40A00000), 0xA5C39E51,
    )
    return bad == []


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    ap.add_argument("--seeds", type=int, default=20)
    ap.add_argument("--length", type=int, default=24)
    ap.add_argument("--families", nargs="+", default=list(FAMILIES), choices=list(FAMILIES))
    ap.add_argument("--interp-mode", default="interp", choices=("interp", "range"))
    ap.add_argument("--oracle-crosscheck", action="store_true",
                    help="also run run-isa-fp-oracles.py against tools/isa_fp_oracle.py")
    ap.add_argument("--inject-mutant", action="store_true",
                    help="red-first control: inject a 1-instruction mutant and verify shrink() isolates it")
    args = ap.parse_args()

    binary = args.binary.resolve(strict=True)
    if not verify_isa_fp_oracle_smoke():
        print("FAIL: isa_fp_oracle offline smoke failed")
        return 1

    if args.inject_mutant:
        # Deliberate 1-instruction mutant placed inside a multi-family sequence
        mutant_word = _xform_31(7, 5, 6, 266)  # add r7, r5, r6
        case = generate_case(0, families=tuple(args.families), length=args.length)
        mid = len(case["body"]) // 2
        case["body"] = case["body"][:mid] + [mutant_word] + case["body"][mid:]
        outcomes = evaluate_batch_cases(
            binary, [case], interp_mode=args.interp_mode, mutant_word=mutant_word
        )
        if not outcomes[0]["diverged"]:
            print("FAIL: --inject-mutant did not diverge")
            return 1
        pred = make_live_shrink_predicate(
            binary, case, interp_mode=args.interp_mode, mutant_word=mutant_word
        )
        reduced, stats = shrink(case["body"], pred)
        print(
            f"MUTANT-SHRINK initial={stats['initial_len']} final={stats['final_len']} "
            f"evals={stats['evals']} reduced={[f'{w:08x}' for w in reduced]} "
            f"expected={mutant_word:08x}"
        )
        if reduced != [mutant_word]:
            print("FAIL: shrink() did not isolate the exact injected mutant word")
            return 1
        print("PASS: --inject-mutant isolated exact 1-instruction mutant")
        return 0

    cases = [
        generate_case(seed, families=tuple(args.families), length=args.length)
        for seed in range(args.seeds)
    ]
    outcomes = evaluate_batch_cases(binary, cases, interp_mode=args.interp_mode)
    diverged = [o for o in outcomes if o["diverged"]]
    print(
        f"MULTI-FAMILY-FUZZ seeds={len(cases)} families={','.join(args.families)} "
        f"interp_mode={args.interp_mode} diverged={len(diverged)}"
    )
    if diverged:
        first = diverged[0]
        c = first["case"]
        pred = make_live_shrink_predicate(binary, c, interp_mode=args.interp_mode)
        reduced, stats = shrink(c["body"], pred)
        print(
            f"FIRST-DIVERGENCE seed={c['seed']} field={first['first_field']} "
            f"shrunk={stats['initial_len']}->{stats['final_len']} "
            f"words={[f'{w:08x}' for w in reduced]}"
        )
        return 1

    if args.oracle_crosscheck:
        ok, detail = run_fp_oracle_crosscheck(binary)
        print(f"ORACLE-CROSSCHECK ok={int(ok)} {detail}")
        if not ok:
            return 1

    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
