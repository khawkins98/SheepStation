#!/usr/bin/env python3
"""
ss-systraj-setdiff.py — REPLICATED-SET adjudicator for NS_M18_SYSTRAJ arms (#1151).

WHY THIS EXISTS (and why ss-systraj-diff.py is not enough)
  ss-systraj-diff.py is an ORDERED first-divergence differ. It uses extra runs
  ONLY to measure ordered-sequence noise; its overlap and its only_a/only_b sets
  are computed from the FIRST run of each arm alone:

      sa, sb  = set(A[0].seq), set(B[0].seq)
      only_a  = set(A[0].seq) - set(B[0].seq)

  So a set difference it prints can still contain pure run-to-run noise even
  when a control pair was supplied. Since #974 measured that within-arm
  *ordering* reproduces only to ~55 entries while the SET is 99.8-99.9% stable,
  the set is the claimable object -- but only if it is intersected across
  replicates first. This tool does that, and nothing else.

WHAT IT COMPUTES (per the review that required it)
      A_stable      = A1 & A2                  (present in EVERY A replicate)
      B_stable      = B1 & B2
      A_only_stable = A_stable - (B1 | B2)     (subtract the UNION, not one run)
      B_only_stable = B_stable - (A1 | A2)

  Subtracting the union is the conservative direction: a PC that appeared in any
  B replicate is not A-unique. Intersecting first removes PCs that only one A
  replicate happened to reach.

  It also reports per-arm Jaccard stability |A1&A2|/|A1|A2|, the singleton PCs
  seen in exactly one replicate of an arm (the measured noise), and the shared
  set. An arm whose Jaccard is low has no stable set and its differences are
  not claimable.

TRUTH-PROTOCOL GUARDS
  * Two or more runs per arm are REQUIRED. One run per arm cannot separate a
    stable difference from noise, so the tool refuses rather than printing a
    difference that looks like evidence. (exit 2)
  * A CAP-REACHED (truncated) input is REFUSED. Truncation makes absence
    unmeasured, and every set here is an absence claim. (exit 2)
  * Inputs with different NS_M18_SYSTRAJ ranges are refused -- their sets are
    not comparable. (exit 2)
  * UNMEASURED inputs (no [SYSTRAJ] header) are refused. (exit 2)
  * This tool reports SETS ONLY. It deliberately does not print an ordered
    divergence index; use ss-systraj-diff.py for that, and read its ~55-entry
    ordering-stability caveat before citing one.

WHAT A RESULT DOES AND DOES NOT MEAN
  A_only_stable is a reproducible address-set difference. It is NOT a root
  cause, NOT an owner, and NOT an instruction until the raw r24 fetch addresses
  are canonicalized (ss-r24-leaders.py: values are leader+2 and operand words).
  For a VM-on/VM-off pair the authored VM gate's own footprint is an EXPECTED
  member of the difference and must be excluded before any claim.

USAGE
  ss-systraj-setdiff.py --a ON1.log --a ON2.log --b OFF1.log --b OFF2.log
  ss-systraj-setdiff.py --a ... --b ... --list 40    # print up to N PCs per set
"""
import argparse
import importlib.util
import os
import sys

_SPEC = importlib.util.spec_from_file_location(
    "ss_systraj_diff",
    os.path.join(os.path.dirname(os.path.dirname(os.path.realpath(__file__))), "ss-systraj-diff.py"))
_MOD = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_MOD)
Traj = _MOD.Traj


def jaccard(a, b):
    u = a | b
    return (len(a & b) / float(len(u))) if u else 1.0


