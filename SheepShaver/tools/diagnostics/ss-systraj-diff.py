#!/usr/bin/env python3
"""
ss-systraj-diff.py — FIRST-DIVERGENCE differ for NS_M18_SYSTRAJ trajectories (#974).

WHAT IT COMPARES
  NS_M18_SYSTRAJ (ppc-cpu.cpp) records the ORDER in which distinct 68k PCs (r24)
  inside an operator-supplied guest range are FIRST reached, and dumps the
  sequence atexit as `[SYSTRAJ] <index>: <pc> ...` lines. This script reads two
  or more such dumps and reports the first index at which their sequences part.

WHERE IT IS SOUND — AND WHERE IT IS NOT (read before citing an index)
  It was built for #974 expecting that two arms booting the SAME System file off
  the SAME disk and differing only in ROM family would name the same instructions
  by the same loaded-System PCs. **That premise is REFUTED, by this tool** (#974,
  VERIFIED 2026-08-13, 6 runs): a v02.27 arm and a v02.13 arm share NOT ONE
  loaded-System address — 0.0% overlap over 65,536 vs up to 3,151 PCs — against a
  99.8–99.9% within-arm diagonal. The ROM family, not the System file, determines
  where the System's code lands, so no cross-FAMILY instruction-level first
  divergence can exist and this tool refuses to invent one (STRUCTURALLY UNABLE,
  exit 3). ss-trajdiff.py's lint rejects System-RAM PCs across rigs for the same
  underlying reason; the exemption we assumed for a same-System pair does not hold.

  The instrument remains sound WITHIN a ROM family (same ROM, same System, e.g.
  two configurations of one arm), which is where the within-arm noise floor and
  any reported index must be read.
  Full record: docs/planning/newsheep/2026-08-13-974-rung5-boundary.md

TRUTH-PROTOCOL GUARDS (in code)
  * A run whose dump says CAP-REACHED is TRUNCATED: any divergence at or after
    its last recorded index is UNDETERMINED, not measured, and is reported as
    such.
  * A run with no [SYSTRAJ] header at all is UNMEASURED (the observer never
    armed, or atexit never ran) and is refused rather than compared.
  * Two runs of the SAME arm must be supplied as the instrument's own positive
    control (--control); a cross-arm divergence index at or before the
    within-arm divergence index is NOISE, not a finding, and is reported as
    such.

USAGE
  ss-systraj-diff.py --a GREEN1.log --a GREEN2.log --b RED1.log [--b RED2.log]
  ss-systraj-diff.py --a g.log --b r.log --context 12
"""
import argparse
import re
import sys

HDR = re.compile(r"\[SYSTRAJ\] range=([0-9a-f]{8})-([0-9a-f]{8}) cap=(\d+) "
                 r"distinct=(\d+) in-range-edges=(\d+)(.*)")
ROW = re.compile(r"\[SYSTRAJ\]\s+(\d+):((?:\s+[0-9a-f]{8})+)\s*$")


class Traj:
    def __init__(self, path):
        self.path = path
        self.range = None
        self.cap = 0
        self.distinct = 0
        self.edges = 0
        self.truncated = False
        self.armed = False
        self.seq = []
        self._parse()

    def _parse(self):
        rows = {}
        with open(self.path, "r", errors="replace") as fh:
            for line in fh:
                if "[SYSTRAJ]" not in line:
                    continue
                m = HDR.search(line)
                if m:
                    self.armed = True
                    self.range = (int(m.group(1), 16), int(m.group(2), 16))
                    self.cap = int(m.group(3))
                    self.distinct = int(m.group(4))
                    self.edges = int(m.group(5))
                    self.truncated = "CAP-REACHED" in m.group(6)
                    continue
                m = ROW.search(line)
                if m:
                    base = int(m.group(1))
                    for k, tok in enumerate(m.group(2).split()):
                        rows[base + k] = int(tok, 16)
        if rows:
            self.seq = [rows[i] for i in range(max(rows) + 1) if i in rows]

    @property
    def measured(self):
        return self.armed and bool(self.seq)

    def describe(self):
        if not self.armed:
            return ("UNMEASURED — no [SYSTRAJ] header in %s: NS_M18_SYSTRAJ was unset or "
                    "unparsed, OR the DR never dispatched a 68k instruction (the observer "
                    "arms at that one-shot — check for a [DR68K] line), OR the process "
                    "never ran its atexit handlers. This is not an empty trajectory."
                    % self.path)
        return ("%s: range=%08x-%08x distinct=%d recorded=%d edges=%d%s"
                % (self.path, self.range[0], self.range[1], self.distinct,
                   len(self.seq), self.edges,
                   "  [TRUNCATED at cap]" if self.truncated else ""))


