#!/usr/bin/env python3
"""FFT butterfly vector-loop benchmark & parity check (`lvx lvx vmaddfp vnmsubfp vperm stvx`).

Credits: inspired by Ptolemy (`dadanobel/ptolemy`, GPL-2.0 reference)
`tests/vmx-chain-jit.c`: runs a radix-2 complex FFT butterfly vector kernel
with and without the unified VR register cache (`NS_JIT_VR_RA=1` vs `0`) AND
with an in-block `mtvscr` VSCR[NJ] toggle, verifying bit-exact parity against
the interpreter (`NS_USE_JIT=0`) and reporting ns/iteration, host
`instructions retired`, and compiled/chained JIT block counts.
"""

import argparse
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"

N_VECS = 128  # 128 16B vectors = 256 complex float pairs per pass


def lis(rd, simm16):
    return (15 << 26) | (rd << 21) | (simm16 & 0xFFFF)


def ori(ra, rs, uimm16):
    return (24 << 26) | (rs << 21) | (ra << 16) | (uimm16 & 0xFFFF)


def li(rd, simm16):
    return (14 << 26) | (rd << 21) | (simm16 & 0xFFFF)


def addi(rd, ra, simm16):
    return (14 << 26) | (rd << 21) | (ra << 16) | (simm16 & 0xFFFF)


def addic_dot(rd, ra, simm16):
    return (13 << 26) | (rd << 21) | (ra << 16) | (simm16 & 0xFFFF)


def stw(rs, d, ra):
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def lwz(rd, d, ra):
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def lwzx(rd, ra, rb):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (23 << 1)


def add(rd, ra, rb):
    return (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266 << 1)


def xor(ra, rs, rb):
    return (31 << 26) | (rs << 21) | (ra << 16) | (rb << 11) | (316 << 1)


def rotlwi(ra, rs, sh):
    return (21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (0 << 6) | (31 << 1)


def mtctr(rs):
    return (31 << 26) | (rs << 21) | (9 << 16) | (467 << 1)


def bdnz(rel_words):
    return (16 << 26) | (16 << 21) | ((rel_words * 4) & 0xFFFC)


def bne(rel_words):
    return (16 << 26) | (4 << 21) | (2 << 16) | ((rel_words * 4) & 0xFFFC)


def enc_vx(vd, va, vb, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def enc_x31(vd, ra, rb, xo):
    return (31 << 26) | (vd << 21) | (ra << 16) | (rb << 11) | (xo << 1)


def vxor(vd, va, vb):
    return enc_vx(vd, va, vb, 1220)


def vaddfp(vd, va, vb):
    return enc_vx(vd, va, vb, 10)


def vperm(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 43)


def vmaddfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 46)


def vnmsubfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 47)


def lvx(vd, ra, rb):
    return enc_x31(vd, ra, rb, 103)


def stvx(vs, ra, rb):
    return enc_x31(vs, ra, rb, 231)


def mtvscr(vb):
    return (4 << 26) | (vb << 11) | 1604


def mfvscr(vd):
    return (4 << 26) | (vd << 21) | 1540


def load_const32(words, rd, val):
    words.append(lis(rd, (val >> 16) & 0xFFFF))
    if val & 0xFFFF:
        words.append(ori(rd, rd, val & 0xFFFF))


def store_vec4(words, base_reg, disp, scratch_reg, w0, w1, w2, w3):
    for i, w in enumerate((w0, w1, w2, w3)):
        load_const32(words, scratch_reg, w)
        words.append(stw(scratch_reg, disp + i * 4, base_reg))


