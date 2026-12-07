#!/usr/bin/env python3
"""Keep #1605's VM-VERIFY receipt in the pre-barrier identity contract."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
HEADER = (ROOT / "src/include/vm_page_census.h").read_text()


class VmVerifyExitContractTest(unittest.TestCase):
    def test_main_registers_requested_verify_before_barrier(self):
        self.assertIn('#include "vm_page_census.h"', MAIN)
        start = MAIN.index('if (!init_sdl())')
        barrier = MAIN.index('ns_register_late_atexit_dumps();', start)
        pre_barrier = MAIN[start:barrier]
        self.assertIn('if (getenv("NS_PML_VERIFY_IDENTITY"))', pre_barrier)
        self.assertIn('ns_vm_verify_expect_and_register_standalone();', pre_barrier)

    def test_exact_pair_is_owned_by_prebarrier_wrapper(self):
        start = CPU.index('extern "C" void ns_vm_verify_expect_and_register_standalone(void)')
        body = CPU[start:CPU.index('\n}', start) + 2]
        self.assertIn('NS_EXIT_DUMP_EXPECT(ns_vm_verify_standalone_atexit)', body)
        self.assertIn('ns_vm_verify_register_standalone_once()', body)
        self.assertLess(body.index('NS_EXIT_DUMP_EXPECT'),
                        body.index('ns_vm_verify_register_standalone_once()'))
        self.assertIn('ns_vm_verify_expect_and_register_standalone', HEADER)

    def test_report_still_refuses_an_unreached_measurement_lane(self):
        self.assertIn('[VM-CENSUS VERIFY] NOT ARMED (or the IDENTITY branch never ran)', CPU)


if __name__ == '__main__':
    unittest.main()
