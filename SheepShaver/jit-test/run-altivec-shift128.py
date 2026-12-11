#!/usr/bin/env python3
"""Differential parity and codegen test for native AltiVec 128-bit shifts
(vsl, vsr, vslo, vsro) - Wave 2 Lead 8B (#36 census #394).

Verifies bit-for-bit interpreter vs JIT equivalence on the real SheepShaver
binary across:
  1. All 128 total bit shift amounts (0..127 = 16 octet shifts x 8 bit shifts)
     for vslo+vsl (left) and vsro+vsr (right), plus standalone vslo/vsro (0..15)
     and vsl/vsr (0..7).
  2. Non-uniform vB bytes (byte 15 holds shift count while bytes 0..14 hold
     conflicting patterns like 0xFF, 0x55, 0xAA, 0x87) matching interpreter
     vB.b[ev_mixed::byte_element(15)] semantics.
  3. All operand aliasing cases: vD==vA, vD==vB, vA==vB, vD==vA==vB, distinct.
  4. Both VR RA enabled (default) and VR RA rollback (NS_JIT_VR_RA=0).
  5. Exact rollback behavior under NS_JIT_ALTIVEC_SHIFT_128=0 (interpreter
     fallback) vs =1 (zero AltiVec fallback census hits, native NEON emitted).
  6. Self-loop persistence with vslo+vsl / vsro+vsr inside a bdnz loop.
  7. Preservation of CR0 and VSCR[SAT] across all 4 ops.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BINARY = REPO_ROOT / "SheepShaver" / "src" / "Unix" / "SheepShaver"


def D(op: int, rt: int, ra: int, imm: int) -> int:
    return ((op & 0x3F) << 26) | ((rt & 31) << 21) | ((ra & 31) << 16) | (imm & 0xFFFF)


def X(op: int, rt: int, ra: int, rb: int, xo: int, rc: int = 0) -> int:
    return ((op & 0x3F) << 26) | ((rt & 31) << 21) | ((ra & 31) << 16) | ((rb & 31) << 11) | ((xo & 0x3FF) << 1) | (rc & 1)


def BC(bo: int, bi: int, disp: int) -> int:
    return (16 << 26) | ((bo & 31) << 21) | ((bi & 31) << 16) | (disp & 0xFFFC)


def MTSPR(spr: int, rs: int) -> int:
    spr_enc = ((spr & 31) << 5) | ((spr >> 5) & 31)
    return (31 << 26) | ((rs & 31) << 21) | (spr_enc << 11) | (467 << 1)


def VX(vd: int, va: int, vb: int, xo: int) -> int:
    return (4 << 26) | ((vd & 31) << 21) | ((va & 31) << 16) | ((vb & 31) << 11) | (xo & 0x7FF)


def load_imm32(reg: int, val: int) -> list[int]:
    hi = (val >> 16) & 0xFFFF
    lo = val & 0xFFFF
    return [D(15, reg, 0, hi), D(24, reg, reg, lo)]


def store_vec_to_mem(base_reg: int, off: int, words4: tuple[int, int, int, int], tmp_reg: int = 11) -> list[int]:
    insns: list[int] = []
    for idx, w in enumerate(words4):
        insns.extend(load_imm32(tmp_reg, w))
        insns.append(D(36, tmp_reg, base_reg, off + idx * 4))  # stw
    return insns


def lvx(vd: int, ra: int, rb: int) -> int:
    return X(31, vd, ra, rb, 103)


def stvx(vs: int, ra: int, rb: int) -> int:
    return X(31, vs, ra, rb, 231)


def vsl(vd: int, va: int, vb: int) -> int:
    return VX(vd, va, vb, 452)


def vsr(vd: int, va: int, vb: int) -> int:
    return VX(vd, va, vb, 708)


def vslo(vd: int, va: int, vb: int) -> int:
    return VX(vd, va, vb, 1036)


def vsro(vd: int, va: int, vb: int) -> int:
    return VX(vd, va, vb, 1100)


def load_vec_to_gprs(base_reg: int, off: int, gprs: tuple[int, int, int, int]) -> list[int]:
    return [D(32, g, base_reg, off + i * 4) for i, g in enumerate(gprs)]


def build_vectors() -> list[tuple[str, str]]:
    """Construct exhaustive test vectors leaving outputs in GPR3..GPR10 + CR."""
    vectors: list[tuple[str, str]] = []
    # Data buffer sits at r1 + 0x100 (16-byte aligned in stack area; r1 = stack_addr).
    # Use r10 = r1 - 0x200 (safe scratch frame below initial SP), r12 = offset reg.
    pat_a = (0x01234567, 0x89ABCDEF, 0xFEDCBA98, 0x76543210)
    pat_a2 = (0xA55A0FF0, 0x13579BDF, 0x2468ACE0, 0xDEADCAFE)

    def emit_setup_buf(off_a: int, vec_a: tuple[int, int, int, int],
                       off_b: int, vec_b: tuple[int, int, int, int]) -> list[int]:
        ins: list[int] = [D(14, 10, 1, -0x200 & 0xFFFF)]  # addi r10, r1, -0x200
        ins.extend(store_vec_to_mem(10, off_a, vec_a, tmp_reg=11))
        ins.extend(store_vec_to_mem(10, off_b, vec_b, tmp_reg=11))
        ins.append(D(14, 12, 0, off_a))
        ins.append(lvx(1, 10, 12))
        ins.append(D(14, 12, 0, off_b))
        ins.append(lvx(2, 10, 12))
        return ins

    def emit_store_and_read(vd: int, off_out: int, gprs: tuple[int, int, int, int]) -> list[int]:
        return [
            D(14, 12, 0, off_out),
            stvx(vd, 10, 12),
            *load_vec_to_gprs(10, off_out, gprs),
        ]

    # 1. All 16 octet shift amounts 0..15 for vslo and vsro, with NON-UNIFORM vB bytes
    #    (bytes 0..14 hold conflicting junk; only byte 15 bits [6:3] = sh << 3 matter,
    #    plus bit 7 and low bits [2:0] polluted to verify exact masking!).
    for sh in range(16):
        b15 = ((sh & 15) << 3) | (0x80 if (sh & 1) else 0x00) | (sh & 7)
        vb_nonunif = (0xFF55AA00, 0x7F801234, 0xCAFEBABE, 0xDEADBE00 | b15)
        ins = emit_setup_buf(0x00, pat_a, 0x10, vb_nonunif)
        ins.append(vslo(3, 1, 2))
        ins.append(vsro(4, 1, 2))
        ins.extend(emit_store_and_read(3, 0x20, (3, 4, 5, 6)))
        ins.extend(emit_store_and_read(4, 0x30, (7, 8, 9, 13)))
        vectors.append((f"octet_sh_{sh:02d}", " ".join(f"{w:08x}" for w in ins)))

    # 2. All 8 bit shift amounts 0..7 for vsl and vsr, with NON-UNIFORM vB bytes
    #    and upper bits of byte 15 polluted!
    for sh in range(8):
        b15 = 0xF8 | (sh & 7)
        vb_nonunif = (0x01020304, 0x05060708, 0x090A0B0C, 0xA55AF000 | b15)
        ins = emit_setup_buf(0x00, pat_a, 0x10, vb_nonunif)
        ins.append(vsl(3, 1, 2))
        ins.append(vsr(4, 1, 2))
        ins.extend(emit_store_and_read(3, 0x20, (3, 4, 5, 6)))
        ins.extend(emit_store_and_read(4, 0x30, (7, 8, 9, 13)))
        vectors.append((f"bit_sh_{sh}", " ".join(f"{w:08x}" for w in ins)))

    # 3. Full 128-bit shift sweep 0..127 (CopyBits idiom: vslo+vsl and vsro+vsr)!
    #    Pack 8 shift counts per vector (16 vectors x 8 = all 128 bit shifts 0..127),
    #    XOR-folding results into v5 (left) and v6 (right) so every single shift 0..127
    #    is checked bit-for-bit against the interpreter!
    for group in range(16):
        ins = [D(14, 10, 1, -0x200 & 0xFFFF)]
        ins.extend(store_vec_to_mem(10, 0x00, pat_a2, tmp_reg=11))
        ins.append(D(14, 12, 0, 0x00))
        ins.append(lvx(1, 10, 12))
        # Zero accumulators v5, v6 via vxor
        ins.append(VX(5, 5, 5, 1220))
        ins.append(VX(6, 6, 6, 1220))
        for sub in range(8):
            total_bits = group * 8 + sub
            vb_words = (0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00 | (total_bits & 0x7F))
            ins.extend(store_vec_to_mem(10, 0x10, vb_words, tmp_reg=11))
            ins.append(D(14, 12, 0, 0x10))
            ins.append(lvx(2, 10, 12))
            # CopyBits left: vslo + vsl
            ins.append(vslo(3, 1, 2))
            ins.append(vsl(3, 3, 2))
            ins.append(VX(5, 5, 3, 1220))  # vxor v5, v5, v3
            # CopyBits right: vsro + vsr
            ins.append(vsro(4, 1, 2))
            ins.append(vsr(4, 4, 2))
            ins.append(VX(6, 6, 4, 1220))  # vxor v6, v6, v4
        ins.extend(emit_store_and_read(5, 0x20, (3, 4, 5, 6)))
        ins.extend(emit_store_and_read(6, 0x30, (7, 8, 9, 13)))
        vectors.append((f"sweep128_g{group:02d}", " ".join(f"{w:08x}" for w in ins)))

    # 4. All register aliasing combinations (vD==vA, vD==vB, vA==vB, vD==vA==vB)
    #    for all 4 ops!
    alias_vb = (0x12345678, 0x9ABCDEF0, 0x0F1E2D3C, 0x4B5A693D)  # b15=0x3D -> octet=7, bit=5
    for op_name, op_fn in (("vsl", vsl), ("vsr", vsr), ("vslo", vslo), ("vsro", vsro)):
        # vD == vA
        ins = emit_setup_buf(0x00, pat_a, 0x10, alias_vb)
        ins.append(op_fn(1, 1, 2))
        ins.extend(emit_store_and_read(1, 0x20, (3, 4, 5, 6)))
        vectors.append((f"alias_vd_eq_va_{op_name}", " ".join(f"{w:08x}" for w in ins)))

        # vD == vB
        ins = emit_setup_buf(0x00, pat_a, 0x10, alias_vb)
        ins.append(op_fn(2, 1, 2))
        ins.extend(emit_store_and_read(2, 0x20, (3, 4, 5, 6)))
        vectors.append((f"alias_vd_eq_vb_{op_name}", " ".join(f"{w:08x}" for w in ins)))

        # vA == vB (distinct vD)
        ins = emit_setup_buf(0x00, alias_vb, 0x10, alias_vb)
        ins.append(op_fn(3, 1, 1))
        ins.extend(emit_store_and_read(3, 0x20, (3, 4, 5, 6)))
        vectors.append((f"alias_va_eq_vb_{op_name}", " ".join(f"{w:08x}" for w in ins)))

        # vD == vA == vB
        ins = emit_setup_buf(0x00, alias_vb, 0x10, alias_vb)
        ins.append(op_fn(1, 1, 1))
        ins.extend(emit_store_and_read(1, 0x20, (3, 4, 5, 6)))
        vectors.append((f"alias_all_same_{op_name}", " ".join(f"{w:08x}" for w in ins)))

    # 5. Self-loop persistence test: b +4 splits the block right at the loop top so
    #    jit_self_loop_prescan compiles the bdnz loop as a persisted self-loop
    #    containing all 4 ops (vslo/vsl/vsro/vsr) + vor/vxor across 8 iterations!
    vb_step = (0x00000000, 0x00000000, 0x00000000, 0x0000000B)  # octet=1, bit=3
    ins = emit_setup_buf(0x00, pat_a, 0x10, vb_step)
    ins.append(VX(3, 3, 3, 1220))  # v3 = 0
    ins.append(D(14, 15, 0, 8))    # li r15, 8
    ins.append(MTSPR(9, 15))       # mtctr r15
    ins.append(0x48000004)         # b .+4 (end setup block so loop starts at block PC 0)
    # Loop body (6 insns -> back-branch disp = -24 = -6*4):
    ins.append(vslo(4, 1, 2))
    ins.append(vsl(4, 4, 2))
    ins.append(vsro(5, 1, 2))
    ins.append(vsr(5, 5, 2))
    ins.append(VX(1, 4, 5, 1156))  # vor v1, v4, v5
    ins.append(VX(3, 3, 1, 1220))  # vxor v3, v3, v1
    ins.append(BC(16, 0, -24 & 0xFFFC))  # bdnz .-24
    ins.extend(emit_store_and_read(3, 0x20, (3, 4, 5, 6)))
    ins.extend(emit_store_and_read(1, 0x30, (7, 8, 9, 13)))
    vectors.append(("self_loop_all4", " ".join(f"{w:08x}" for w in ins)))

    # 6. CR0 + NZCV preservation across all 4 ops (andi. sets CR0, then all 4 ops,
    #    then conditional branch + mfcr).
    ins = emit_setup_buf(0x00, pat_a, 0x10, alias_vb)
    ins.append(D(14, 14, 0, 5))
    ins.append(D(28, 14, 14, 5))  # andi. r14, r14, 5 -> CR0 = GT (0x4)
    ins.append(vslo(3, 1, 2))
    ins.append(vsl(3, 3, 2))
    ins.append(vsro(4, 1, 2))
    ins.append(vsr(4, 4, 2))
    ins.append(X(31, 15, 0, 0, 19))  # mfcr r15
    ins.extend(emit_store_and_read(3, 0x20, (3, 4, 5, 6)))
    ins.extend(emit_store_and_read(4, 0x30, (7, 8, 9, 13)))
    vectors.append(("cr0_preserve_all4", " ".join(f"{w:08x}" for w in ins)))

    return vectors


def run_batch(binary: Path, vectors: list[tuple[str, str]], extra_env: dict[str, str]) -> tuple[dict[str, str], str]:
    with tempfile.NamedTemporaryFile("w", prefix="altivec-shift128-", suffix=".tsv", delete=False) as tf:
        path = Path(tf.name)
        for name, hx in vectors:
            tf.write(f"{name}\t{hx}\n")
    try:
        env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        env["NS_TEST_HEX_FILE"] = str(path)
        env["NS_TEST_DUMP"] = "1"
        env.update(extra_env)
        proc = subprocess.run([str(binary)], env=env, capture_output=True, text=True, timeout=60)
        if proc.returncode != 0:
            raise RuntimeError(f"SheepShaver failed rc={proc.returncode}:\n{proc.stderr[-1500:]}")
        regdumps: dict[str, str] = {}
        cur: str | None = None
        for line in proc.stderr.splitlines():
            m = re.match(r"^=== VECTOR (\S+) ===$", line)
            if m:
                cur = m.group(1)
            elif cur is not None and line.startswith("REGDUMP:"):
                regdumps[cur] = line
        if len(regdumps) != len(vectors):
            missing = [n for n, _ in vectors if n not in regdumps]
            raise RuntimeError(f"Missing REGDUMP for {len(missing)} vectors: {missing[:5]}")
        return regdumps, proc.stderr
    finally:
        try:
            path.unlink()
        except OSError:
            pass


def parse_altivec_census_total(stderr_text: str) -> int:
    hits = re.findall(r"\[ALTIVEC-CENSUS\][^\n]*altivec_total=(\d+)", stderr_text)
    return int(hits[-1]) if hits else -1


def main() -> int:
    ap = argparse.ArgumentParser(description="AltiVec 128-bit shift (vsl/vsr/vslo/vsro) parity & codegen test")
    ap.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    args = ap.parse_args()

    if not args.binary.exists():
        print(f"ERROR: binary not found: {args.binary}", file=sys.stderr)
        return 2

    vectors = build_vectors()

    # Reference: interpreter
    interp_dumps, _ = run_batch(args.binary, vectors, {"NS_USE_JIT": "0"})

    # Arm 1: JIT default (NS_JIT_ALTIVEC_SHIFT_128=1, VR RA on) + fallback census
    jit_on, stderr_on = run_batch(
        args.binary, vectors,
        {"NS_TEST_JIT": "1", "NS_ALTIVEC_FALLBACK_CENSUS": "1"},
    )
    # Arm 2: JIT with NS_JIT_VR_RA=0 (v0/v1 scratch aliasing check!)
    jit_nora, stderr_nora = run_batch(
        args.binary, vectors,
        {"NS_TEST_JIT": "1", "NS_JIT_VR_RA": "0", "NS_ALTIVEC_FALLBACK_CENSUS": "1"},
    )
    # Arm 3: Exact rollback NS_JIT_ALTIVEC_SHIFT_128=0 (must route to interpreter bridge!)
    jit_off, stderr_off = run_batch(
        args.binary, vectors,
        {"NS_TEST_JIT": "1", "NS_JIT_ALTIVEC_SHIFT_128": "0", "NS_ALTIVEC_FALLBACK_CENSUS": "1"},
    )

    mismatches = 0
    for arm_name, dumps in (("jit-default", jit_on), ("jit-vr-ra-0", jit_nora), ("jit-rollback-0", jit_off)):
        for name, _ in vectors:
            if dumps[name] != interp_dumps[name]:
                print(f"FAIL [{arm_name}] {name}:\n  interp: {interp_dumps[name]}\n  actual: {dumps[name]}", file=sys.stderr)
                mismatches += 1
                if mismatches >= 10:
                    return 1

    if mismatches:
        return 1

    # Verify fallback census: 0 fallbacks when enabled, nonzero when rolled back!
    fb_on = parse_altivec_census_total(stderr_on)
    fb_nora = parse_altivec_census_total(stderr_nora)
    fb_off = parse_altivec_census_total(stderr_off)
    if fb_on != 0 or fb_nora != 0:
        print(f"FAIL: expected 0 AltiVec fallbacks when enabled, got default={fb_on} vr_ra_0={fb_nora}", file=sys.stderr)
        return 1
    if fb_off <= 0:
        print(f"FAIL: expected nonzero AltiVec fallbacks under rollback NS_JIT_ALTIVEC_SHIFT_128=0, got {fb_off}", file=sys.stderr)
        return 1

    # Verify [JIT-VSHIFT128] receipt present on both arms
    if "[JIT-VSHIFT128] enabled=1" not in stderr_on or "[JIT-VSHIFT128] enabled=0" not in stderr_off:
        print("FAIL: missing expected [JIT-VSHIFT128] enabled=1/0 receipts", file=sys.stderr)
        return 1

    # Verify jit_self_loop_scan_op actually persisted the 4-op bdnz self-loop when enabled
    # and refused it under rollback NS_JIT_ALTIVEC_SHIFT_128=0.
    sl_on = re.search(r"\[JIT-SELF-LOOP\] REPORT[^\n]*blocks=(\d+)", stderr_on)
    sl_off = re.search(r"\[JIT-SELF-LOOP\] REPORT[^\n]*blocks=(\d+)", stderr_off)
    sl_on_n = int(sl_on.group(1)) if sl_on else -1
    sl_off_n = int(sl_off.group(1)) if sl_off else -1
    if sl_on_n < 1 or sl_off_n != 0:
        print(f"FAIL: self-loop persistence mismatch: on={sl_on_n} (want >=1), rollback={sl_off_n} (want 0)", file=sys.stderr)
        return 1

    print(
        f"ALTIVEC-SHIFT128 PASS: vectors={len(vectors)} (0..127 full bit sweep, non-uniform vB, "
        f"all aliases, self-loop blocks={sl_on_n} vs rollback={sl_off_n}, CR0 preserve) vr_ra=1/0 parity=exact "
        f"fallbacks(on={fb_on}, vr_ra_0={fb_nora}, rollback={fb_off})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