def build_fft_program(passes, nj_toggle=False):
    """Build PPC machine-word vector for an N_VECS-wide radix-2 FFT butterfly loop."""
    words = []
    # r4 = DATA_A (0x10100000), r5 = DATA_B (0x10102000), r7 = CONSTS (0x10104000)
    load_const32(words, 4, 0x10100000)
    load_const32(words, 5, 0x10102000)
    load_const32(words, 7, 0x10104000)

    # Constants at r7:
    # +0x00: perm_swap = [0x04050607, 0x00010203, 0x0c0d0e0f, 0x08090a0b] -> v10
    # +0x10: wr        = 0.5 * cos(pi/4) = 0.35355338f (0x3eb504f3)         -> v11
    # +0x20: wi_alt    = [+0.35355338f, -0.35355338f, +..., -...]           -> v12
    # +0x30: half      = 0.5f (0x3f000000)                                  -> v14
    # +0x40: one       = 1.0f (0x3f800000)                                  -> v15
    # +0x50: nj_mask   = [0, 0, 0, 0x00010000]                              -> v17
    # +0x60: init_a    = [1.25f, -0.5f, 0.75f, 0.25f]                       -> v20
    # +0x70: init_b    = [-0.875f, 0.625f, -0.375f, 1.125f]                 -> v21
    # +0x80: init_step = [0.001f, -0.001f, 0.002f, -0.002f]                 -> v22
    store_vec4(words, 7, 0x00, 3, 0x04050607, 0x00010203, 0x0c0d0e0f, 0x08090a0b)
    store_vec4(words, 7, 0x10, 3, 0x3eb504f3, 0x3eb504f3, 0x3eb504f3, 0x3eb504f3)
    store_vec4(words, 7, 0x20, 3, 0x3eb504f3, 0xbeb504f3, 0x3eb504f3, 0xbeb504f3)
    store_vec4(words, 7, 0x30, 3, 0x3f000000, 0x3f000000, 0x3f000000, 0x3f000000)
    store_vec4(words, 7, 0x40, 3, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000)
    store_vec4(words, 7, 0x50, 3, 0x00000000, 0x00000000, 0x00000000, 0x00010000)
    store_vec4(words, 7, 0x60, 3, 0x3fa00000, 0xbf000000, 0x3f400000, 0x3e800000)
    store_vec4(words, 7, 0x70, 3, 0xbf600000, 0x3f200000, 0xbec00000, 0x3f900000)
    store_vec4(words, 7, 0x80, 3, 0x3a83126f, 0xba83126f, 0x3b03126f, 0xbb03126f)

    # Load constants into VRs
    for reg, disp in ((10, 0x00), (11, 0x10), (12, 0x20), (14, 0x30),
                      (15, 0x40), (17, 0x50), (20, 0x60), (21, 0x70), (22, 0x80)):
        words.append(li(6, disp))
        words.append(lvx(reg, 7, 6))
    words.append(vxor(13, 13, 13))   # v13 = 0.0
    words.append(vxor(16, 16, 16))   # v16 = 0 (starting VSCR)
    words.append(mtvscr(16))

    # Initialize DATA_A and DATA_B (N_VECS vectors each)
    words.append(li(6, 0))
    words.append(li(8, N_VECS))
    words.append(mtctr(8))
    init_loop = len(words)
    words.append(stvx(20, 4, 6))
    words.append(stvx(21, 5, 6))
    words.append(vaddfp(20, 20, 22))
    words.append(vaddfp(21, 21, 22))
    words.append(addi(6, 6, 16))
    words.append(bdnz(init_loop - len(words)))

    # Outer pass loop: r9 = passes
    load_const32(words, 9, passes)
    outer_loop = len(words)
    words.append(li(6, 0))
    words.append(li(8, N_VECS))
    words.append(mtctr(8))

    # Inner radix-2 FFT butterfly vector loop:
    # A' = 0.5*A + W*B,  B' = 0.5*A - W*B
    inner_loop = len(words)
    words.append(lvx(1, 4, 6))            # a = A[i]
    words.append(lvx(2, 5, 6))            # b = B[i]
    words.append(vperm(3, 2, 2, 10))      # b_swap = [bi0, br0, bi1, br1]
    words.append(vmaddfp(4, 2, 11, 13))   # t0 = b * wr + 0
    words.append(vnmsubfp(5, 3, 12, 4))   # wb = t0 - b_swap * wi_alt
    words.append(vmaddfp(6, 1, 14, 5))    # a_out = 0.5*a + wb
    words.append(vmaddfp(8, 1, 14, 13))   # a_half = 0.5*a
    words.append(vnmsubfp(7, 5, 15, 8))   # b_out = a_half - wb*1.0
    if nj_toggle:
        words.append(vxor(16, 16, 17))    # flip VSCR.NJ bit 16
        words.append(mtvscr(16))
    words.append(stvx(6, 4, 6))
    words.append(stvx(7, 5, 6))
    words.append(addi(6, 6, 16))
    words.append(bdnz(inner_loop - len(words)))

    words.append(addic_dot(9, 9, -1))
    words.append(bne(outer_loop - len(words)))

    # Rolling checksum over DATA_A and DATA_B (N_VECS * 4 * 2 words) into r10
    words.append(li(10, 0))
    words.append(li(6, 0))
    words.append(li(8, N_VECS * 4))
    words.append(mtctr(8))
    csum_loop = len(words)
    words.append(lwzx(11, 4, 6))
    words.append(lwzx(12, 5, 6))
    words.append(xor(10, 10, 11))
    words.append(rotlwi(10, 10, 7))
    words.append(add(10, 10, 12))
    words.append(addi(6, 6, 4))
    words.append(bdnz(csum_loop - len(words)))

    # Sample output words from A[0] and B[0] plus final VSCR in v18
    words.append(lwz(11, 0, 4))
    words.append(lwz(12, 4, 4))
    words.append(lwz(13, 0, 5))
    words.append(lwz(14, 4, 5))
    words.append(mfvscr(18))
    return words


