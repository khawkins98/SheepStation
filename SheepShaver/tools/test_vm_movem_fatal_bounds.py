#!/usr/bin/env python3
import unittest
import re
from pathlib import Path

SOURCE = (Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()

class VmMovemFatalBoundsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        start = SOURCE.index('extern "C" void ns_m18_vm_movem_fatal_dump')
        cls.body = SOURCE[start : SOURCE.index("\n}\n", start) + 2]
        cls.lo = int(re.search(r"window_lo = (0x[0-9a-f]+)ull", cls.body).group(1), 16)
        cls.hi = int(re.search(r"window_hi = (0x[0-9a-f]+)ull", cls.body).group(1), 16)

    def refuses(self, base, size, emu):
        return (not emu) or self.lo < base or self.hi > base + size

    def test_raw_extents_and_guard(self):
        self.assertEqual(self.body.count("window102b4f78="), 1)
        self.assertEqual(self.body.count("window102b4ef0="), 1)
        self.assertIn("for (unsigned i = 0; i < 40; ++i)", self.body)
        self.assertIn("for (unsigned i = 0; i < 136; ++i)", self.body)
        self.assertGreaterEqual(self.hi, self.lo + 136)
        self.assertGreaterEqual(self.hi, 0x102b4f78 + 40)
        self.assertIn("!ns_m18_natmem_emu_base", self.body)
        pairs = re.findall(r"i < (\d+); \+\+i\)\s*\n.*?ns_m18_natmem_emu_base \+ (0x[0-9a-f]+)u", self.body, re.S)
        self.assertEqual(len(pairs), 3)
        for count, base in pairs:
            self.assertGreaterEqual(self.hi, int(base, 16) + int(count))

    def test_guard_precedes_raw_dereferences(self):
        guard = self.body.index("if (!ns_m18_natmem_emu_base")
        for marker in ("RAMBaseHost +", "ns_m18_natmem_emu_base +"):
            self.assertLess(guard, self.body.index(marker))

    def test_geometry_matrix(self):
        self.assertTrue(self.refuses(0, 0x10000000, True))
        self.assertFalse(self.refuses(0x10000000, 0x10000000, True))
        self.assertTrue(self.refuses(0x10000000, 0x10000000, False))
        self.assertTrue(self.refuses(0x10000000, 0x002b4f80, True))
        self.assertTrue(0x102b4f78 <= 0x10000000 + 0x002b4f80)

if __name__ == "__main__":
    unittest.main()
