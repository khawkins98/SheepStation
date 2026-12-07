#!/usr/bin/env python3
"""Source firewall for the low-perturbation post-VM return ledger."""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


class VmReturnLedgerSourceContract(unittest.TestCase):
    def test_default_off_wrong_arm_and_duplicate_arm(self):
        arm = SOURCE.split(
            'extern "C" void ns_m18_vm_postpublish_receipt_arm', 1
        )[1].split(
            'extern "C" void ns_m18_vm_postpublish_receipt_entry', 1
        )[0]
        self.assertIn('getenv("NS_M18_VM_RETURN_LEDGER")', arm)
        self.assertIn('e && strcmp(e, "1") == 0 ? 1 : 0', arm)
        self.assertIn("s_vm_return_ledger_state == 0", arm)
        self.assertIn("next_pc == 0x00f18a4cu", arm)
        self.assertIn("ns_m18_vm_shadow_active_flag != 0", arm)
        self.assertLess(
            arm.index("s_vm_return_ledger_state = 1"),
            arm.index("ns_vm_postpublish_receipt_enabled_now()"),
        )

    def test_hot_path_is_fixed_storage_only(self):
        hot = SOURCE.split(
            "static NS_VM_RL_ALWAYS_INLINE bool ns_vm_return_ledger_append", 1
        )[1].split("#undef NS_VM_RL_ALWAYS_INLINE", 1)[0]
        self.assertIn("kVmReturnLedgerCap = 8", SOURCE)
        self.assertIn("s_vm_return_ledger_count >= kVmReturnLedgerCap", hot)
        self.assertIn("++s_vm_return_ledger_dropped", hot)
        self.assertIn("__attribute__((always_inline))", SOURCE)
        for forbidden in (
            "fprintf(", "fflush(", "getenv(", "atexit(", "vm_read_memory",
            "vm_write_memory", "pml_translate", "malloc(", "new ", "mutex",
            "clock_gettime", "mach_absolute_time",
        ):
            self.assertNotIn(forbidden, hot)

    def test_return_boundary_and_continuations_are_candid(self):
        hot = SOURCE.split(
            "static NS_VM_RL_ALWAYS_INLINE void ns_vm_return_ledger_entry", 1
        )[1].split("#undef NS_VM_RL_ALWAYS_INLINE", 1)[0]
        for pc in ("0x00f2391cu", "0x00f18c2cu", "0x00f187bcu", "0x00f12cb0u"):
            self.assertIn(pc, hot)
        self.assertIn("entry_pc != 0x00f18c28u || exit_pc != 0x00f2391cu", hot)
        self.assertIn("!(s_vm_return_ledger_seen & (1u << 0))", hot)
        self.assertIn("entry_pc <= 0x00f23984u", hot)
        self.assertIn("0x00f23984ull < end", hot)
        self.assertIn(
            "exit_pc == 0x00f18c2cu && (uint32_t)r->lr == 0x00f18c2cu",
            hot,
        )
        self.assertNotIn("0x1f7fbb40", hot)  # QEMU heap identity is not portable.
        for scheduler_pc in (
            "0x00f242a8u", "0x00f23e4cu", "0x00f23ed8u", "0x00f24394u",
            "0x00f24524u",
        ):
            self.assertNotIn(scheduler_pc, hot)
        self.assertIn("if (!(s_vm_return_ledger_seen & (1u << 5))) return;", hot)
        self.assertIn("if (!(s_vm_return_ledger_seen & (1u << 1))) return;", hot)
        self.assertIn("if (!(s_vm_return_ledger_seen & (1u << 2))) return;", hot)

        # Source-only truth table for the exact dynamic BLR ownership contract:
        # neither an alternate next PC nor a mismatched live LR can pass.
        owns_return = lambda next_pc, lr: next_pc == 0x00F18C2C and lr == 0x00F18C2C
        self.assertTrue(owns_return(0x00F18C2C, 0x00F18C2C))
        self.assertFalse(owns_return(0x00F18C30, 0x00F18C2C))
        self.assertFalse(owns_return(0x00F18C2C, 0x00F18C30))

    def test_records_after_execution_and_prints_only_at_exit(self):
        canonical = SOURCE.split("do_instruction_jit:", 1)[1].split(
            "do_interpret:", 1
        )[0]
        native = "((ppc_jit_entry_fn)(void *)compiled.block.code)(regs_ptr());"
        post = "ns_vm_return_ledger_post_block(regs_ptr(), fetch_pc, (uint32)pc(),"
        self.assertLess(canonical.index(native), canonical.index(post))
        self.assertLess(
            canonical.index(post),
            canonical.index("ns_m18_vm_postpublish_receipt_exit(fetch_pc"),
        )
        summary = SOURCE.split("static void ns_vm_return_ledger_summary()\n{", 1)[1].split(
            'extern "C" void ns_m18_vm_postpublish_scheduler_transition', 1
        )[0]
        self.assertIn("[NW-VM-RETURN-LEDGER]", summary)
        self.assertIn("crash-without-summary=UNMEASURED", summary)
        self.assertIn("entry-absence=INCONCLUSIVE(interior-or-not-reached)", summary)
        self.assertIn("restore-return-proven=%u", summary)
        for overclaim in ("MakeUnready", "MakeReady", "dispatch", "RFI", "resume"):
            self.assertNotIn(overclaim, summary)
        self.assertEqual(SOURCE.count('atexit(ns_vm_return_ledger_summary);'), 1)


if __name__ == "__main__":
    unittest.main()
