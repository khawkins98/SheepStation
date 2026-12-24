#!/usr/bin/env python3
"""#1621 S0: compile and run tools/fmc-lanes-core-test.cpp against the real
src/include/fmc_lanes_core.h, then prove the test can fail.

Each mutation rewrites one load-bearing line of the header in a temporary copy
and the fixture must then FAIL (compile or run).  A mutation whose anchor is not
found exactly once is a harness failure, not a pass: a stale anchor would let
the mutation silently test nothing.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'src' / 'include' / 'fmc_lanes_core.h'
FIXTURE = ROOT / 'tools' / 'tests/fmc-lanes-core-test.cpp'

# Mutations of code that only exists on a Darwin host (host_frame_key is a Mach
# VM query and returns 0 elsewhere, and its fixture check is compiled out), so
# on the Linux CI runner they would survive for want of anything to test.
DARWIN_ONLY = {'frame-key-no-offset'}

# name -> (old, new).  Each names the failure it stands for.
MUTATIONS = {
    # A drain that forgets to zero double-counts the next epoch.
    'drain-keeps-cells': ('\t\t\tpc.cells[i] = 0;\n', '\n'),
    # A second pass that skips the same pages as the first drains nothing new.
    'drain-passes-identical': ('((pass == 0) == (vec[k] == 0))', '(vec[k] == 0)'),
    # Without the second pass, a compressed (mincore-absent) page is lost (#1621 S0 L1).
    'drain-no-fallback-pass': ('if (pass == 1 && (!have_vec || sum >= expected))',
                               'if (pass == 1)'),
    # Off-by-one in the header offset loses the first cells of every host page.
    'drain-header-offset': ('(byte_lo - HEADER_BYTES) / 4u', '(byte_lo - HEADER_BYTES) / 4u + 1u'),
    # The 64-bit total must be a separate cell, or the emitted denominator aliases cell 0.
    'total-aliases-cell0': ('return (uint64_t *)((uint8_t *)cells - 8);',
                            'return (uint64_t *)((uint8_t *)cells);'),
    # A split that compares the wrong way reports agreement as a split.
    'split-inverted': ('\tif (s.key == key)\n\t\treturn SPLIT_NONE;', '\tif (s.key != key)\n\t\treturn SPLIT_NONE;'),
    # Forgetting to latch the split makes one page count as many splits.
    'split-no-latch': ('\ts.split = 1;\n\treturn SPLIT_NEW;', '\treturn SPLIT_NEW;'),
    # A new epoch that keeps the old frame reports stale splits.
    'split-epoch-sticky': ('\tif (s.epoch != epoch) {', '\tif (s.epoch == 0) {'),
    # Dropping the in-object offset makes every page of an object one frame.
    'frame-key-no-offset': ('(uint64_t)info.offset + (uint64_t)(want - addr)', '(uint64_t)info.offset'),
    # A BAT mask one bit short matches the wrong block.
    'ibat-mask': ('~(bl << 17) & 0xfffe0000u', '~(bl << 16) & 0xfffe0000u'),
    # The NK-window boundary is #1882's; moving it misfiles low memory.
    'region-nkwin-edge': ('if (page < 0x00eff000u) return REG_LOW;', 'if (page < 0x00f00000u) return REG_LOW;'),
    # The zero rule must require the in-window positive control.
    'zero-rule-no-witness': ('\tif (!witness_ok) return UNMEASURED_NO_WITNESS;\n', '\n'),
    # A zero from an unmeasured lane must never print as 0.
    'count-text-prints-zero': ('if (v == 0 && verdict != MEASURED)', 'if (v == 0 && verdict == MEASURED)'),
    # #1621 S0 lane controls: an anchor that accepts any shift certifies nothing.
    'anchor-low-any-shift': ('cls == CLS_REMAP && pa == page + 0x4000u && (src == SRC_PAGELIST || src == SRC_PTE)',
                             'cls == CLS_REMAP && (src == SRC_PAGELIST || src == SRC_PTE)'),
    # The low domain must stop at the bank table's first gap (0x00bfc000).
    'anchor-low-domain-edge': ('} else if (page < 0x00bfc000u) {', '} else if (page < 0x00eff000u) {'),
    # The arena anchor must be a BAT translation, not any REMAP.
    'anchor-arena-any-src': ('cls == CLS_REMAP && src == SRC_BAT && pa == page - 0x68000000u + 0x00f00000u',
                             'cls == CLS_REMAP && pa == page - 0x68000000u + 0x00f00000u'),
    # A forge page that maps somewhere must contradict, not pass silently.
    'anchor-forge-no-contra': ('\t\tif (cls == CLS_UNMAPPED) *agree |= 1u << ANCHOR_FORGE;\n\t\telse *contra |= 1u << ANCHOR_FORGE;',
                               '\t\tif (cls == CLS_UNMAPPED) *agree |= 1u << ANCHOR_FORGE;'),
    # PTE_PL must compare the frames.
    'anchor-pte-pl-no-compare': ('if (pl_frame == pa) *agree |= 1u << ANCHOR_PTE_PL;',
                                 'if (true) *agree |= 1u << ANCHOR_PTE_PL;'),
    # UNDECIDABLE is missing evidence, never a contradiction.
    'anchor-undecidable-contradicts': ('\tif (cls == CLS_UNDECIDABLE)\n\t\treturn;\n', '\n'),
    # A contradicted anchor must never witness a lane.
    'witness-ignores-contra': ('if (agree[a] > 0 && contra[a] == 0 && (best < 0 || agree[a] > agree[best]))',
                               'if (agree[a] > 0 && (best < 0 || agree[a] > agree[best]))'),
    # The CPU-thread snapshot must count a mismatch, and keep the first.
    'pairsnap-no-mismatch': ('\t\tif (a != b) {\n\t\t\tif (!mismatches)', '\t\tif (false) {\n\t\t\tif (!mismatches)'),
    'pairsnap-keeps-last-bad': ('\t\t\tif (!mismatches) { bad_a = a;', '\t\t\tif (true) { bad_a = a;'),
}


def build_and_run(include_dir: Path, workdir: Path):
    exe = workdir / 'fmctest'
    cc = subprocess.run(['c++', '-std=c++11', '-O1', '-I', str(include_dir), '-o', str(exe),
                         str(FIXTURE)], capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return 'compile', cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return run.returncode, run.stdout + run.stderr


class FmcLanesCoreTest(unittest.TestCase):
    def test_fixture_passes_on_real_header(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = build_and_run(HEADER.parent, Path(d))
            self.assertEqual(rc, 0, out)
            self.assertIn('all checks passed', out)

    def test_every_mutation_is_killed(self):
        text = HEADER.read_text()
        for name, (old, new) in MUTATIONS.items():
            if name in DARWIN_ONLY and sys.platform != 'darwin':
                continue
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
