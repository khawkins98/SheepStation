#!/usr/bin/env python3
"""Execute production census arming with stubbed observer dependencies.

This verifies dispatch and resolved prerequisite state, not guest observation or
receipt formatting. The negative control restores the old census-off return.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'
PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
static int s_vm_sel_census_state = -1, s_vm_sel_census_break;
static int s_ui_auth_state = -1, s_dr_arena_hook_armed;   // #2235
static uint64_t s_vm_sel_census_t0_ns;
static uint32_t s_vm_sel_census_break_pc;
static constexpr uint32_t NS_VM_SELECTOR_BRIDGE_PC = 0x6806da44;
static constexpr uint32_t NS_VM_SEL_SILENCE_TICK_MASK = 1023;
struct Census { void clear() {} } s_vm_sel_census, s_vm_sel_census_post;
static int calls[8], states[8];
static void helper(unsigned i) { ++calls[i]; states[i] = s_vm_sel_census_state; }
static void ns_vm_walk_arm() { helper(0); }
static void ns_vm_ret_arm() { helper(1); }
static void ns_vm_trail_arm() { helper(2); }
static void ns_vm_cont_arm() { helper(3); }
static void ns_vm_exec_arm() { helper(4); }
static void ns_ui_auth_arm() {   // #2235: arms from NS_UI_AUTH alone, census or not
    helper(5); const char *e = getenv("NS_UI_AUTH"); s_ui_auth_state = e && !strcmp(e, "1"); }
static void ns_selection_arm(const char *,const char *) { helper(6); }
static void ns_bridge_operand_arm(const char *) { helper(7); }
static void ns_vm_selector_census_summary() {}
'''
MAIN = r'''
int main(int argc, char **argv) {
    assert(argc == 3);
    ns_vm_selector_census_arm();
    ns_vm_selector_census_arm(); // Re-entry must not duplicate initialization.
    for (unsigned i = 0; i < 8; ++i)
        if (calls[i] != 1 || states[i] != atoi(argv[1])) return 42;
    // #2235: the DR-arena hook flag is "census armed, or UI-AUTH armed on its own".
    if (s_dr_arena_hook_armed != atoi(argv[2])) return 43;
    return 0;
}
'''


class CensusArmingTest(unittest.TestCase):
    def run_fixture(self, negative=False):
        source = SOURCE.read_text()
        start = source.index('static void ns_vm_selector_census_arm(void)\n{')
        body = source[start:source.index('\n}\n', start) + 2]
        if negative:
            needle = '\ts_vm_sel_census_state = (e && *e && *e != \'0\') ? 1 : 0;'
            self.assertIn(needle, body)
            body = body.replace(needle, needle + '\n\tif (!s_vm_sel_census_state) return;')
        with tempfile.TemporaryDirectory(prefix='ss-census-arming-') as directory:
            cpp, binary = Path(directory) / 'test.cpp', Path(directory) / 'test'
            cpp.write_text(PRELUDE + body + MAIN)
            compiled = subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(binary)],
                                      capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            results = []
            for value, expected in [(None, 0), ('', 0), ('0', 0), ('1', 1)]:
                for ui_auth in (None, '1'):
                    env = os.environ.copy()
                    env.pop('NS_VM_SELECTOR_CENSUS', None)
                    env.pop('NS_UI_AUTH', None)
                    if value is not None:
                        env['NS_VM_SELECTOR_CENSUS'] = value
                    if ui_auth is not None:
                        env['NS_UI_AUTH'] = ui_auth
                    hook = 1 if (expected or ui_auth) else 0
                    run = subprocess.run([str(binary), str(expected), str(hook)], env=env,
                                         capture_output=True, text=True, timeout=30)
                    results.append(run.returncode)
            return results

    def test_resolves_all_helpers_once_with_census_on_or_off(self):
        # Each census value is run with NS_UI_AUTH unset and =1; the hook flag must
        # be set when the census is on, or when UI-AUTH arms alone (#2235).
        self.assertEqual(self.run_fixture(), [0] * 8)

    def test_old_early_return_is_rejected(self):
        self.assertEqual(self.run_fixture(negative=True), [42] * 6 + [0, 0])

    def test_hook_flag_is_set_on_both_arm_branches(self):
        # Negative control for #2235: without the census-off assignment, a UI-AUTH-only
        # run leaves the hook closed and UI-AUTH would never be called.
        source = SOURCE.read_text()
        needle = '\t\ts_dr_arena_hook_armed = (s_ui_auth_state == 1);'
        self.assertIn(needle, source)
        with tempfile.TemporaryDirectory() as d:
            mutated = Path(d) / 'ppc-cpu.cpp'
            mutated.write_text(source.replace(needle, '\t\t/* removed */'))
            saved = globals()['SOURCE']
            globals()['SOURCE'] = mutated
            try:
                results = self.run_fixture()
            finally:
                globals()['SOURCE'] = saved
        self.assertEqual(results, [0, 43, 0, 43, 0, 43, 0, 0])


if __name__ == '__main__':
    unittest.main()
