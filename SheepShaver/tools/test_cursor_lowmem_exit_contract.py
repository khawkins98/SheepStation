#!/usr/bin/env python3
"""Keep #1605's cursor-lowmem receipt in the exact pre-barrier contract."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()


class CursorLowmemExitContractTest(unittest.TestCase):
    def test_enabled_gate_owns_the_exact_pair_before_barrier(self):
        start = MAIN.index('const char *e = getenv("NS_M18_CURSOR_LOWMEM_TRACE")')
        barrier = MAIN.index('ns_register_late_atexit_dumps();', start)
        gate = MAIN[start:barrier]
        expected = 'NS_EXIT_DUMP_EXPECT(ns_m18_cursor_lowmem_report);'
        registered = 'NS_EXIT_DUMP(ns_m18_cursor_lowmem_report);'
        self.assertIn('e && *e && strcmp(e, "0") != 0', gate)
        self.assertIn(expected, gate)
        self.assertIn(registered, gate)
        self.assertLess(gate.index(expected), gate.index(registered))

    def test_no_event_path_refuses_instead_of_rendering_a_zero(self):
        start = MAIN.rindex('static void ns_m18_cursor_lowmem_report(void)')
        body = MAIN[start:MAIN.index('\n}', start) + 2]
        self.assertIn('[CURSOR-LM] NO VALID SAMPLES', body)
        self.assertIn('no conclusion can be drawn', body)


if __name__ == '__main__':
    unittest.main()
