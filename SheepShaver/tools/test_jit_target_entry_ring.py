#!/usr/bin/env python3
"""Offline contract for the bounded late-installer JIT entry witness."""

from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
JIT = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
GLUE = ROOT / "src/kpx_cpu/sheepshaver_glue.cpp"
INCLUDE = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64"


class EntryRingTest(unittest.TestCase):
    def test_wrap_retains_latest_entries_in_order_without_heap(self):
        source = r'''
#include "jit-target-entry-ring.hpp"
#include <cassert>
int main() {
    jit_target_entry_ring ring;
    assert(ring.size() == 0 && ring.overwritten() == 0);
    for (unsigned i = 0; i < 20; ++i)
        ring.append({i, 0xe9e90000u + i, 0x5011167cu, i + 1, i + 2});
    assert(ring.total() == 20 && ring.size() == 16);
    assert(ring.overwritten() == 4);
    for (unsigned i = 0; i < 16; ++i) {
        const auto row = ring.at(i);
        assert(row.pc == i + 4);
        assert(row.r3 == 0xe9e90004u + i);
        assert(row.lr == 0x5011167cu);
        assert(row.r1 == i + 5 && row.r2 == i + 6);
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "ring.cpp"
            exe = Path(tmp) / "ring"
            cpp.write_text(source)
            subprocess.run(
                ["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-I", str(INCLUDE),
                 str(cpp), "-o", str(exe)], check=True, capture_output=True, text=True, timeout=120,
            )
            subprocess.run([str(exe)], check=True, capture_output=True, text=True, timeout=30)

    def test_default_off_entry_capture_and_fault_join(self):
        jit = JIT.read_text()
        glue = GLUE.read_text()
        self.assertIn('getenv("NS_JIT_TARGET_WORDS_ENTRY_RING")', jit)
        self.assertIn('strcmp(entry_ring, "1") == 0', jit)
        entry = jit.index('jit_target_words_entry_ring.append({pc, r3, lr, r1, r2});')
        quiet = jit.index('if (jit_target_words_quiet)\n\t\treturn;', entry)
        self.assertLess(entry, quiet, "quiet mode must still retain the fatal witness")
        fatal = jit.index('void ppc_jit_aarch64_target_entry_fatal_dump(FILE *stream)')
        self.assertIn('if (!jit_target_words_entry_ring_enabled) return;', jit[fatal:fatal + 200])
        self.assertNotIn('vm_read_memory', jit[fatal:jit.index('/* ----', fatal)])
        self.assertIn('jit_target_words_matches == 1 && !jit_target_words_match_overflow && size', jit)
        match = jit[jit.index('bool known = false;', jit.index('if (jit_target_words_enabled)',
                                                       jit.index('bool ppc_jit_aarch64_compile('))):]
        self.assertLess(match.index('known |= jit_target_words_match_pcs[i] == pc;'),
                        match.index('if (!known) {'))
        self.assertLess(match.index('if (!known) {'),
                        match.index('jit_target_words_matches++;'))
        native = glue[glue.index('if (fault_in_jit) {', glue.index('const bool fault_in_jit')):
                      glue.index('/* #1884: name a fatal fault')]
        self.assertIn('ppc_jit_aarch64_fatal_map_dump((const void *)fault_pc, stderr);', native)
        self.assertIn('ppc_jit_aarch64_target_entry_fatal_dump(stderr);', native)

    def test_classified_interpreter_fetch_retains_ring_at_fatal_seam(self):
        glue = GLUE.read_text()
        start = glue.index('if (guest_fetch_fault_is_pc_fetch(')
        opening = glue.index('{', start)
        depth = 1
        closing = opening + 1
        while depth:
            depth += (glue[closing] == '{') - (glue[closing] == '}')
            closing += 1
        classified = glue[opening:closing]
        self.assertIn('[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch', classified)
        self.assertEqual(classified.count('ppc_jit_aarch64_target_entry_fatal_dump(stderr);'), 1)
        self.assertLess(classified.index('[GUEST-FETCH-FAULT] FATAL'),
                        classified.index('ppc_jit_aarch64_target_entry_fatal_dump(stderr);'))
        self.assertIn('#if defined(USE_AARCH64_JIT) && defined(__aarch64__)\n'
                      '\t\t\t/* #2107:', classified)
        self.assertIn('reads no guest memory and is silent unless explicitly armed', classified)
        self.assertEqual(glue.count('ppc_jit_aarch64_target_entry_fatal_dump(stderr);'), 2)


if __name__ == "__main__":
    unittest.main()
