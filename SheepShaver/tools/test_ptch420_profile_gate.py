"""Source contract for profile-scoped ptch 420 resource mutations."""

import unittest
from pathlib import Path


SOURCE = (
    Path(__file__).resolve().parents[1] / "src" / "rsrc_patches.cpp"
).read_text()


class Ptch420ProfileGateContract(unittest.TestCase):
    def test_newworld_skips_the_complete_legacy_mutation_family(self):
        arm = SOURCE.split("id == 420", 1)[1].split("id == 16", 1)[0]
        gate = arm.index("if (MachineProfileIsNewWorld())")
        legacy = arm.index("size >>= 1")
        self.assertLess(gate, legacy)
        self.assertIn("ptch 420 VM-disable mutations SKIPPED", arm[:legacy])
        self.assertIn("} else {", arm[gate:legacy])

    def test_legacy_patterns_and_mutations_remain_intact(self):
        arm = SOURCE.split("id == 420", 1)[1].split("id == 16", 1)[0]
        for pattern in ("0xfef6", "0xfecc"):
            self.assertIn(pattern, arm)
        self.assertEqual(arm.count("p[8] = htons(M68K_NOP)"), 3)
        self.assertEqual(arm.count("p[15] = htons(M68K_NOP)"), 2)
        self.assertIn("p[11] = htons(M68K_NOP)", arm)

    def test_newworld_range_adapter_is_relocated_ram_only(self):
        arm = SOURCE.split("id == 420", 1)[1].split("id == 16", 1)[0]
        relocated = arm.index("if (range_adapters == 1 && RAMBase != 0)")
        mutation = arm.index("*range_adapter = htons(M68K_EMUL_OP_FIX_MEMTOP)")
        adapter_arm = arm.index("ns_nw_vm_range_adapter_arm", mutation)
        physical_zero = arm.index("else if (range_adapters == 1)", adapter_arm)
        self.assertLess(relocated, mutation)
        self.assertLess(mutation, adapter_arm)
        self.assertLess(adapter_arm, physical_zero)
        self.assertIn("mode=relocated opcode=fe4a armed=1", arm[relocated:physical_zero])
        self.assertIn("mode=physical-zero-organic opcode=2f04 armed=0",
                      arm[physical_zero:])


if __name__ == "__main__":
    unittest.main()