def first_divergence(a, b):
    """Return (index, a_pc, b_pc) or (None, None, None) when one is a prefix."""
    n = min(len(a.seq), len(b.seq))
    for i in range(n):
        if a.seq[i] != b.seq[i]:
            return i, a.seq[i], b.seq[i]
    return None, None, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", action="append", default=[], metavar="LOG",
                    help="arm A run log (repeat for the within-arm control)")
    ap.add_argument("--b", action="append", default=[], metavar="LOG",
                    help="arm B run log (repeat for the within-arm control)")
    ap.add_argument("--context", type=int, default=8,
                    help="PCs of context to print either side of the divergence")
    args = ap.parse_args()
    if not args.a or not args.b:
        ap.error("need at least one --a and one --b")

    A = [Traj(p) for p in args.a]
    B = [Traj(p) for p in args.b]
    for t in A + B:
        print(t.describe())
    print()

    bad = [t for t in A + B if not t.measured]
    if bad:
        print("VERDICT: UNDETERMINED — %d input(s) are UNMEASURED; nothing is compared."
              % len(bad))
        return 2

    ranges = {t.range for t in A + B}
    if len(ranges) != 1:
        print("VERDICT: UNDETERMINED — inputs used different NS_M18_SYSTRAJ ranges %s; "
              "their indices are not comparable." % sorted(ranges))
        return 2

    # Instrument's own positive control: within-arm reproducibility.
    # `noise` is the measured floor; `controlled` records whether a control PAIR was
    # supplied at all. Keep them separate: a control pair that came back IDENTICAL is
    # the strongest possible floor (0), not the same state as "no control supplied".
    noise = None
    controlled = False
    for arm, runs in (("A", A), ("B", B)):
        if len(runs) < 2:
            continue
        controlled = True
        for i in range(1, len(runs)):
            idx, x, y = first_divergence(runs[0], runs[i])
            label = ("identical up to the shorter run (%d)" % min(len(runs[0].seq),
                                                                 len(runs[i].seq))
                     if idx is None else "index %d (%08x vs %08x)" % (idx, x, y))
            print("within-arm %s control (%s vs %s): %s"
                  % (arm, runs[0].path, runs[i].path, label))
            if idx is not None:
                noise = idx if noise is None else min(noise, idx)
    if noise is None and controlled:
        print("within-arm control: a control pair was supplied and reproduced EXACTLY — "
              "the arm does not diverge from itself at ANY index, so no cross-arm index "
              "can be dismissed as run-to-run variation.")
    elif noise is None:
        print("within-arm control: NONE SUPPLIED (only one run per arm) — no noise floor "
              "is established and a cross-arm index below is SUSPECTED, not VERIFIED.")
    print()

    # Structural precondition, checked BEFORE any index is reported: an ordered
    # first-divergence index only means something if the two arms execute code at
    # SHARED addresses at all. Two arms whose PC sets barely intersect are not
    # "diverging at index 0" -- they have no common address space to diverge in,
    # and no amount of ordering care can name an instruction-level boundary
    # between them. This is set-based, so unlike the index it is immune to
    # first-visit ordering jitter.
    sa, sb = set(A[0].seq), set(B[0].seq)
    shared = sa & sb
    smaller = min(len(sa), len(sb))
    frac = len(shared) / float(smaller) if smaller else 0.0
    print("address-space overlap: %d PCs shared; %.1f%% of the smaller arm's %d"
          % (len(shared), 100.0 * frac, smaller))
    ra = {p >> 16 for p in sa}
    rb = {p >> 16 for p in sb}
    print("64KB-region overlap:   %d shared of %d (A) / %d (B)"
          % (len(ra & rb), len(ra), len(rb)))
    if frac < 0.05:
        print("\nVERDICT: STRUCTURALLY UNABLE — the arms' recorded PCs are effectively "
              "disjoint (%.1f%% overlap) while occupying %d shared 64KB "
              "region(s). The same code is present but not at the same guest "
              "addresses, so there is no shared address space in which an "
              "instruction-level first divergence could exist. This is a measured "
              "property of the pair, not a failed comparison — report it as the "
              "instrument's limit and its reason." % (100.0 * frac, len(ra & rb)))
        return 3
    print()

    idx, apc, bpc = first_divergence(A[0], B[0])
    if idx is None:
        short = min(len(A[0].seq), len(B[0].seq))
        trunc = [t.path for t in (A[0], B[0]) if t.truncated]
        print("VERDICT: no divergence within the first %d entries%s"
              % (short, " (TRUNCATED: %s)" % ", ".join(trunc) if trunc else ""))
        return 0

    print("FIRST DIVERGENCE at index %d:  A=%08x   B=%08x" % (idx, apc, bpc))
    lo = max(0, idx - args.context)
    print("  shared prefix tail:", " ".join("%08x" % p for p in A[0].seq[lo:idx]))
    print("  A continues:       ", " ".join("%08x" % p
                                            for p in A[0].seq[idx:idx + args.context]))
    print("  B continues:       ", " ".join("%08x" % p
                                            for p in B[0].seq[idx:idx + args.context]))
    only_a = set(A[0].seq) - set(B[0].seq)
    only_b = set(B[0].seq) - set(A[0].seq)
    print("  PCs reached ONLY by A: %d    ONLY by B: %d" % (len(only_a), len(only_b)))
    if noise is not None and idx <= noise:
        print("\nVERDICT: NOISE — the cross-arm divergence index (%d) is at or before the "
              "within-arm noise floor (%d). This is run-to-run variation, not a "
              "family difference." % (idx, noise))
        return 1
    if not controlled:
        print("\nVERDICT: SUSPECTED first divergence (no within-arm control pair supplied — "
              "supply a second run per arm to promote this to VERIFIED).")
        return 0
    if noise is None:
        print("\nVERDICT: first divergence at index %d, with an EXACTLY reproducing "
              "within-arm control (no self-divergence at any index)." % idx)
        return 0
    print("\nVERDICT: first divergence at index %d is ABOVE the within-arm noise floor "
          "(%d)." % (idx, noise))
    return 0


if __name__ == "__main__":
    sys.exit(main())