def run_once(binary, prefs, home, words, *, route="jit", extra_env=None, measure_time=False):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route == "interp":
        env["NS_M18_GUEST_VM_OFF"] = "1"
    else:
        env["NS_TEST_JIT"] = "1"
    if extra_env:
        env.update(extra_env)

    cmd = [str(binary), "--config", str(prefs)]
    if measure_time:
        cmd = ["/usr/bin/time", "-l", *cmd]

    t0 = time.perf_counter_ns()
    proc = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=120)
    wall_ns = time.perf_counter_ns() - t0
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    if route != "interp" and "reached_sentinel=1" not in log:
        raise RuntimeError(f"JIT run fell back or hit guard (reached_sentinel!=1):\n{log}")
    return log, wall_ns


def parse_regdump(log):
    m = re.search(r"REGDUMP: (.*)", log)
    assert m, log
    fields = {}
    for tok in m.group(1).split():
        k, v = tok.split("=", 1)
        fields[k] = v
    return fields


def parse_ri_instructions(log):
    m = re.search(r"^\s*(\d+)\s+instructions retired\b", log, re.MULTILINE)
    return int(m.group(1)) if m else None


def parse_block_stats(log):
    compiled = None
    m = re.search(r"\[JIT-EXIT-CENSUS\] blocks compiled=(\d+) pool=\d+ cache_used=(\d+) peak=\d+ flushes=(\d+)", log)
    if m:
        compiled = int(m.group(1))
    m_exec = re.search(r"NS_TEST_JIT: native blocks executed=(\d+) reached_sentinel=(\d+)", log)
    dispatched = int(m_exec.group(1)) if m_exec else None
    m_chain = re.search(r"\[JIT-CHAIN\] recorded=(\d+) .* patched=(\d+)", log)
    recorded = int(m_chain.group(1)) if m_chain else None
    patched = int(m_chain.group(2)) if m_chain else None
    m_exits = re.search(r"\[JIT-EXIT-CENSUS\] summary interp_exits=(\d+)", log)
    exits = int(m_exits.group(1)) if m_exits else None
    m_deopt = re.search(r"\[JIT-VFP-SPEC\] nj1_deopts=(\d+)", log)
    nj1_deopts = int(m_deopt.group(1)) if m_deopt else 0
    return {
        "compiled_blocks": compiled,
        "dispatched_blocks": dispatched,
        "chain_recorded": recorded,
        "chain_patched": patched,
        "interp_exits": exits,
        "nj1_deopts": nj1_deopts,
    }


