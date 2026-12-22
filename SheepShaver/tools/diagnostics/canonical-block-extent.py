#!/usr/bin/env python3
"""canonical-block-extent.py -- STATIC estimate of canonical-lane block length.

WHY THIS EXISTS (#1166)
-----------------------
After the VM shadow publishes, every non-arena PC runs in the canonical
instruction lane.  That lane emits ONE block per dispatch and the block stops
early: `canonical_successor_is_safe()` in ppc-jit.cpp admits only register-only
ALU/CR forms, so any load, store, branch or FP word ends the block.  Measured
dynamically the lane retires 1.39-1.41 instructions per dispatch, and that ratio
is UNCHANGED by NS_IJIT_CACHE (it is the cache's own block-shape control).  Block
length is therefore an untouched lever, and this tool sizes it WITHOUT a boot.

WHAT IT COMPUTES
----------------
Over a big-endian PPC code image, the mean run length under two rules:

  A  the whitelist exactly as `canonical_successor_is_safe()` spells it today;
  B  the same whitelist plus the seven scalar forms that
     `canonical_scalar_shape()` already emits inline
     (lwz/stw/lbz/stb/lhz/lha/sth), i.e. the #1166 R1 proposal where the two
     FAST arms of `emit_canonical_scalar_terminator()` join a continuation
     instead of taking the epilogue.

The transferable quantity is the RATIO B/A, not either absolute.

WHAT IT CANNOT DO -- read this before quoting a number
------------------------------------------------------
  * It is STATIC.  It weights every word in the image equally; the lane's real
    cost is weighted by the DYNAMIC mix, which is branch-heavy and loop-heavy and
    measured lower (1.40 vs this tool's ~2.1 on the Trampoline).  A static ratio
    is a plausibility argument for building the instrument, never a result.
  * It assumes every word is an instruction.  Data words embedded in the text
    segment are decoded as opcodes and will usually score as terminators, which
    biases BOTH rules DOWN and the ratio in an unknown direction.
  * It enters a block at EVERY word, because canonical blocks are EA-keyed and
    the dispatcher can enter anywhere.  Real entries are not uniform.
  * It says nothing about whether the join is SOUND.  That is a source argument
    (docs/newworld-boot/I1166-LANE-DEMOTION-COST.md sec 4) plus a differential
    boot, not a static count.

Usage:
    canonical-block-extent.py <image> [--offset 0x100] [--size 0x10260]
    canonical-block-extent.py --self-test
"""
import argparse
import struct
import sys
from collections import Counter

# --- Mirror of canonical_successor_is_safe(), ppc-jit.cpp (read 2026-09-04). ---
SAFE_PRIMARY = {7, 8, 10, 11, 12, 13, 14, 15, 20, 21, 23, 24, 25, 26, 27, 28, 29}
SAFE_19 = {0, 33, 129, 193, 225, 257, 289, 417, 449}
SAFE_31 = {0, 8, 10, 11, 19, 24, 26, 28, 32, 40, 60, 75, 104, 124, 136, 138,
           144, 200, 202, 232, 234, 235, 266, 284, 316, 412, 444, 476, 512,
           536, 792, 824, 922, 954}
# --- Mirror of canonical_scalar_shape(): the seven terminating scalar forms. ---
SCALAR = {32, 36, 34, 38, 40, 42, 44}

MAX_BLOCK_INSNS = 512  # PPC_JIT_AARCH64_MAX_BLOCK_INSNS


def successor_is_safe(op):
    opc = op >> 26
    if opc in SAFE_PRIMARY:
        return True
    if opc == 19:
        return ((op >> 1) & 0x3ff) in SAFE_19
    if opc == 31:
        xo = (op >> 1) & 0x3ff
        if xo in (339, 467):                      # mfspr / mtspr
            spr = ((op >> 16) & 0x1f) | ((op >> 6) & 0x3e0)
            return spr in (8, 9)                  # LR, CTR only
        return xo in SAFE_31
    return False


def run_lengths(words, extend_scalar):
    """Block length under the compile loop in ppc_jit_aarch64_compile_canonical():
    admit words while the PREVIOUS word is extendable, then one terminator."""
    n = len(words)
    hist = Counter()
    for i in range(n):
        length = 1
        j = i
        while j + 1 < n and length < MAX_BLOCK_INSNS:
            op = words[j]
            if not (successor_is_safe(op) or
                    (extend_scalar and (op >> 26) in SCALAR)):
                break
            j += 1
            length += 1
        hist[length] += 1
    return hist


def mean(hist):
    total = sum(hist.values())
    return (sum(k * v for k, v in hist.items()) / total if total else 0.0), total


def self_test():
    # addi/addi/addi is a run of 3+1; a lone branch is a block of 1.
    addi = 0x38000000
    b = 0x48000004
    lwz = 0x80000000
    stw = 0x90000000
    assert successor_is_safe(addi) and not successor_is_safe(b)
    assert not successor_is_safe(lwz) and (lwz >> 26) in SCALAR
    assert not successor_is_safe(stw) and (stw >> 26) in SCALAR
    # mfspr LR is safe; mfspr SDR1 is not.
    assert successor_is_safe(0x7C0802A6)          # mflr r0
    assert not successor_is_safe(0x7C1902A6)      # mfspr r0,SDR1
    ha, _ = mean(run_lengths([addi, addi, addi, b], False))
    hb, _ = mean(run_lengths([addi, lwz, addi, b], True))
    assert abs(ha - 2.5) < 1e-9, ha               # 4,3,2,1 -> 2.5
    assert abs(hb - 2.5) < 1e-9, hb               # scalar no longer terminates
    hc, _ = mean(run_lengths([addi, lwz, addi, b], False))
    assert hc < hb, (hc, hb)                      # rule B is never shorter
    print("canonical-block-extent self-test: PASS (7 checks)")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", nargs="?")
    ap.add_argument("--offset", default="0")
    ap.add_argument("--size", default="0")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        self_test()
        return 0
    if not args.image:
        ap.error("an image is required (or --self-test)")

    raw = open(args.image, "rb").read()
    off = int(args.offset, 0)
    size = int(args.size, 0) or (len(raw) - off)
    blob = raw[off:off + size]
    words = [struct.unpack(">I", blob[i:i + 4])[0]
             for i in range(0, len(blob) - 3, 4)]

    # Print the denominator BEFORE any verdict.
    print("image      : %s" % args.image)
    print("range      : off=%#x size=%#x -> %d words decoded" %
          (off, size, len(words)))
    hist_a = run_lengths(words, False)
    hist_b = run_lengths(words, True)
    mean_a, _ = mean(hist_a)
    mean_b, _ = mean(hist_b)
    print("A  current whitelist            mean insns/block = %.3f" % mean_a)
    print("B  + seven scalar forms joined  mean insns/block = %.3f  (%.2fx)" %
          (mean_b, mean_b / mean_a if mean_a else 0.0))
    term = Counter(op >> 26 for op in words if not successor_is_safe(op))
    scalar_terms = sum(v for k, v in term.items() if k in SCALAR)
    total_terms = sum(term.values()) or 1
    print("terminators: %d; of those the seven scalar forms are %d (%.1f%%)" %
          (total_terms, scalar_terms, 100.0 * scalar_terms / total_terms))
    print("top terminating primary opcodes: %s" % (term.most_common(8),))
    print("NOTE: STATIC, uniform-entry, every word decoded as an instruction. "
          "The ratio is the transferable quantity; the absolutes are not the "
          "lane's measured 1.40 insns/dispatch.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