def fmt(pcs, limit):
    pcs = sorted(pcs)
    head = " ".join("%08x" % p for p in pcs[:limit])
    return head + (" ... (+%d more)" % (len(pcs) - limit) if len(pcs) > limit else "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", action="append", default=[], metavar="LOG",
                    help="arm A run log (>=2 required)")
    ap.add_argument("--b", action="append", default=[], metavar="LOG",
                    help="arm B run log (>=2 required)")
    ap.add_argument("--list", type=int, default=24, help="max PCs to print per set")
    ap.add_argument("--label-a", default="A")
    ap.add_argument("--label-b", default="B")
    args = ap.parse_args()

    A = [Traj(p) for p in args.a]
    B = [Traj(p) for p in args.b]
    for t in A + B:
        print(t.describe())
    print()

    if len(A) < 2 or len(B) < 2:
        print("VERDICT: REFUSED — this adjudicator needs >=2 runs per arm (got %d/%d). "
              "One run per arm cannot separate a stable set difference from run noise; "
              "use ss-systraj-diff.py if you only want an ordered index."
              % (len(A), len(B)))
        return 2
    bad = [t.path for t in A + B if not t.measured]
    if bad:
        print("VERDICT: REFUSED — UNMEASURED input(s): %s" % ", ".join(bad))
        return 2
    trunc = [t.path for t in A + B if t.truncated]
    if trunc:
        print("VERDICT: REFUSED — CAP-REACHED (truncated) input(s): %s. Every set below "
              "is an absence claim, and truncation makes absence UNMEASURED. Re-run with "
              "a narrower range or a larger cap." % ", ".join(trunc))
        return 2
    ranges = {t.range for t in A + B}
    if len(ranges) != 1:
        print("VERDICT: REFUSED — inputs used different NS_M18_SYSTRAJ ranges %s; their "
              "sets are not comparable." % sorted(ranges))
        return 2

    As = [set(t.seq) for t in A]
    Bs = [set(t.seq) for t in B]
    A_stable, B_stable = set.intersection(*As), set.intersection(*Bs)
    A_union, B_union = set.union(*As), set.union(*Bs)
    A_single, B_single = A_union - A_stable, B_union - B_stable
    ja, jb = jaccard(As[0], As[1]), jaccard(Bs[0], Bs[1])

    print("within-arm stability (the instrument's own positive control)")
    print("  %-3s replicates=%d  union=%d  stable=%d  singletons=%d  Jaccard=%.4f"
          % (args.label_a, len(As), len(A_union), len(A_stable), len(A_single), ja))
    print("  %-3s replicates=%d  union=%d  stable=%d  singletons=%d  Jaccard=%.4f"
          % (args.label_b, len(Bs), len(B_union), len(B_stable), len(B_single), jb))
    if A_single:
        print("  %s singleton PCs (noise): %s" % (args.label_a, fmt(A_single, args.list)))
    if B_single:
        print("  %s singleton PCs (noise): %s" % (args.label_b, fmt(B_single, args.list)))
    print()

    A_only = A_stable - B_union
    B_only = B_stable - A_union
    shared = A_stable & B_stable
    print("replicated set difference (stable minus the OTHER arm's UNION)")
    print("  shared stable PCs:        %d" % len(shared))
    print("  %s-only stable PCs:       %d" % (args.label_a, len(A_only)))
    print("  %s-only stable PCs:       %d" % (args.label_b, len(B_only)))
    print()
    if A_only:
        print("%s-ONLY (stable): %s" % (args.label_a, fmt(A_only, args.list)))
    if B_only:
        print("%s-ONLY (stable): %s" % (args.label_b, fmt(B_only, args.list)))
    print()

    weak = [l for l, j in ((args.label_a, ja), (args.label_b, jb)) if j < 0.90]
    if weak:
        print("VERDICT: INCONCLUSIVE — arm(s) %s have Jaccard < 0.90, i.e. no stable set. "
              "Their differences are not claimable; establish reproducibility first."
              % ", ".join(weak))
        return 4
    print("VERDICT: MEASURED — both arms have stable sets. The %s-only stable set is a "
          "reproducible address-set difference. It is NOT a root cause, NOT an owner, and "
          "NOT an instruction until canonicalized via ss-r24-leaders.py; for a VM-on/VM-off "
          "pair the authored VM gate's own footprint is an EXPECTED member and must be "
          "excluded before any claim." % args.label_a)
    return 0


if __name__ == "__main__":
    sys.exit(main())
