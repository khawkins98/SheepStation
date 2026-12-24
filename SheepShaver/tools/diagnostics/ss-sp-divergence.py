#!/usr/bin/env python3
# ss-sp-divergence.py  (#269 SP-tooling) — 68k stack-pointer FIRST-DIVERGENCE diff.
#
# The round-2 advisory panel's core method fix: "no theory until you name the
# first divergent tuple (68k PC, A7, bytes written)." This tool operationalizes
# the (68k PC, A7) half: it consumes a HEAVY 68k-A7 trace and a QEMU 9.0.1-oracle
# 68k-A7 trace, aligns them on the 68k instruction stream, and prints the FIRST
# point where the two boots' stack trajectories diverge — an A7 mismatch at a
# common 68k PC, or a 68k-PC fork that does not re-converge.
#
# INPUTS (both are "<...> <68k_pc> <A7> <...>" streams; the parser auto-detects):
#   HEAVY:  ss-slot-boot.sh --profile heavy-baseline --setenv NS_DR_A7_TRACE=/path
#             header "# ns-dr-a7-trace v1 ..."   cols: seq 68k_pc a7
#   QEMU :   NS_R24_A7=1 NS_R24_STREAM=/path  (tools/qemu-r24-plugin.c)
#             header "# ns-r24-trajectory v1 ... a7=1"  cols: index block_pc r24 a7 rep
#
# A7 REGISTER: 68k A7 = PPC gpr(1) on BOTH sides (same 9.0.1 ROM 68LC040 emulator;
# DISASM-CONFIRMED #269 — reset cont. 0x6806e9b4 `lwz r1,0(r24)`. The codebase's
# "A7=gpr[23]" comments are a myth; r23 is cleared to 0).
#
# ADDRESS NORMALIZATION: the two emulators load the SAME ROM at DIFFERENT bases
# (ours 0x50000000, QEMU mac99 0xffc00000). ROM-band 68k PCs are rebased to the
# canonical 0x50000000 base; RAM PCs (guest 0x00xxxxxx/0x10xxxxxx) are identical
# on both sides and left untouched.
#
# INTERRUPT ASYNCHRONY: HEAVY injects synthetic EXT interrupts the QEMU oracle
# does not, adding short 68k excursions (exception vector -> handler -> rte). The
# aligner tolerates these: on a PC mismatch it scans ahead a bounded window on
# either side for a re-sync (an excursion that returns to the common PC), and
# labels the skipped run "injected-EXT/excursion". Only a mismatch that does NOT
# re-sync within the window is reported as a true fork.
#
# USAGE:
#   tools/ss-sp-divergence.py HEAVY_TRACE QEMU_TRACE [--anchor 0xPC]
#       [--window N] [--context K] [--ignore-a7]
#   --anchor   shared 68k PC to align both streams on (default 0x5000002a reset)
#   --window   max excursion length to tolerate before declaring a fork (default 64)
#   --context  records of context to print on each side (default 8)
#   --ignore-a7  report only PC forks, not A7 mismatches (PC-only mode)
#
# Exit: 0 = no divergence found (streams agree over their overlap);
#       2 = divergence found (tuple printed);  1 = usage/parse error.

import argparse
import re
import sys
from collections import Counter

CANONICAL_ROMBASE = 0x50000000
DEFAULT_ANCHOR    = 0x5000002a   # 68k reset entry (rebased), a shared landmark
ROM_SPAN          = 0x01000000   # rebase PCs within [rombase, rombase+16MB)

HEXLINE = re.compile(r'^\s*\d+\s+[0-9a-fA-F]')


