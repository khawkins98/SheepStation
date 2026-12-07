"""Contracts for the treatment-symmetric #1148 payload/VM outcome owner."""

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
GLUE = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
STATE = (ROOT / "src/Unix/vm_payload_outcome_state.h").read_text()


class VmPayloadReturnReceiptContract(unittest.TestCase):
    def test_single_owner_arms_after_common_semantic_success(self):
        owner = CPU[CPU.index("static inline void ns_vm_payload_outcome_poll"):
                    CPU.index("#define NS_C5_PTCH_FPRINTF")]
        for token in ("pc != s_c5_ptch_mp + 0x7782u",
                      "s_c5_postinit_semantic_tail.stage != 7u",
                      "!s_c5_postinit_semantic_tail.success",
                      "(uint32_t)r->gpr[8] != 0u",
                      "ns_c5_ptch_content_hash",
                      "s_vm_payload_outcome.arm(e)"):
            self.assertIn(token, owner)
        self.assertNotIn("ns_m18_vm_payload_return_receipt_arm(frame_a6", CPU)
        self.assertEqual(CPU.count("s_vm_payload_outcome.dispatch(e)"), 1)

    def test_semantic_prefix_is_common_and_not_checker_owned(self):
        prefix = CPU[CPU.index("static inline void ns_c5_postinit_semantic_prefix_poll"):
                     CPU.index("static inline void ns_c5_postinit_semantic_tail_poll")]
        self.assertIn("pc == s_c5_ptch_mp + 0x76ccu", prefix)
        self.assertIn("pc == s_c5_ptch_mp + 0x76ecu", prefix)
        self.assertIn("raw_r24 == provider + 0x4cu", prefix)
        self.assertEqual(prefix.count("arm_provider_entry("), 2)
        self.assertEqual(CPU.count("arm_provider_entry("), 2)
        self.assertEqual(CPU.count("s_c5_postinit_semantic_state = 1"), 1)
        self.assertEqual(CPU.count("s_c5_postinit_semantic_state = 2"), 1)

    def test_epilogue_is_content_invocation_and_order_owned(self):
        for token in ("off == 0x78f0u", "raw == 0x78f2u",
                      "off == 0x78f6u", "off == 0x78f8u",
                      "off == 0x6d8cu", "off == 0x6db0u",
                      "off == 0x6db6u", "off == 0x6db8u", "off == 6u",
                      "NS_VM_PAYLOAD_REJECT_STEP_ORDER",
                      "NS_VM_PAYLOAD_REJECT_STEP_MISMATCH"):
            self.assertIn(token, STATE)
        self.assertIn("e.a7 == entry_sp", STATE)
        self.assertIn("e.stack_word == continuation", STATE)

    def test_all_engines_feed_before_component_routing(self):
        self.assertEqual(CPU.count("ns_vm_payload_outcome_poll(regs_ptr()"), 4)
        decode = CPU[CPU.index("const bool c5_initial_receipt ="):
                     CPU.index("} else if (__builtin_expect(ledger_exact_block")]
        self.assertIn("const bool c5_outcome_receipt", decode)
        self.assertIn("ns_vm_payload_outcome_pending()", decode)
        self.assertIn("c5_postinit_receipt || c5_epilogue_receipt ||", decode)
        uncached_start = CPU.rindex("if (ns_dr_r24_live((uint32)pc()))")
        uncached = CPU[uncached_start:CPU.index("#endif", uncached_start)]
        self.assertLess(uncached.index("ns_vm_payload_outcome_poll"),
                        uncached.index("const bool c5_scope"))
        self.assertIn("ns_vm_payload_outcome_pending()", uncached)

    def test_native_dispatch_canonicalizes_and_retains_stack_owner(self):
        dispatch = CPU[CPU.index('extern "C" void ns_m18_vm_payload_outcome_dispatch'):
                       CPU.index("#define NS_C5_PTCH_FPRINTF")]
        self.assertIn("raw_r24 < 2u", dispatch)
        self.assertIn("canonical_pc = raw_r24 - 2u", dispatch)
        self.assertIn("ns_c5_ptch_ram_extent(r1, 4u)", dispatch)
        self.assertIn("ns_c5_ptch_ram_extent(canonical_pc, 2u)", dispatch)
        self.assertIn("e.r1 != entry_sp + 4u", STATE)
        self.assertIn("e.opcode != 0xa1adu", STATE)
        self.assertIn("e.d0 != 0x766d2020u", STATE)

    def test_glue_is_forwarding_seam_not_outcome_authority(self):
        hook = GLUE[GLUE.index('extern "C" void ns_m18_dispatch_trace'):
                    GLUE.index("static int s_vm_payload_return_receipt_enabled")]
        self.assertIn("ns_m18_vm_payload_outcome_dispatch(site_pc", hook)
        self.assertLess(hook.index("ns_m18_vm_payload_outcome_dispatch"),
                        hook.index("ns_m18_vm_payload_return_dispatch"))
        self.assertNotIn('"[C5-PTCH] VM-RESULT', CPU)

    def test_read_only_and_fmap1_is_separate(self):
        owner = CPU[CPU.index("static inline void ns_vm_payload_outcome_poll"):
                    CPU.index("#define NS_C5_PTCH_FPRINTF")]
        for forbidden in ("WriteMac", "vm_write", "set_spcflags",
                          "trigger_exception", "deliver_pending"):
            self.assertNotIn(forbidden, owner)
        self.assertIn("fmap1=SEPARATE-STOPPED-DISK-AUTHORITY", CPU)


if __name__ == "__main__":
    unittest.main()
