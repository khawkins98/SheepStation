"""Contracts for the occurrence-scoped #1148 organic VM Gestalt observer."""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


class VmOrganicGestaltObserverContract(unittest.TestCase):
    def test_is_default_off_bounded_and_postpublish_scoped(self):
        self.assertIn('getenv("NS_M18_VM_ORGANIC_GESTALT")', SOURCE)
        self.assertIn("s_vm_organic_gestalt_frames[4]", SOURCE)
        self.assertIn("s_vm_organic_gestalt_calls <= 2u", SOURCE)
        self.assertIn("ns_m18_vm_postpublish_receipt_postanchor_active()", SOURCE)
        self.assertIn("ns_dr_r24_live(bpc)", SOURCE)
        self.assertEqual(SOURCE.count("ns_vm_organic_gestalt(regs_ptr(),"), 3)

    def test_observes_guest_instruction_without_writing_guest_state(self):
        body = SOURCE.split("static inline void ns_vm_organic_gestalt", 1)[1]
        body = body.split("// ===========================================================================", 1)[0]
        self.assertIn("vm_read_memory_2(pc) != 0xa1adu", body)
        self.assertIn("regs->gpr[8] != 0x766d2020u", body)
        self.assertNotIn("vm_write_memory", body)


if __name__ == "__main__":
    unittest.main()