def parse_trace(path):
    """Return (records, meta). records = list of (pc:int, a7:int|None).
    Auto-detects the HEAVY a7-trace (seq pc a7) and QEMU trajectory
    (index block_pc r24 [a7] rep) formats by header + column count."""
    recs = []
    fmt = None
    have_a7_hdr = None
    with open(path, 'r', errors='replace') as f:
        for line in f:
            s = line.strip()
            if not s:
                continue
            if s.startswith('#'):
                if 'ns-dr-a7-trace' in s:
                    fmt = 'heavy'
                elif 'ns-r24-trajectory' in s:
                    fmt = 'qemu'
                m = re.search(r'\ba7=(\d)', s)
                if m:
                    have_a7_hdr = (m.group(1) == '1')
                continue
            if not HEXLINE.match(s):
                continue
            tok = s.split()
            if fmt == 'heavy' or (fmt is None and len(tok) == 3):
                # seq 68k_pc a7
                pc = int(tok[1], 16)
                a7 = int(tok[2], 16)
            else:
                # QEMU: index block_pc r24 [a7] rep
                # 4 tokens => no a7 (a7=0/off); 5 tokens => a7 present
                pc = int(tok[2], 16)
                if len(tok) >= 5:
                    a7 = int(tok[3], 16)
                else:
                    a7 = None
            recs.append((pc, a7))
    meta = {'fmt': fmt, 'a7': have_a7_hdr, 'path': path, 'n': len(recs)}
    return recs, meta


def detect_rombase(recs):
    """Dominant 1MB-aligned cluster among high (ROM-band) PCs."""
    if not recs:
        return CANONICAL_ROMBASE
    # ROM PCs are the ones at/above 0x40000000 (ours 0x5..., QEMU 0xffc...);
    # RAM PCs (0x00.../0x10...) must not sway the ROMBase detection.
    hi = [pc for pc, _ in recs if pc >= 0x40000000]
    pool = hi if hi else [pc for pc, _ in recs]
    buckets = Counter((pc & 0xfff00000) for pc in pool)
    return buckets.most_common(1)[0][0]


def rebase(recs, rombase):
    """Rebase ROM-band PCs to the canonical base; leave RAM PCs untouched."""
    if rombase == CANONICAL_ROMBASE:
        return recs
    delta = CANONICAL_ROMBASE - rombase
    out = []
    for pc, a7 in recs:
        if rombase <= pc < rombase + ROM_SPAN:
            pc = (pc + delta) & 0xffffffff
        out.append((pc, a7))
    return out


def find_anchor(recs, anchor):
    for i, (pc, _) in enumerate(recs):
        if pc == anchor:
            return i
    return None


def resync(a, ia, b, ib, window):
    """A PC mismatch at (ia, ib). Try to re-sync to the nearest COMMON future
    68k PC, tolerating (i) a one-sided excursion — HEAVY's injected EXT interrupt
    or a coverage gap — and (ii) a two-sided within-routine branch-granularity
    difference that reconverges a few instructions later. Returns (skip_a, skip_b)
    = how far to advance each side to reach a shared PC (minimizing skip_a+skip_b,
    with at least one > 0), or None if no reconvergence within the window.
    Minimizing the total distance avoids latching onto a coincidental far-ahead
    common PC (e.g. a loop head) and skipping a real divergence."""
    na, nb = len(a), len(b)
    # Precompute the first offset at which each future PC appears on side B.
    b_first = {}
    for k in range(0, window + 1):
        if ib + k < nb:
            b_first.setdefault(b[ib + k][0], k)
    best = None
    for total in range(1, 2 * window + 1):
        lo = max(0, total - window)
        hi = min(total, window)
        for skip_a in range(lo, hi + 1):
            skip_b = total - skip_a
            if skip_b > window:
                continue
            if ia + skip_a >= na:
                continue
            pc_a = a[ia + skip_a][0]
            kb = b_first.get(pc_a)
            if kb is not None and kb == skip_b and (skip_a or skip_b):
                best = (skip_a, skip_b)
                break
        if best is not None:
            break
    return best


def fmt_rec(rec):
    pc, a7 = rec
    return f'{pc:08x} A7={a7:08x}' if a7 is not None else f'{pc:08x} A7=--------'