def check_parity(r_interp, r_jit, label):
    keys = ["CR", "GPR10", "GPR11", "GPR12", "GPR13", "GPR14",
            *[f"VR{i}" for i in range(19)]]
    for k in keys:
        if r_interp[k] != r_jit[k]:
            raise AssertionError(
                f"{label} parity mismatch {k}: interp={r_interp[k]} jit={r_jit[k]}"
            )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    parser.add_argument("--passes", type=int, default=16384,
                        help="outer passes for steady runs (iterations = passes * 128)")
    parser.add_argument("--nj-passes", type=int, default=768,
                        help="outer passes for in-block mtvscr NJ toggle (<100k harness dispatches)")
    parser.add_argument("--trials", type=int, default=3,
                        help="timed runs per benchmark mode")
    parser.add_argument("--verify-only", action="store_true",
                        help="run fast differential parity checks without timed benchmark")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    with tempfile.TemporaryDirectory() as home:
        prefs = Path(home) / "prefs"
        prefs.write_text(PREFS.read_text(), encoding="utf-8")

        # 1. Bit-exact parity against interpreter (passes=4 -> 512 butterflies)
        for nj_toggle in (False, True):
            tag = "nj_toggle" if nj_toggle else "steady"
            w_parity = build_fft_program(4, nj_toggle=nj_toggle)
            log_i, _ = run_once(binary, prefs, home, w_parity, route="interp")
            reg_i = parse_regdump(log_i)
            for vr_ra in ("1", "0"):
                log_j, _ = run_once(
                    binary, prefs, home, w_parity, route="jit",
                    extra_env={"NS_JIT_VR_RA": vr_ra},
                )
                reg_j = parse_regdump(log_j)
                check_parity(reg_i, reg_j, f"{tag}-vr_ra={vr_ra}")
        print("PASS: bit-exact parity (interp vs jit VR_RA=1/0, steady + in-block mtvscr NJ toggle)")

        if args.verify_only:
            return

        # 2. Timed + hardware retired-instruction benchmark
        noop_words = [li(3, 0)]
        base_walls = []
        base_ris = []
        for _ in range(args.trials):
            log_b, wall_b = run_once(
                binary, prefs, home, noop_words, route="jit",
                extra_env={"NS_JIT_VR_RA": "1"}, measure_time=True,
            )
            base_walls.append(wall_b)
            ri_b = parse_ri_instructions(log_b)
            if ri_b is not None:
                base_ris.append(ri_b)
        base_wall_med = statistics.median(base_walls)
        base_ri_med = statistics.median(base_ris) if base_ris else 0

        configs = [
            ("vr_ra=1 (steady)", args.passes, False, {"NS_JIT_VR_RA": "1"}),
            ("vr_ra=0 (no cache)", args.passes, False, {"NS_JIT_VR_RA": "0"}),
            ("vr_ra=1 + mtvscr NJ toggle", args.nj_passes, True, {"NS_JIT_VR_RA": "1"}),
        ]

        print(f"\n[FFT-BENCH] trials={args.trials} baseline_wall_ms={base_wall_med/1e6:.2f} "
              f"baseline_ri={int(base_ri_med)}")
        for name, passes, nj_toggle, extra_env in configs:
            total_iters = passes * N_VECS
            w_bench = build_fft_program(passes, nj_toggle=nj_toggle)
            walls = []
            ris = []
            for _ in range(args.trials):
                log, wall_ns = run_once(
                    binary, prefs, home, w_bench, route="jit",
                    extra_env=extra_env, measure_time=True,
                )
                walls.append(wall_ns)
                ri = parse_ri_instructions(log)
                if ri is not None:
                    ris.append(ri)

            med_wall = statistics.median(walls)
            net_wall = max(1.0, med_wall - base_wall_med)
            ns_per_iter_raw = med_wall / total_iters
            ns_per_iter_net = net_wall / total_iters
            med_ri = statistics.median(ris) if ris else None
            net_ri = max(0.0, med_ri - base_ri_med) if med_ri is not None else None
            ri_per_iter = (net_ri / total_iters) if net_ri is not None else None

            # Diagnostic run with NS_JIT_EXIT_CENSUS=1 for exact compiled/dispatched block counts
            diag_env = dict(extra_env)
            diag_env["NS_JIT_EXIT_CENSUS"] = "1"
            log_d, _ = run_once(
                binary, prefs, home, w_bench, route="jit",
                extra_env=diag_env, measure_time=False,
            )
            stats = parse_block_stats(log_d)
            ri_str = f"{med_ri:.0f} (net/iter={ri_per_iter:.1f})" if med_ri is not None else "n/a"
            print(
                f"  {name:<28} iters={total_iters:<7d} "
                f"wall_ms={med_wall/1e6:7.2f} net_ms={net_wall/1e6:7.2f} "
                f"ns/iter={ns_per_iter_net:6.2f} (raw={ns_per_iter_raw:6.2f}) "
                f"ri={ri_str} "
                f"compiled={stats['compiled_blocks']} dispatches={stats['dispatched_blocks']} "
                f"chain={stats['chain_recorded']}/{stats['chain_patched']} "
                f"exits={stats['interp_exits']} nj1_deopts={stats['nj1_deopts']}"
            )


if __name__ == "__main__":
    main()
