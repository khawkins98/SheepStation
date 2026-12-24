#!/usr/bin/env python3
"""Compare checked raw r24 records from Sheep/QEMU streams or retained rings.
Reports record differences with candidate rebasing/codex labels. Neither equal
addresses nor capture closure authenticates current code or execution. Rings
suppress last-four recurrences, so their record order is not a full trajectory.
Use --prefix N only for a bounded stream prefix whose unread tail is UNKNOWN.
"""
import argparse
import os
import re
import sys

_DIAG = os.path.dirname(os.path.realpath(__file__))
if _DIAG not in sys.path:
    sys.path.insert(0, _DIAG)
from r24_capture import read_capture, CaptureError

HEX8 = re.compile(r'\b([0-9a-fA-F]{8})(?:\*(\d+))?\b')
# A "ring line" is composed solely of 8-hex tokens (optionally *N) and whitespace.
RING_LINE = re.compile(r'^\s*(?:[0-9a-fA-F]{8}(?:\*\d+)?\s*)+$')


CANONICAL_ROMBASE = 0x50000000
# Default shared-anchor 68k PC: the canonical 68k reset entry (0x5000002a in
# rebased terms). Both rings should pass through it regardless of how much
# earlier-boot prefix each side happened to capture, so it is the natural point
# to align on instead of index 0.
DEFAULT_ANCHOR = 0x5000002a


def parse_ring(path, prefix=None):
    capture = read_capture(path, prefix=prefix)
    print(capture.summary())
    return capture.rows


def detect_rombase(ring):
    """Auto-detect a ring's ROMBase as the dominant 0x????0000 (64KB-aligned)
    cluster of its PCs. Returns None for an empty ring."""
    if not ring:
        return None
    from collections import Counter
    # Bucket by 1MB-aligned region. The 68k PCs in r24 cluster in the low ROM
    # (0x5000xxxx for us / 0xffc0xxxx for QEMU), i.e. the ROMBase's first MB.
    # The dominant 1MB bucket is the ROMBase region — robust to firmware-era
    # outliers (QEMU's pre-68k 0x0034xxxx noise) that a min() would be fooled by.
    buckets = Counter((pc & 0xfff00000) for pc, _ in ring)
    base, _ = buckets.most_common(1)[0]
    return base


def rebase_ring(ring, rombase):
    """Normalize every PC to the canonical 0x50000000 base:
        canonical = pc - rombase + 0x50000000
    so both rings (and the codex) share one address space."""
    if rombase is None or rombase == CANONICAL_ROMBASE:
        return ring
    delta = CANONICAL_ROMBASE - rombase
    return [((pc + delta) & 0xffffffff, cnt) for pc, cnt in ring]


# --- codex symbolization -----------------------------------------------------
ADDR_TOKEN = re.compile(r'`(\[?(?:0x)?[0-9a-fA-F]+\]?)'
                        r'(?:\s*[–-]\s*(\[?(?:0x)?[0-9a-fA-F]+\]?))?`')


def _to_int(tok):
    tok = tok.strip().strip('[]')
    if tok.lower().startswith('0x'):
        return int(tok, 16)
    # bare bracket low-mem like [4]/[16a] are hex in the codex
    try:
        return int(tok, 16)
    except ValueError:
        return None


def load_codex(path):
    """Parse ADDRESS-CODEX.md markdown tables -> list of (lo, hi, name).
    Ranges (a–b) symbolize any pc in [lo,hi]; singletons have lo==hi."""
    entries = []
    if not path or not os.path.exists(path):
        return entries
    with open(path, 'r', errors='replace') as f:
        for line in f:
            if not line.lstrip().startswith('|'):
                continue
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            if len(cells) < 2:
                continue
            m = ADDR_TOKEN.search(cells[0])
            if not m:
                continue
            lo = _to_int(m.group(1))
            if lo is None:
                continue
            hi = _to_int(m.group(2)) if m.group(2) else lo
            if hi is None:
                hi = lo
            name = cells[1].strip().strip('`')
            if name and name not in ('Name', 'EA', 'Address'):
                entries.append((lo, hi, name))
    return entries