def main():
    ap = argparse.ArgumentParser(description='68k stack-pointer first-divergence diff (#269)')
    ap.add_argument('heavy', help='HEAVY NS_DR_A7_TRACE file')
    ap.add_argument('qemu', help='QEMU NS_R24_STREAM (NS_R24_A7=1) file')
    ap.add_argument('--anchor', type=lambda s: int(s, 0), default=DEFAULT_ANCHOR)
    ap.add_argument('--window', type=int, default=64)
    ap.add_argument('--context', type=int, default=8)
    ap.add_argument('--ignore-a7', action='store_true')
    args = ap.parse_args()

    A, ma = parse_trace(args.heavy)   # HEAVY = under test
    B, mb = parse_trace(args.qemu)    # QEMU  = oracle
    if not A or not B:
        print(f'error: empty trace (HEAVY={ma["n"]} QEMU={mb["n"]})', file=sys.stderr)
        return 1

    ba, bb = detect_rombase(A), detect_rombase(B)
    A = rebase(A, ba)
    B = rebase(B, bb)
    print(f'HEAVY {ma["path"]}: {ma["n"]} recs, rombase={ba:#010x}, fmt={ma["fmt"]}')
    print(f'QEMU  {mb["path"]}: {mb["n"]} recs, rombase={bb:#010x}, fmt={mb["fmt"]}')

    a7_capable = any(a is not None for _, a in A) and any(a is not None for _, a in B)
    if not a7_capable and not args.ignore_a7:
        print('note: one side has no A7 column — A7 comparison disabled '
              '(re-run QEMU with NS_R24_A7=1). PC-fork detection still active.')

    # Align on the shared anchor PC (default 68k reset). Fall back to index 0.
    ia0 = find_anchor(A, args.anchor)
    ib0 = find_anchor(B, args.anchor)
    if ia0 is None or ib0 is None:
        print(f'warn: anchor {args.anchor:#010x} not found on '
              f'{"HEAVY " if ia0 is None else ""}{"QEMU" if ib0 is None else ""}'
              f' — aligning at index 0')
        ia0 = ia0 or 0
        ib0 = ib0 or 0
    else:
        print(f'aligned at anchor {args.anchor:#010x}: HEAVY[{ia0}] QEMU[{ib0}]')

    ia, ib = ia0, ib0
    steps = 0
    excursions = 0
    while ia < len(A) and ib < len(B):
        pc_a, a7_a = A[ia]
        pc_b, a7_b = B[ib]
        if pc_a == pc_b:
            # PCs agree — check the stack pointer.
            if (not args.ignore_a7) and a7_capable and a7_a is not None \
                    and a7_b is not None and a7_a != a7_b:
                report(A, B, ia, ib, args.context,
                       kind='A7 MISMATCH at common 68k PC',
                       detail=f'pc={pc_a:08x}  HEAVY A7={a7_a:08x}  QEMU A7={a7_b:08x}'
                              f'  (delta={((a7_a - a7_b) & 0xffffffff):#x})')
                return 2
            ia += 1
            ib += 1
            steps += 1
            continue
        # PC mismatch — try to tolerate an interrupt/excursion or a two-sided
        # within-routine granularity difference that reconverges.
        rs = resync(A, ia, B, ib, args.window)
        if rs is None:
            report(A, B, ia, ib, args.context,
                   kind='68k-PC FORK (no re-sync within window)',
                   detail=f'HEAVY pc={pc_a:08x}  QEMU pc={pc_b:08x}')
            return 2
        skip_a, skip_b = rs
        excursions += 1
        ia += skip_a   # HEAVY excursion / branch (injected EXT or granularity)
        ib += skip_b   # QEMU excursion / branch
        steps += 1

    print(f'\nNO DIVERGENCE over the aligned overlap: {steps} matched steps, '
          f'{excursions} tolerated excursion(s). '
          f'HEAVY exhausted={ia>=len(A)} QEMU exhausted={ib>=len(B)}.')
    return 0


def report(A, B, ia, ib, ctx, kind, detail):
    print('\n==================  FIRST DIVERGENCE  ==================')
    print(f'{kind}')
    print(f'  {detail}')
    print(f'  HEAVY index {ia} / QEMU index {ib}')
    print('\n--- HEAVY (under test) context ---')
    for i in range(max(0, ia - ctx), min(len(A), ia + ctx + 1)):
        mark = '>>' if i == ia else '  '
        print(f'{mark} [{i}] {fmt_rec(A[i])}')
    print('\n--- QEMU (oracle) context ---')
    for i in range(max(0, ib - ctx), min(len(B), ib + ctx + 1)):
        mark = '>>' if i == ib else '  '
        print(f'{mark} [{i}] {fmt_rec(B[i])}')
    print('=======================================================')


if __name__ == '__main__':
    sys.exit(main())
