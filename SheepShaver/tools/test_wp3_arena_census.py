#!/usr/bin/env python3
"""Bounds and direction controls for WP3's planned native-attempt census.

These controls do not exercise emitted JIT code or prove live coverage.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
INCLUDE = ROOT / 'src/include'
SOURCE = r'''
#include "ns_wp3_arena_census.h"
int main() {
    NsWp3ArenaCensus c = {};
    ns_wp3_arena_note(c, 0x68feffff, 1, false);  // below window
    ns_wp3_arena_note(c, 0x68feffff, 2, false);  // crosses its lower edge
    ns_wp3_arena_note(c, 0x68ffefff, 2, true);   // crosses EDP lower edge
    ns_wp3_arena_note(c, 0x68ffffff, 32, true);   // crosses upper edge
    ns_wp3_arena_note(c, 0x69000000, 1, true);   // above window
    ns_wp3_arena_note(c, 0xffffffff, 32, false); // wraps 32-bit space
    ns_wp3_arena_note(c, 0x68fff000, 0, false);  // invalid width is not a hit
    return !(c.attempts[0] == 3 && c.attempts[1] == 3 &&
             c.forge_window[0] == 1 && c.forge_window[1] == 2 &&
             c.edp_page[0] == 0 && c.edp_page[1] == 2);
}
'''

@unittest.skipIf(shutil.which('c++') is None, 'no C++ compiler')
class ArenaCensusBounds(unittest.TestCase):
    def test_access_bounds_and_directions(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'test.cpp').write_text(SOURCE)
            subprocess.run(['c++', '-std=c++14', '-Wall', '-Werror', '-I', str(INCLUDE),
                            str(root / 'test.cpp'), '-o', str(root / 'test')], check=True, timeout=120)
            subprocess.run([str(root / 'test')], check=True, timeout=30)

class ArenaCensusWiring(unittest.TestCase):
    def test_observes_before_translation_split_and_in_canonical_direct_arm(self):
        jit_dir = ROOT / 'src/kpx_cpu/src/cpu/jit/aarch64'
        mem_text = (jit_dir / 'ppc-jit-mem.cpp').read_text()
        canon_text = (jit_dir / 'ppc-jit-canonical.cpp').read_text()
        common = mem_text.split('void emit_shadow_base(', 1)[1].split('\n}', 1)[0]
        self.assertLess(common.index('emit_wp3_arena_attempt('), common.index('emit_xlate_fast_hit('))
        canonical = canon_text.split('static bool emit_canonical_scalar_terminator(', 1)[1]
        direct = canonical.split('uint32_t *access = jit.emit.code_ptr;', 1)[1].split('uint32_t *slow =', 1)[0]
        self.assertIn('emit_wp3_arena_attempt(jit, 21, width, write, pc, true)', direct)

if __name__ == '__main__':
    unittest.main()
