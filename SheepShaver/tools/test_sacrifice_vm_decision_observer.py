#!/usr/bin/env python3
"""Focused source contract for the fail-closed Sacrifice VM observer."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
JIT = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()


class SacrificeVmDecisionObserver(unittest.TestCase):
    def test_is_default_off_and_exact_image_relative(self):
        self.assertIn('getenv("NS_SACRIFICE_VM_DECISION")', CPU)
        self.assertIn("pc-0x19f870u", CPU)
        self.assertIn("pc-0x19f980u", CPU)
        self.assertIn("pc-0xaf90u", CPU)
        self.assertIn("pc-0xb040u", CPU)
        self.assertIn("s_sac_vm_base!=base", CPU)

    def test_is_dual_engine_and_ordered_fail_closed(self):
        self.assertIn("engine=JIT", JIT)
        self.assertIn("ppc_sacrifice_vm_decision_hit((uint32)site,0", CPU)
        self.assertIn("s_sac_vm_order_bad=true", CPU)
        self.assertIn("s_sac_vm_events>=32", CPU)
        self.assertIn('strstr(text,"Virtual Memory")', CPU)
        self.assertIn('"vm-prerequisite"', CPU)
        self.assertIn("s_sac_vm_stage!=3", CPU)
        self.assertIn('integrity=%s', CPU)
        self.assertIn('"PASS":"INCONCLUSIVE"', CPU)

    def test_observer_has_no_guest_treatment(self):
        observer = CPU[CPU.index("/* Exact installed-app signatures"):
                       CPU.index("void powerpc_cpu::execute(uint32 entry)")]
        self.assertNotIn("vm_write_memory", observer)
        self.assertNotIn("set_register", observer)
        self.assertNotIn("pc() =", observer)

    def test_jit_helper_is_emitted_only_for_classified_site(self):
        self.assertIn("const int sacrifice_vm_site =", JIT)
        body = JIT[JIT.index("if (sacrifice_vm_site) {"):
                   JIT.index("if (prof_slot) {")]
        self.assertIn("ppc_sacrifice_vm_decision_hit", body)
        self.assertIn("PPCR_GPR(1)", body)
        self.assertIn("PPCR_GPR(3)", body)
        self.assertIn("PPCR_GPR(4)", body)
        self.assertIn("PPCR_LR", body)


if __name__ == "__main__":
    unittest.main()
