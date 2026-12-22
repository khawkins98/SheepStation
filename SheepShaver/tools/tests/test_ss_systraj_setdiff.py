#!/usr/bin/env python3
"""Tests for ss-systraj-setdiff.py (#1151 replicated-set adjudicator).

These drive the REAL tool as a subprocess against synthetic [SYSTRAJ] dumps, so
they exercise its actual parsing, guards and set algebra rather than a
re-implementation of them.
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(HERE, "diagnostics/ss-systraj-setdiff.py")


def dump(pcs, lo=0x00000000, hi=0x10000000, cap=65536, truncated=False):
    """Render a synthetic emulator [SYSTRAJ] atexit dump."""
    out = ["[SYSTRAJ] range=%08x-%08x cap=%d distinct=%d in-range-edges=%d%s"
           % (lo, hi, cap, len(pcs), len(pcs) * 7,
              "  CAP-REACHED: sequence TRUNCATED, a later index is not a measured absence"
              if truncated else "")]
    for i in range(0, len(pcs), 8):
        out.append("[SYSTRAJ] %5d:" % i + "".join(" %08x" % p for p in pcs[i:i + 8]))
    return "\n".join(out) + "\n"


class SetDiffTest(unittest.TestCase):
    def run_tool(self, a, b, extra=()):
        paths = []
        with tempfile.TemporaryDirectory() as d:
            for name, text in list(a) + list(b):
                p = os.path.join(d, name)
                open(p, "w").write(text)
                paths.append(p)
            argv = [sys.executable, TOOL]
            for i in range(len(a)):
                argv += ["--a", paths[i]]
            for i in range(len(a), len(a) + len(b)):
                argv += ["--b", paths[i]]
            argv += list(extra)
            r = subprocess.run(argv, capture_output=True, text=True, timeout=120)
            return r.returncode, r.stdout

    def test_stable_only_set_excludes_singletons(self):
        """A PC in only ONE A replicate must NOT appear in A-only."""
        # Realistic sizes: one singleton must not by itself sink Jaccard below
        # the 0.90 stability gate, or the test would exercise that gate instead
        # of the set algebra it is aiming at.
        common = [0x1000 + 4 * i for i in range(60)]
        a_extra = [0x1500 + 4 * i for i in range(20)]      # A-unique, in BOTH replicates
        a1 = dump(common + a_extra + [0xAAAA])             # AAAA in this replicate only
        a2 = dump(common + a_extra)
        b1 = b2 = dump(common + [0x2000])
        rc, out = self.run_tool([("a1", a1), ("a2", a2)], [("b1", b1), ("b2", b2)])
        self.assertEqual(rc, 0, out)
        self.assertIn("A   replicates=2  union=81  stable=80  singletons=1", out)
        self.assertIn("A singleton PCs (noise): 0000aaaa", out)
        self.assertIn("A-only stable PCs:       20", out)
        # the singleton is reported as noise but must NOT be in the A-ONLY set
        self.assertNotIn("0000aaaa", out.split("A-ONLY (stable):")[1])

    def test_subtracts_other_arm_union_not_first_run(self):
        """A PC present in only the SECOND B replicate still disqualifies it."""
        common = [0x1000 + 4 * i for i in range(60)]
        a1 = a2 = dump(common + [0x3000])
        b1 = dump(common)
        b2 = dump(common + [0x3000])         # 3000 appears only in the SECOND B replicate
        rc, out = self.run_tool([("a1", a1), ("a2", a2)], [("b1", b1), ("b2", b2)])
        self.assertEqual(rc, 0, out)
        # 0x3000 is stable in A, but present in B's UNION -> not A-unique.
        self.assertIn("A-only stable PCs:       0", out)

    def test_refuses_single_run_per_arm(self):
        rc, out = self.run_tool([("a1", dump([0x1000]))], [("b1", dump([0x2000]))])
        self.assertEqual(rc, 2)
        self.assertIn("needs >=2 runs per arm", out)

    def test_refuses_truncated_input(self):
        a1 = dump([0x1000], truncated=True)
        rc, out = self.run_tool([("a1", a1), ("a2", dump([0x1000]))],
                                [("b1", dump([0x2000])), ("b2", dump([0x2000]))])
        self.assertEqual(rc, 2)
        self.assertIn("CAP-REACHED", out)

    def test_refuses_mismatched_ranges(self):
        a2 = dump([0x1000], lo=0x00000000, hi=0x20000000)
        rc, out = self.run_tool([("a1", dump([0x1000])), ("a2", a2)],
                                [("b1", dump([0x2000])), ("b2", dump([0x2000]))])
        self.assertEqual(rc, 2)
        self.assertIn("different NS_M18_SYSTRAJ ranges", out)

    def test_refuses_unmeasured_input(self):
        rc, out = self.run_tool([("a1", dump([0x1000])), ("a2", "no header here\n")],
                                [("b1", dump([0x2000])), ("b2", dump([0x2000]))])
        self.assertEqual(rc, 2)
        self.assertIn("UNMEASURED", out)

    def test_unstable_arm_is_inconclusive(self):
        """Low within-arm Jaccard must block a claim, not produce one."""
        a1 = dump([0x1000 + i for i in range(0, 40, 2)])
        a2 = dump([0x2000 + i for i in range(0, 40, 2)])   # disjoint replicates
        rc, out = self.run_tool([("a1", a1), ("a2", a2)],
                                [("b1", dump([0x9000])), ("b2", dump([0x9000]))])
        self.assertEqual(rc, 4)
        self.assertIn("INCONCLUSIVE", out)
        self.assertIn("Jaccard < 0.90", out)

    def test_reports_shared_and_does_not_print_ordered_index(self):
        pcs = [0x1000 + 4 * i for i in range(60)]
        a1 = a2 = dump(pcs)
        b1 = b2 = dump(list(reversed(pcs)))   # same SET, different ORDER
        rc, out = self.run_tool([("a1", a1), ("a2", a2)], [("b1", b1), ("b2", b2)])
        self.assertEqual(rc, 0, out)
        self.assertIn("shared stable PCs:        60", out)
        self.assertIn("A-only stable PCs:       0", out)
        self.assertNotIn("FIRST DIVERGENCE", out)


if __name__ == "__main__":
    unittest.main(verbosity=2)