def symbolize(pc, codex):
    best = None
    for lo, hi, name in codex:
        if lo <= pc <= hi:
            # prefer the tightest (most specific) matching range
            span = hi - lo
            if best is None or span < best[0]:
                best = (span, name)
    return best[1] if best else ''


def fmt(pc, cnt, codex):
    name = symbolize(pc, codex)
    rep = f'*{cnt}' if cnt > 1 else ''
    return f'  {pc:08x}{rep:<5} {name}'


def _auto_int(s):
    return int(s, 0)


# --- anchor alignment (BUG-2 fix) --------------------------------------------
# The two rings rarely start at the same boot event: the QEMU plugin may begin
# recording mid-stream (e.g. at the installer/machine-detect), while our ring
# starts at reset. Aligning from index 0 then reports a FALSE "divergence at
# index 0" that is purely a coverage/start-point artifact, not a real path diff.
# Instead we align both rings at a SHARED ANCHOR PC (default the 68k reset entry)
# and report the first REAL divergence AFTER that anchor.

def first_index(ring, pc):
    """Index of the first ring entry whose PC == pc, or None."""
    for i, (p, _c) in enumerate(ring):
        if p == pc:
            return i
    return None


def lcs_align(a, b):
    """Fallback anchor: the start of the longest common contiguous run of PCs.
    Returns (ia, ib, anchor_pc, size) or None if there is no shared PC."""
    import difflib
    sa = [p for p, _c in a]
    sb = [p for p, _c in b]
    sm = difflib.SequenceMatcher(None, sa, sb, autojunk=False)
    m = sm.find_longest_match(0, len(sa), 0, len(sb))
    if m.size == 0:
        return None
    return (m.a, m.b, sa[m.a], m.size)


def align_rings(a, b, anchor, use_lcs):
    """Pick an alignment point for the two rings.
    Returns (ia, ib, anchor_pc, method): ia/ib are the indices in a/b that should
    be lined up. Prefers the explicit anchor PC if present in BOTH rings; else
    falls back to the longest-common-substring; else index 0 (with a warning)."""
    if not use_lcs and anchor is not None:
        ia = first_index(a, anchor)
        ib = first_index(b, anchor)
        if ia is not None and ib is not None:
            return ia, ib, anchor, 'anchor'
    res = lcs_align(a, b)
    if res:
        ia, ib, pc, size = res
        return ia, ib, pc, f'lcs(run={size})'
    return 0, 0, None, 'index0(no shared PC)'


