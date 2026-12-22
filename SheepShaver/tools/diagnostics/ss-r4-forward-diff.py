#!/usr/bin/env python3
"""ss-r4-forward-diff.py -- FORWARD trajectory diff from a common anchor.

Compares sampled records after a candidate anchor. Closure is not guest
completion; ROM-derived leader labels are hypotheses unless current bytes and
per-engine sampling are independently authenticated. No execution proof follows
from raw r24 or uniform +2 arithmetic.

    ss-r4-forward-diff.py --oracle o.stream --heavy h.stream --anchor 0x5000ac14

WHY A DEDICATED TOOL -- read this before "just grepping" the streams:

1. ADJACENCY IS FRAGILE. Only an adjacency-FAITHFUL capture may be diffed:
     - oracle: NS_R24_STREAM  (a SIBLING of the ring in qemu-r24-plugin.c)
     - HEAVY : NS_DR_R24_STREAM  (a sibling since 2026-07-14; before that it was
               a CHILD of r24ring_record() and silently inherited the ring's
               4-deep "short-loop ping-pong" suppressor)
   The RING on either side DROPS any r24 matching one of the last 4 records, so
   in ANY LOOP its "next PC" is a fabrication. A loop -- a gate, a scan, a
   busy-wait -- is exactly what you point a trajectory diff at. This tool
   REFUSES a ring dump and refuses a truncated stream.

2. TRUNCATION READS AS A WALL. A SIGKILLed capture just stops. Its last PC looks
   exactly like "the guest stopped here". Both formats carry an end-of-stream
   trailer; this tool requires it.

3. r24 IS A FETCH POINTER, NOT A PROGRAM COUNTER. It advances as the DR consumes
   the opcode word and then each EXTENSION word, and each instrument samples it
   only at ITS OWN backend's block boundaries -- which differ. HEAVY's raw stream
   is a SUBSEQUENCE of the oracle's, so a raw diff manufactures divergences that
   are pure sampling. MEASURED at 0x5000ac16 (a 10-byte movea.l): the oracle
   samples 4 fetch positions, we sample 3. Same instruction, both machines.

   => --rom is MANDATORY for a sound answer. It canonicalizes every sample to its
      enclosing INSTRUCTION LEADER (ss-r24-leaders.py), which is invariant to
      sampling density. Without it this tool will REFUSE, because the unsound
      answer is worse than no answer: it looks exactly like a real divergence.

4. THE ANCHOR MUST BE PRESENT ON BOTH SIDES, or the diff is vacuous. Checked.
"""

import argparse
import importlib.util
import os
import re
import sys

_DIAG = os.path.dirname(os.path.realpath(__file__))
if _DIAG not in sys.path:
    sys.path.insert(0, _DIAG)
from r24_capture import read_capture, CaptureError

SS_DELTA = 0xAFC00000       # QEMU ROM 0xffc0_xxxx -> SheepShaver 0x5000_xxxx


def rebase(pc):
    """Normalize a QEMU-native 68k PC into SheepShaver's address space.

    Only the ROM aperture is remapped; a RAM 68k PC (0x000xxxxx / 0x100xxxxx) is
    the same number on both machines and must NOT be shifted."""
    return pc - SS_DELTA if 0xFFC00000 <= pc <= 0xFFFFFFFF else pc


def load_oracle(path, limit):
    capture = read_capture(path, prefix=limit, expected="qemu-stream", short_prefix=True)
    print(capture.summary())
    return [rebase(pc) for pc, _ in capture.rows], True


def load_heavy(path, limit):
    capture = read_capture(path, prefix=limit, expected="sheep-stream", short_prefix=True)
    print(capture.summary())
    return [pc for pc, _ in capture.rows], True


def die(msg):
    sys.exit('REFUSED: ' + msg)


