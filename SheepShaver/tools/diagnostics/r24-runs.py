#!/usr/bin/env python3
"""Query raw r24 samples in a checked capture. +2 is an offset candidate only.
Capture closure does not authenticate a current instruction, retirement or
cross-engine mapping. Ring repetition counts do not preserve chronology.
"""
import argparse
import os
import re
import sys

_DIAG = os.path.dirname(os.path.realpath(__file__))
if _DIAG not in sys.path:
    sys.path.insert(0, _DIAG)
from r24_capture import read_capture, CaptureError

CANONICAL_ROMBASE = 0x50000000
HEX8 = re.compile(r'\b([0-9a-fA-F]{8})(?:\*(\d+))?\b')
RING_LINE = re.compile(r'^\s*(?:[0-9a-fA-F]{8}(?:\*\d+)?\s*)+$')


def parse_stream(path, prefix=None):
    capture = read_capture(path, prefix=prefix)
    print(capture.summary())
    return capture.rows


def detect_rombase(ring):
    if not ring:
        return None
    from collections import Counter
    return Counter((pc & 0xfff00000) for pc, _ in ring).most_common(1)[0][0]


def rebase(pc, rombase):
    if rombase is None or rombase == CANONICAL_ROMBASE:
        return pc & 0xffffffff
    return (pc + (CANONICAL_ROMBASE - rombase)) & 0xffffffff


def canon_query(pc, rombase):
    """Rebase a user-supplied query PC into canonical space. A query given in the
    stream's native base (e.g. 0xffc014e0) and one in canonical (0x500014e0) both
    resolve to the same canonical PC."""
    # If the query already sits in the stream's ROM cluster, rebase it; otherwise
    # assume it is canonical / identity (arena, low-RAM).
    if rombase is not None and (pc & 0xfff00000) == (rombase & 0xfff00000):
        return rebase(pc, rombase)
    return pc & 0xffffffff


class Trajectory:
    def __init__(self, path, prefix=None):
        raw = parse_stream(path, prefix)
        if not raw:
            raise SystemExit(f"r24-runs: no ring/stream tokens found in {path}")
        self.rombase = detect_rombase(raw)
        # canonical token multiset (count) + ordered canonical sequence
        self.counts = {}
        self.seq = []
        for pc, cnt in raw:
            c = rebase(pc, self.rombase)
            self.counts[c] = self.counts.get(c, 0) + cnt
            self.seq.append(c)
        self.tokens = set(self.counts)

    def present(self, canon_pc):
        return canon_pc in self.tokens

    # Offset membership retained for historical query compatibility.
    def offset_candidate(self, canon_pc):
        """Membership of A+2 only; no execution or instruction authentication."""
        plus2 = (canon_pc + 2) & 0xffffffff
        if self.present(plus2):
            return True, plus2
        return False, None


def _auto_int(s):
    return int(s, 0)


def parse_controls(spec):
    """`--control 0xADDR[:leader|:mid][,...]` -> [(pc, class)]. Default class=mid
    (the class the +2 concern lives in)."""
    out = []
    if not spec:
        return out
    for tok in spec.split(','):
        tok = tok.strip()
        if not tok:
            continue
        cls = 'mid'
        if ':' in tok:
            tok, cls = tok.split(':', 1)
            cls = cls.strip().lower()
            if cls not in ('leader', 'mid'):
                raise SystemExit(f"r24-runs: bad control class '{cls}' (leader|mid)")
        out.append((int(tok, 0), cls))
    return out


def cmd_runs(args):
    traj = Trajectory(args.stream, args.prefix)
    q = canon_query(args.addr, traj.rombase)
    print(f"# query raw/rebased candidate={q:08x} unique_tokens={len(traj.tokens)} "
          f"records={len(traj.seq)} inferred_rombase={traj.rombase}; mapping unauthenticated")
    exact = traj.present(q)
    offset, token = traj.offset_candidate(q)
    print(f"RAW-MEMBERSHIP token={q:08x} present={exact}")
    if args.exact:
        return 0 if exact else 1
    print(f"OFFSET-CANDIDATE token={(q+2)&0xffffffff:08x} present={offset}; "
          "+2 does not establish execution")
    for pc, cls in parse_controls(args.control):
        c = canon_query(pc, traj.rombase)
        hit, _ = traj.offset_candidate(c)
        print(f"CONTROL candidate={c:08x} declared_class={cls} offset_present={hit}; "
              "membership does not certify absent execution")
    print("VERDICT: observed raw/offset candidate" if exact or offset else
          "VERDICT: absent from inspected records; execution UNKNOWN")
    return 0 if exact or offset else 3


def selftest():
    """Check raw rebasing/offset membership, without an execution inference."""
    import os, tempfile
    # Synthetic raw tokens in a different numeric base.
    fixture = ("[R24STREAM] non-wrapping genuine 68k-PC (r24) transition stream (compatible with r24-pathdiff.py / r24-runs.py; token = deduped r24; start-r24=0x00000000 start-block=0x00000000 host-shutdown=0 postpublish=0)\n"
               " ffc0002a ffc014e2 ffc014e8 ffc01502 ffc01888\n"
               "[R24STREAM-END] tokens=5\n")
    fd, path = tempfile.mkstemp(prefix="oracle-traj-selftest-", suffix=".txt")
    os.write(fd, fixture.encode()); os.close(fd)
    try:
        traj = Trajectory(path)
        q = canon_query(0xffc014e0, traj.rombase)     # -> 0x500014e0
        assert q == 0x500014e0, hex(q)
        exec_ok, ev = traj.offset_candidate(q)
        assert exec_ok and ev == 0x500014e2, (exec_ok, hex(ev or 0))
        # exact leader reads 0 -- the verdict-B trap
        assert not traj.present(q), "exact leader should be absent (the +2 trap)"
        # NEGATIVE without a live control must NOT promote to TRUE-NEGATIVE
        traj2 = Trajectory(path)
        absent = canon_query(0xffc09999, traj2.rombase)
        ok2, _ = traj2.offset_candidate(absent)
        assert not ok2
        print("[SELFTEST] PASS: raw offset membership only; execution UNKNOWN")
    finally:
        os.unlink(path)
    return 0


def main():
    ap = argparse.ArgumentParser(
        description="Raw membership/offset candidates in checked Sheep or QEMU captures.")
    ap.add_argument('stream', nargs='?', help='trajectory file (stream/ring dump or raw log)')
    ap.add_argument('addr', nargs='?', type=_auto_int,
                    help='68k PC to query (any base; auto-rebased to canonical)')
    ap.add_argument('--exact', action='store_true',
                    help='raw token-A membership only')
    ap.add_argument('--class', dest='cls', choices=('leader', 'mid'), default='mid',
                    help="legacy class annotation; cannot certify execution or negatives")
    ap.add_argument('--control', default=None,
                    help='comma list 0xADDR[:leader|:mid] of raw offset comparison candidates')
    ap.add_argument('--selftest', action='store_true',
                    help='check synthetic raw rebasing and offset membership')
    ap.add_argument("--prefix", type=int, help="inspect exactly N stream records; unread tail UNKNOWN")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.stream or args.addr is None:
        ap.error("need STREAM and ADDR (or --selftest)")
    return cmd_runs(args)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except CaptureError as exc:
        print(exc, file=sys.stderr)
        sys.exit(2)
