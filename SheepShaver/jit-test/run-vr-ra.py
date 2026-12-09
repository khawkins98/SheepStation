#!/usr/bin/env python3
"""Verify intra-block AltiVec VR register allocation (V24..V31), eviction, coherence, rollback, and Q-mem traffic drop."""

import argparse
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "src/Unix/SheepShaver"
CHECKS = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))

START = 0x10004000


def enc_vx(vd, va, vb, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def enc_x31(vd, ra, rb, xo):
    return (31 << 26) | (vd << 21) | (ra << 16) | (rb << 11) | (xo << 1)


def vspltisw(vd, simm5):
    return enc_vx(vd, simm5 & 0x1F, 0, 908)


def vadduwm(vd, va, vb):
    return enc_vx(vd, va, vb, 128)


def vsubuwm(vd, va, vb):
    return enc_vx(vd, va, vb, 1152)


def vxor(vd, va, vb):
    return enc_vx(vd, va, vb, 1220)


def vaddfp(vd, va, vb):
    return enc_vx(vd, va, vb, 10)


def vmaddfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 46)


def vnmsubfp(vd, va, vb, vc):
    return enc_va(vd, va, vb, vc, 47)


def vcmpgtfp(vd, va, vb, rc=0):
    return enc_vx(vd, va, vb, 710 | (rc << 10))


def vcfsx(vd, uimm, vb):
    return enc_vx(vd, uimm & 0x1F, vb, 842)


def lvx(vd, ra, rb):
    return enc_x31(vd, ra, rb, 103)


def stvx(vs, ra, rb):
    return enc_x31(vs, ra, rb, 231)


def lvewx(vd, ra, rb):
    return enc_x31(vd, ra, rb, 71)


def stvewx(vs, ra, rb):
    return enc_x31(vs, ra, rb, 199)


def run_prog(binary, prefs, home, words, *, route="jit", extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX=" ".join(f"{w:08x}" for w in words),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env["NS_TEST_JIT"] = "1"
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                          capture_output=True, text=True, timeout=30)
    log = proc.stdout + proc.stderr
    if proc.returncode != 0 or "REGDUMP:" not in log:
        raise RuntimeError(f"run failed route={route} rc={proc.returncode}\n{log}")
    return log


def parse_regdump(log):
    m = re.search(r"REGDUMP: (.*)", log)
    assert m, log
    fields = {}
    for tok in m.group(1).split():
        k, v = tok.split("=", 1)
        fields[k] = v
    return fields


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    # Single basic block exercising:
    # - 12 live VRs (>8 VR RA slots -> LRU eviction of dirty VRs + reload)
    # - Aliasing (vD == vA, vD == vB, vD == vC)
    # - FP AltiVec chain (vcfsx, vaddfp, vmaddfp, vnmsubfp) + CR6 record (vcmpgtfp.)
    # - stvx / lvx / stvewx / lvewx coherence against cached & dirty VRs
    # - Interleaved scalar GPR + lazy CR0
    words = [
        0x38610100,                     # addi r3, r1, 0x100 (aligned buf A)
        0x38810110,                     # addi r4, r1, 0x110 (aligned buf B)
        0x38A00004,                     # li   r5, 4 (word offset 4)
        0x38C00000,                     # li   r6, 0
        0x7CE52A15,                     # add. r7, r5, r5 (lazy CR0 = GT)
        # Populate 12 VRs (v1..v12) so slots 0..7 fill and evict dirty v1..v4
        *[vspltisw(v, v - 6) for v in range(1, 13)],
        # Repeated ALU reuse on cached VRs + aliasing
        vadduwm(1, 1, 2),
        vadduwm(2, 2, 3),
        vadduwm(1, 1, 1),               # vD == vA == vB alias
        vsubuwm(3, 1, 2),
        vxor(4, 3, 12),
        # FP chain with heavy reuse (all in register when VR RA enabled)
        vcfsx(5, 0, 1),
        vcfsx(6, 0, 2),
        vcfsx(7, 0, 3),
        vaddfp(8, 5, 6),
        vmaddfp(8, 8, 7, 5),            # vD == vA alias
        vnmsubfp(9, 8, 6, 7),
        vaddfp(10, 9, 8),
        vmaddfp(11, 10, 5, 9),
        # CR6 record on dirty cached VR (must flush v12 before word reduction)
        vcmpgtfp(12, 11, 5, rc=1),
        # stvx from dirty cached v11 -> buf A, then lvx into cached dirty v1 (must invalidate v1!)
        stvx(11, 0, 3),
        lvx(1, 0, 3),
        # Modify v1 via ALU, store one word via stvewx -> buf B + 4, load via lvewx into dirty v2
        vadduwm(1, 1, 4),
        stvx(9, 0, 4),
        stvewx(1, 5, 4),
        lvewx(2, 5, 4),
        # Final fold across all VRs so every eviction/reload/coherence bug surfaces in VR0..VR12
        vadduwm(0, 1, 2),
        vxor(0, 0, 12),
        vadduwm(0, 0, 8),
        vadduwm(0, 0, 11),
    ]

    with tempfile.TemporaryDirectory(prefix="ss-vr-ra-") as d:
        prefs = Path(d) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home = Path(d) / "home"
        home.mkdir()

        interp_log = run_prog(binary, prefs, home, words, route="interp")
        on_log = run_prog(binary, prefs, home, words, route="jit",
                          extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "1"})
        off_log = run_prog(binary, prefs, home, words, route="jit",
                           extra_env={"NS_JIT_DUMP_ARM64": f"{START:08x}", "NS_JIT_VR_RA": "0"})

        assert "[JIT-VR-RA] enabled=1 regs=v24..v31" in on_log, on_log
        assert "[JIT-VR-RA] enabled=0 regs=v24..v31" in off_log, off_log

        r_interp = parse_regdump(interp_log)
        r_on = parse_regdump(on_log)
        r_off = parse_regdump(off_log)

        for k in ("CR", *[f"GPR{i}" for i in range(32)], *[f"VR{i}" for i in range(32)]):
            if not (r_interp[k] == r_on[k] == r_off[k]):
                raise AssertionError(
                    f"mismatch {k}: interp={r_interp[k]} on={r_on[k]} off={r_off[k]}"
                )

        # Count raw LDR Q / STR Q instructions in the dumped ARM64 code ([RSTATE, #PPCR_VR])
        def count_q_mem(log):
            hex_words = []
            in_dump = False
            for line in log.splitlines():
                if line.startswith("[JIT-DUMP-ARM64]"):
                    in_dump = True
                    continue
                if in_dump:
                    m = re.match(r"\s+\+[0-9a-f]+:\s+(.*)", line)
                    if not m:
                        break
                    hex_words.extend(int(w, 16) for w in m.group(1).split())
            loads = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0x3DC00280)   # LDR Qt, [x20, #imm]
            stores = sum(1 for w in hex_words if (w & 0xFFC003E0) == 0x3D800280)  # STR Qt, [x20, #imm]
            return loads, stores

        on_ld, on_st = count_q_mem(on_log)
        off_ld, off_st = count_q_mem(off_log)
        if not (on_ld < off_ld and on_st < off_st):
            raise AssertionError(
                f"VR RA did not reduce Q-mem ops: on=({on_ld} ld, {on_st} st) off=({off_ld} ld, {off_st} st)"
            )
        print(f"VR-RA PASS: parity=exact Q-loads {off_ld}->{on_ld} Q-stores {off_st}->{on_st}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