def align(o, h, context):
    """Report EVERY divergent hunk, and whether it RECONVERGES.

    WHY THIS EXISTS: a "walk forward to the first mismatch" diff answers the wrong
    question. The first mismatch of this boot (68k 0x5000aa1e) is a REAL divergence
    -- and completely benign: the ROM's unknown-ROM-base fallback, two instructions
    long, RECONVERGING at 0x5000aa2a, installing the same bus-error vector by
    another route. Reported as "THE first divergence" it burned an evening.

    A divergence that RECONVERGES is a detour. A divergence that does NOT is where
    the two machines actually become different machines. Only the latter is a root
    candidate, so rank by that, not by who is earliest."""
    import difflib
    sm = difflib.SequenceMatcher(a=o, b=h, autojunk=False)
    hunks = [op for op in sm.get_opcodes() if op[0] != 'equal']
    if not hunks:
        print('=== IDENTICAL over the compared window.')
        return
    print(f'=== {len(hunks)} divergent hunk(s). A hunk followed by more MATCHED '
          'instructions RECONVERGED (a detour); the LAST hunk, if the traces never '
          'match again, is where they truly part.\n')
    for i, (tag, i1, i2, j1, j2) in enumerate(hunks):
        reconv = (i2 < len(o) and j2 < len(h)
                  and any(op[0] == 'equal' for op in sm.get_opcodes()
                          if op[1] >= i2))
        n_after = sum(op[2] - op[1] for op in sm.get_opcodes()
                      if op[0] == 'equal' and op[1] >= i2)
        # A trailing hunk where one side contributes NOTHING and that side is
        # EXHAUSTED is not a divergence -- it is the end of that capture. Reported
        # as "never reconverges" it looks exactly like the thing we are hunting.
        # (The oracle stream is capped; HEAVY's runs on into its busy-wait.)
        starved = (i1 == i2 == len(o)) or (j1 == j2 == len(h))
        if starved:
            side = 'ORACLE' if i1 == i2 == len(o) else 'HEAVY'
            print(f'--- hunk {i + 1}/{len(hunks)}  [{tag}]  !! {side} CAPTURE '
                  f'EXHAUSTED -- NOT A DIVERGENCE. The other side simply kept '
                  f'running. Capture more {side} records (raise its STREAM_MAX) '
                  f'before reading anything into this.\n')
            continue
        head = f'--- hunk {i + 1}/{len(hunks)}  [{tag}]'
        print(f'{head}  {"RECONVERGES" if reconv else "*** NEVER RECONVERGES ***"}'
              f'  ({n_after:,} matched instructions follow)')
        pre = o[max(0, i1 - 3):i1]
        if pre:
            print(f'    common before : {" ".join(f"{p:08x}" for p in pre)}')
        print(f'    ORACLE only   : '
              f'{" ".join(f"{p:08x}" for p in o[i1:i2][:context]) or "(none)"}'
              f'{" ..." if i2 - i1 > context else ""}  [{i2 - i1} insn]')
        print(f'    HEAVY  only   : '
              f'{" ".join(f"{p:08x}" for p in h[j1:j2][:context]) or "(none)"}'
              f'{" ..." if j2 - j1 > context else ""}  [{j2 - j1} insn]')
        if i1 > 0:
            print(f'    -> deciding instruction: {o[i1 - 1]:#010x}')
        print()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--oracle', required=True)
    ap.add_argument('--heavy', required=True)
    ap.add_argument('--anchor', required=True,
                    help='68k PC (r24 form, SheepShaver-rebased) present in BOTH')
    ap.add_argument('--occurrence', type=int, default=0,
                    help='which visit to the anchor to align on in both streams '
                         '(0 = first; overridden per side below)')
    ap.add_argument('--oracle-occurrence', type=int,
                    help='oracle-side visit when a surrounding unique sequence '
                         'proves that asynchronous loop counts differ')
    ap.add_argument('--heavy-occurrence', type=int,
                    help='HEAVY-side visit when a surrounding unique sequence '
                         'proves that asynchronous loop counts differ')
    ap.add_argument('--context', type=int, default=12,
                    help='transitions to print on each side of the split')
    ap.add_argument('--limit', type=int, default=2_000_000,
                    help='max records to read per side (bounded read; a faithful '
                         'stream of a busy-wait can reach 10^8 tokens)')
    ap.add_argument('--rom', default='/tmp/101-rom901.bin',
                    help='decompressed ROM image (NS_DUMP_ROM=...). REQUIRED: raw '
                         'r24 is a fetch pointer sampled at differing block '
                         'granularity, so only INSTRUCTION LEADERS are comparable.')
    ap.add_argument('--all', action='store_true',
                    help='report EVERY divergent hunk and whether it RECONVERGES, '
                         'instead of stopping at the first mismatch. A reconverging '
                         'hunk is a benign detour; use this to find the one that '
                         'does NOT reconverge.')
    ap.add_argument('--raw', action='store_true',
                    help='UNSOUND. Diff raw fetch positions without canonicalizing. '
                         'Only for inspecting the sampling difference itself.')
    args = ap.parse_args()

    print("Scope: filtered sample comparison; leader/rebase labels require separate current-code authentication.")
    anchor = int(args.anchor, 16)
    o, o_end = load_oracle(args.oracle, args.limit)
    h, h_end = load_heavy(args.heavy, args.limit)

    if not args.raw:
        if not os.path.exists(args.rom):
            die(f'--rom {args.rom} not found. Raw r24 adjacency is NOT comparable '
                'across the two instruments (they sample different subsets of the '
                'DR fetch pointer), so a diff without leader canonicalization '
                'manufactures divergences. Dump one with NS_DUMP_ROM=/path, or pass '
                '--raw if you specifically want to inspect the sampling difference.')
        # Raw capture validation needs only the standard library; importing the
        # disassembler earlier makes even --raw and --help require Capstone.
        _here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
        _spec = importlib.util.spec_from_file_location(
            'ss_r24_leaders', os.path.join(_here, 'diagnostics/ss-r24-leaders.py'))
        _mod = importlib.util.module_from_spec(_spec)
        _spec.loader.exec_module(_mod)
        Leaders, load_rom = _mod.Leaders, _mod.load_rom
        L = Leaders(load_rom(args.rom))
        o = L.canon(o)
        h = L.canon(h)
        print(f'canonicalized to 68k INSTRUCTION LEADERS via {args.rom}\n'
              f'  rom-external samples: {L.unknown:,}   taken direct branches: '
              f'{L.taken:,}   unresolved (indirect jmp/rts): {L.unresolved:,}')
        if L.unknown > len(o) // 10:
            print('  !! WARNING: many samples lie OUTSIDE the ROM image (RAM-resident '
                  '68k code?). Those cannot be canonicalized and were passed through. '
                  'Treat the result with suspicion.')
        # r24 is leader+2, so the anchor (given in r24 form) canonicalizes too.
        anchor -= 2

    # --- the refusals. Each one is a lesson that cost a day. ---
    # (Reaching --limit counts as "ended": we hold a COMPLETE prefix, and only the
    #  prefix after the anchor is ever consumed. A file that runs out BEFORE the
    #  limit with no trailer was killed, and is refused.)
    if not o_end:
        die(f'{args.oracle} has NO end-of-stream trailer -> TRUNCATED (SIGKILL?). '
            'A truncated tail reads as a wall. Never diff it.')
    if not h_end:
        die(f'{args.heavy} has NO [R24STREAM-END] trailer -> TRUNCATED (SIGKILL?). '
            'A truncated tail reads as a wall. Never diff it.')

    oi = [i for i, p in enumerate(o) if p == anchor]
    hi = [i for i, p in enumerate(h) if p == anchor]
    if not oi:
        die(f'anchor {anchor:#010x} NEVER appears in the ORACLE stream. '
            'The diff would be vacuous. Pick a PC both sides execute.')
    if not hi:
        die(f'anchor {anchor:#010x} NEVER appears in the HEAVY stream. '
            'The diff would be vacuous. Pick a PC both sides execute.')

    unit = 'raw r24 FETCH POSITION (UNSOUND across instruments)' if args.raw \
        else '68k instruction LEADER'
    print(f'anchor {anchor:#010x}  [unit: {unit}]')
    print(f'  ORACLE: {len(o):>9,} records, anchor hit {len(oi)} time(s) '
          f'at {[f"{i:,}" for i in oi[:8]]}{" ..." if len(oi) > 8 else ""}')
    print(f'  HEAVY : {len(h):>9,} records, anchor hit {len(hi)} time(s) '
          f'at {[f"{i:,}" for i in hi[:8]]}{" ..." if len(hi) > 8 else ""}')

    # Equal occurrence counts are a convenience, not an architectural truth.
    # An asynchronous service loop can execute N times on QEMU and M times on
    # Sheep before both enter the same *unique surrounding instruction sequence*.
    # Requiring N==M either rejects that valid semantic anchor or aligns the wrong
    # visits. Callers may therefore supply per-side occurrences, but must derive
    # them from a longer unique sequence; a bare repeated PC is not sufficient.
    oo = args.occurrence if args.oracle_occurrence is None else args.oracle_occurrence
    ho = args.occurrence if args.heavy_occurrence is None else args.heavy_occurrence
    if oo < 0 or oo >= len(oi):
        die(f'oracle occurrence {oo} out of range')
    if ho < 0 or ho >= len(hi):
        die(f'HEAVY occurrence {ho} out of range')
    os_, hs = oi[oo], hi[ho]
    print(f'\naligned on oracle occurrence {oo} / HEAVY occurrence {ho}: '
          f'oracle[{os_:,}] == heavy[{hs:,}]\n')

    # --- walk forward until they disagree ---
    n = 0
    while os_ + n < len(o) and hs + n < len(h) and o[os_ + n] == h[hs + n]:
        n += 1

    if os_ + n >= len(o) or hs + n >= len(h):
        print(f'AGREE for all {n:,} remaining transitions (a stream ran out -- '
              'capture more, this is NOT a proof of agreement)')
        return

    if args.all:
        align(o[os_:], h[hs:], args.context)
        return

    print(f'=== they AGREE for {n:,} transition(s) after the anchor, then SPLIT:\n')
    common = [f'{p:08x}' for p in o[os_:os_ + n]]
    if common:
        print(f'   common : {" ".join(common[-args.context:])}')
    print(f'   ORACLE ->: {" ".join(f"{p:08x}" for p in o[os_ + n: os_ + n + args.context])}')
    print(f'   HEAVY  ->: {" ".join(f"{p:08x}" for p in h[hs + n: hs + n + args.context])}')
    div = o[os_ + n - 1] if n else anchor
    lead = div if not args.raw else div - 2
    print(f'\n   the LAST agreed instruction is {div:#010x}')
    print(f'   -> the DECIDING instruction is at leader {lead:#010x}. '
          'Disassemble it; do not guess.')
    print(f'   -> oracle goes to {o[os_ + n]:#010x}; we go to {h[hs + n]:#010x}')


if __name__ == '__main__':
    try:
        main()
    except CaptureError as exc:
        print(exc, file=sys.stderr)
        sys.exit(2)
