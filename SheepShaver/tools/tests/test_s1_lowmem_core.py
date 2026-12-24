#!/usr/bin/env python3
"""#1621 S1a: compile and run tools/s1-lowmem-core-test.cpp against the real
src/include/s1_lowmem_view.h, then prove the test can fail.

Each mutation rewrites one load-bearing line of the header in a temporary copy
and the fixture must then FAIL (compile or run).  A mutation whose anchor is not
found exactly once is a harness failure, not a pass: a stale anchor would let
the mutation silently test nothing.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'src' / 'include' / 's1_lowmem_view.h'
FIXTURE = ROOT / 'tools' / 'tests/s1-lowmem-core-test.cpp'

# name -> (old, new).  Each names the failure it stands for.
MUTATIONS = {
    # The range must stop at LOW_END, not one page later.
    'range-edge': ('\tif (ea >= LOW_END)\n\t\treturn -1;\n\treturn (msr & MSR_DR)',
                   '\tif (ea > LOW_END)\n\t\treturn -1;\n\treturn (msr & MSR_DR)'),
    # Data must be keyed on DR, not IR (the two differ in NK code).
    'data-keyed-on-ir': ('return (msr & MSR_DR) ? 1 : 0;', 'return (msr & MSR_IR) ? 1 : 0;'),
    # Fetch must be keyed on IR.
    'fetch-keyed-on-dr': ('return (msr & MSR_IR) ? 1 : 0;', 'return (msr & MSR_DR) ? 1 : 0;'),
    # Only IR=0 low code bypasses the caches; bypassing IR=1 too would be a
    # different (slower) design, bypassing nothing would run the vectors' IR=0
    # bytes from an IR=1 cache entry.
    'cache-bypass-inverted': ('return fetch_view(pc, msr) == 0;', 'return fetch_view(pc, msr) == 1;'),
    # A chain from outside low memory must never enter it.
    'chain-rule-open': ('return next_pc < LOW_END && owner_pc >= LOW_END;', 'return false;'),
    # The alias shift is the bank table's 0x4000.
    'alias-shift': ('if (ea < SHIFT_END) return ea + SHIFT;', 'if (ea < SHIFT_END) return ea + 0x3000u;'),
    # The tail must not be claimed as shifted.
    'alias-tail-shifted': ('if (ea < LOW_END) return TAIL;', 'if (ea < LOW_END) return ea + SHIFT;'),
    # The fail-stop must compare the list frame with page + SHIFT.
    'verify-no-frame-compare': ('\t\tif (frame != page + SHIFT) {', '\t\tif (false) {'),
    # ...and a translation's frame too.
    'verify-no-xlate-compare': ('\t\t\tif ((pa & ~(PAGE - 1u)) != page + SHIFT) {', '\t\t\tif (false) {'),
    # A paged-out low page must fail, not pass.
    'verify-nonresident-passes': ('\t\tif (pl != PL_FRAME) {', '\t\tif (pl == PL_UNCOVERED) {'),
    # The walk must cover the last shifted page.
    'verify-short-walk': ('for (uint32_t page = 0; page < SHIFT_END; page += PAGE) {',
                          'for (uint32_t page = 0; page < SHIFT_END - PAGE; page += PAGE) {'),
    # NOT_READY is not a failure; every other non-PASS is.
    'failstop-ignores-moves': ('return result != VERIFY_PASS && result != VERIFY_NOT_READY;',
                               'return false;'),
    'failstop-on-not-ready': ('return result != VERIFY_PASS && result != VERIFY_NOT_READY;',
                              'return result != VERIFY_PASS;'),
    # A BLOCKS lane must refuse the arm.
    'interlock-ignores-blocks': ('if (rows[i].state == LANE_BLOCKS || (unsigned)rows[i].state >= (unsigned)LANE_STATES) {',
                                 'if ((unsigned)rows[i].state >= (unsigned)LANE_STATES) {'),
    # An empty lane list is an abstention.
    'interlock-empty-admits': ('return n > 0;   /* an empty lane list', 'return true;   /* an empty lane list'),
    # A range that reaches into low memory is not disjoint.
    'disjoint-any': ('return span == 0 || lo >= LOW_END;', 'return true;'),
    # #1621 S3 PR1: the XLATE coupling rule.  The range must stop at LOW_END...
    'xlate-range-edge': ('\tif (ea >= LOW_END)\n\t\treturn true;\n\tif (!alias_active)',
                         '\tif (ea > LOW_END + 0x1000u)\n\t\treturn true;\n\tif (!alias_active)'),
    # ...before the alias only identity is the host's frame...
    'xlate-pre-alias-any': ('\t\treturn pa == ea;\n\tif (ea >= SHIFT_END)', '\t\treturn true;\n\tif (ea >= SHIFT_END)'),
    # ...and after it only page + SHIFT.
    'xlate-post-alias-identity': ('\treturn pa == ea + SHIFT;\n}', '\treturn pa == ea || pa == ea + SHIFT;\n}'),
}


def build_and_run(include_dir: Path, workdir: Path):
    exe = workdir / 's1test'
    cc = subprocess.run(['c++', '-std=c++11', '-O1', '-I', str(include_dir), '-o', str(exe),
                         str(FIXTURE)], capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return 'compile', cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return run.returncode, run.stdout + run.stderr


class S1LowmemCoreTest(unittest.TestCase):
    def test_fixture_passes_on_real_header(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = build_and_run(HEADER.parent, Path(d))
            self.assertEqual(rc, 0, out)
            self.assertIn('all checks passed', out)

    def test_every_mutation_is_killed(self):
        text = HEADER.read_text()
        for name, (old, new) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(old), 1, f'anchor for {name} must be unique')
                with tempfile.TemporaryDirectory() as d:
                    inc = Path(d) / 'inc'
                    inc.mkdir()
                    (inc / HEADER.name).write_text(text.replace(old, new, 1))
                    rc, out = build_and_run(inc, Path(d))
                    self.assertNotEqual(rc, 0, f'mutation {name} survived:\n{out}')


if __name__ == '__main__':
    unittest.main()