def selftest():
    """Two tiny synthetic rings of the SAME 68k path at DIFFERENT bases must
    align (common prefix == full length) only AFTER rebasing."""
    ours = [(0x50000010, 1), (0x500075d0, 1), (0x50004912, 1)]
    theirs = [(0xffc00010, 1), (0xffc075d0, 1), (0xffc04912, 1)]

    ob = detect_rombase(ours)
    tb = detect_rombase(theirs)
    assert ob == 0x50000000, f'our base detect={ob:#x}'
    assert tb == 0xffc00000, f'qemu base detect={tb:#x}'

    ra = rebase_ring(ours, ob)
    rb = rebase_ring(theirs, tb)
    assert ra == rb, f'rebased rings differ:\n  {ra}\n  {rb}'

    # Without rebasing they would diverge at index 0.
    assert ours[0][0] != theirs[0][0]
    # After rebasing the QEMU ftentox PC lands on the canonical 0x500075d0.
    assert rb[1][0] == 0x500075d0, f'{rb[1][0]:#x}'
    print('selftest OK: synthetic rings at 0x50000000 and 0xffc00000 '
          'align after rebasing (3/3 PCs).')

    # --- anchor-align case: two rings with DIFFERENT prefixes ----------------
    # OURS captures from reset; THEIRS (QEMU) starts mid-stream and only catches
    # the path from the installer onward, with extra firmware-era noise ahead of
    # the shared reset anchor. Index-0 alignment would falsely diverge at 0; the
    # anchor must line both up at the reset PC and find the REAL divergence.
    anchor = DEFAULT_ANCHOR
    ours2 = [(anchor, 1), (0x50004912, 1), (0x50005000, 1),
             (0x500075d0, 1), (0x50009000, 1)]
    theirs2 = [(0x00340010, 1), (0x00340020, 1),          # firmware-era noise
               (anchor, 1), (0x50004912, 1), (0x50005000, 1),
               (0x500075d0, 1), (0x5000aaaa, 1)]          # diverges here

    # Index-0 alignment is wrong: first PCs differ purely from the prefix offset.
    assert ours2[0][0] != theirs2[0][0]

    ia, ib, apc, method = align_rings(ours2, theirs2, anchor, use_lcs=False)
    assert method == 'anchor', f'expected anchor method, got {method}'
    assert apc == anchor, f'{apc:#x}'
    assert ia == 0 and ib == 2, f'ia={ia} ib={ib}'

    na, nb = ours2[ia:], theirs2[ib:]
    j = 0
    while j < min(len(na), len(nb)) and na[j][0] == nb[j][0]:
        j += 1
    assert j == 4, f'expected divergence after 4 shared PCs, got {j}'
    assert na[j][0] == 0x50009000 and nb[j][0] == 0x5000aaaa, \
        f'wrong divergence PCs: {na[j][0]:#x} vs {nb[j][0]:#x}'

    # LCS fallback: with no usable anchor it still finds the shared run.
    ia2, ib2, apc2, method2 = align_rings(ours2, theirs2, None, use_lcs=True)
    assert method2.startswith('lcs'), method2
    assert apc2 == anchor and ia2 == 0 and ib2 == 2, \
        f'lcs: ia={ia2} ib={ib2} apc={apc2:#x}'

    print('selftest OK: anchor-align lines two rings with different prefixes '
          'at the reset anchor and finds the real divergence (LCS fallback too).')
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('ours', nargs='?', help='our ring dump (NS_DR_R24_RING / [R24RING])')
    ap.add_argument('theirs', nargs='?', help='reference ring (qemu-r24-plugin / [R24RING-QEMU])')
    ap.add_argument('--context', type=int, default=8,
                    help='PCs to show on each side at the divergence (default 8)')
    ap.add_argument('--our-rombase', type=_auto_int, default=None,
                    help='our ROMBase (default: auto-detect; canonical 0x50000000)')
    ap.add_argument('--qemu-rombase', type=_auto_int, default=None,
                    help='QEMU ROMBase (default: auto-detect; mac99 is 0xffc00000)')
    ap.add_argument('--anchor', type=_auto_int, default=DEFAULT_ANCHOR,
                    help='shared 68k PC to align both rings on, in canonical '
                         '0x5000xxxx terms (default 0x5000002a, the 68k reset '
                         'entry). Falls back to longest-common-substring if the '
                         'anchor is absent from either ring.')
    ap.add_argument('--lcs', action='store_true',
                    help='ignore --anchor and align on the longest common '
                         'contiguous PC run instead')
    ap.add_argument('--selftest', action='store_true',
                    help='run the rebase + anchor-align self-test and exit')
    default_codex = os.path.join(os.path.dirname(os.path.realpath(__file__)),
                                 '..', '..', '..',
                                 'docs', 'newworld-boot', 'ADDRESS-CODEX.md')
    ap.add_argument('--codex', default=os.path.normpath(default_codex),
                    help='path to ADDRESS-CODEX.md (default: repo copy)')
    ap.add_argument("--prefix", type=int, help="inspect exactly N stream records; unread tail UNKNOWN")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.ours or not args.theirs:
        ap.error('OURS and THEIRS are required (or use --selftest)')

    print('Scope: comparison of inspected raw records; inferred rebasing and symbols are candidates, not code identity.\nRing adjacency is not preserved; no execution/cause verdict.')
    a = parse_ring(args.ours, args.prefix)
    b = parse_ring(args.theirs, args.prefix)
    codex = load_codex(args.codex)

    if not a:
        print(f'ERROR: no ring tokens parsed from {args.ours}', file=sys.stderr)
        return 2
    if not b:
        print(f'ERROR: no ring tokens parsed from {args.theirs}', file=sys.stderr)
        return 2

    # BUG-1 fix: normalize both rings to the canonical 0x50000000 base so the
    # alignment and codex symbolization work regardless of each emulator's
    # ROMBase (ours 0x50000000, QEMU mac99 0xffc00000).
    our_base = args.our_rombase if args.our_rombase is not None else detect_rombase(a)
    qemu_base = args.qemu_rombase if args.qemu_rombase is not None else detect_rombase(b)
    a = rebase_ring(a, our_base)
    b = rebase_ring(b, qemu_base)

    print(f'OURS   ({args.ours}): {len(a)} raw r24 records '
          f'(ROMBase {our_base:#010x} -> {CANONICAL_ROMBASE:#010x})')
    print(f'THEIRS ({args.theirs}): {len(b)} raw r24 records '
          f'(ROMBase {qemu_base:#010x} -> {CANONICAL_ROMBASE:#010x})')
    print(f'codex: {len(codex)} symbol ranges loaded from {args.codex}')

    # BUG-2 fix: align both rings at a shared anchor PC (default the 68k reset
    # entry) instead of index 0. The two rings frequently begin at different
    # boot events (the QEMU plugin may start recording mid-stream), so an
    # index-0 alignment reports a false "divergence at index 0" that is purely a
    # coverage artifact. After anchoring, the common prefix and first divergence
    # are measured relative to the anchor.
    ia, ib, anchor_pc, method = align_rings(a, b, args.anchor, args.lcs)
    if method.startswith('index0'):
        print(f'WARNING: no shared PC between the rings — aligning at index 0 '
              f'({method}). The reported divergence may be a coverage artifact.')
    else:
        apc_name = symbolize(anchor_pc, codex)
        print(f'aligned at {anchor_pc:#010x} {apc_name} via {method} '
              f'(OURS idx {ia}, THEIRS idx {ib}; '
              f'{ia} PCs before it on OURS, {ib} on THEIRS)')
    print()

    a_al = a[ia:]
    b_al = b[ib:]

    # Common prefix over the aligned PC sequences (ignore *N repeat counts).
    n = min(len(a_al), len(b_al))
    i = 0
    while i < n and a_al[i][0] == b_al[i][0]:
        i += 1

    if i == len(a_al) and i == len(b_al):
        print(f'IDENTICAL inspected records past the candidate anchor: both rings agree on all {i} PCs.')
        return 0
    if i == n:
        longer, label = (a_al, 'OURS') if len(a_al) > len(b_al) else (b_al, 'THEIRS')
        print(f'COMMON RUN = {i} PCs past the anchor; sequences agree up to the '
              f'shorter ring, then {label} continues:')
        for pc, cnt in longer[i:i + args.context]:
            print(fmt(pc, cnt, codex))
        return 1

    print(f'FIRST RECORD DIFFERENCE at index {i} past the anchor '
          f'(common run = {i} PCs).')
    if i > 0:
        lpc, lcnt = a_al[i - 1]
        print('last agreed PC:')
        print(fmt(lpc, lcnt, codex))
    print('\nOURS diverges to:')
    for pc, cnt in a_al[i:i + args.context]:
        print(fmt(pc, cnt, codex))
    print('\nTHEIRS (reference) goes to:')
    for pc, cnt in b_al[i:i + args.context]:
        print(fmt(pc, cnt, codex))
    return 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except CaptureError as exc:
        print(exc, file=sys.stderr)
        sys.exit(2)
