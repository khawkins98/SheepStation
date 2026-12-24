#!/usr/bin/env python3
"""Guard indirect-observer topology that native behavior cannot isolate."""

from pathlib import Path
import unittest

import jit_indirect_profile_gate as gate


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
JIT_SOURCE = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
JIT_ALU_SOURCE = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp"

PROFILE_LINE = (
    "[JIT-INDIRECT-PROFILE] pc=10004000 shape=native opcode=00000000 hits=1 "
    "opcode_mismatch=0 pc_changed=1 fallthrough=0 same_target_ambiguous=0 "
    "mixed_mode_bail=0 ctr_low=1/0/0/0 lr_low=1/0/0/0 "
    "distinct_changed_targets=1 overflow=0\n"
)
UNSEEN_LINE = (
    "[JIT-INDIRECT-PROFILE] pc=10004004 shape=unseen opcode=00000000 hits=0 "
    "opcode_mismatch=0 pc_changed=0 fallthrough=0 same_target_ambiguous=0 "
    "mixed_mode_bail=0 ctr_low=0/0/0/0 lr_low=0/0/0/0 "
    "distinct_changed_targets=0 overflow=0\n"
)
COMPLETE = "NS_TEST_JIT: native execution complete\n"
NATIVE = (
    "[JIT-INDIRECT-PROFILE] armed 2 site(s): 10004000 10004004\n"
    + COMPLETE
    + PROFILE_LINE
    + "[JIT-INDIRECT-TARGET] pc=10004000 rank=1 target=10008000 hits=1\n"
    + UNSEEN_LINE
)
BRIDGE = (
    "[JIT-INDIRECT-PROFILE] armed 1 site(s): 10004008\n"
    + COMPLETE
    + PROFILE_LINE.replace("10004000", "10004008").replace(
        "shape=native opcode=00000000", "shape=bridge opcode=4e800420"
    )
    + "[JIT-INDIRECT-TARGET] pc=10004008 rank=1 target=10008000 hits=1\n"
)


class JitIndirectProfileCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text()
        cls.jit = JIT_SOURCE.read_text()
        cls.jit_alu = JIT_ALU_SOURCE.read_text()

    def find(self, text, needle, start=0):
        try:
            return text.index(needle, start)
        except ValueError:
            self.fail(f"could not find code under test: {needle!r}")

    def require(self, text, needle):
        self.find(text, needle)

    def test_environment_parse_stays_out_of_hot_lookup(self):
        init_start = self.find(
            self.source,
            "static __attribute__((noinline)) void ns_jit_indirect_profile_init_once(",
        )
        lookup_start = self.find(self.source, "ns_jit_indirect_site(uint32 pc_val)", init_start)
        armed_start = self.find(
            self.source, 'extern "C" int ns_jit_indirect_site_armed(', lookup_start
        )
        init = self.source[init_start:lookup_start]
        lookup = self.source[lookup_start:armed_start]
        self.require(init, 'getenv("NS_JIT_INDIRECT_PROFILE")')
        self.assertNotIn("getenv", lookup)
        self.require(lookup, "always_inline")

    def test_native_call_is_compile_time_gated_after_materialization(self):
        bclr_start = self.find(self.jit_alu, "case 16: /* bclr")
        bclr_end = self.find(self.jit_alu, "case 528: /* bcctr", bclr_start)
        bclr = self.jit_alu[bclr_start:bclr_end]
        arm = self.find(bclr, "ns_jit_indirect_site_armed(pc) != 0")
        observe = self.find(bclr, "if (jip_observe) emit_indirect_observe(jit, pc, 0);")
        pc_store = bclr.rindex("a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_PC);", 0, observe)
        flush_cr = bclr.rindex("lazy_flush_cr0(jit);", 0, observe)
        flush_ra = bclr.rindex("ra_flush_all(jit);", 0, observe)
        first_restore = self.find(bclr, "a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);", observe)
        self.assertLess(arm, observe)
        for earlier in (pc_store, flush_cr, flush_ra):
            self.assertLess(earlier, observe)
        self.assertLess(observe, first_restore)
        # #2993 removed the unused link-stack predictor. The live bypasses
        # still must refuse this observer, or they can skip its epilogue.
        ft_start = self.find(bclr, "const bool indirect_ft =")
        ft_end = self.find(bclr, ";", ft_start)
        self.require(bclr[ft_start:ft_end], "!jip_observe")
        lookup_start = self.find(bclr, "jit_indirect_lookup_bclr_kind(pc,")
        lookup_end = self.find(bclr, ");", lookup_start)
        self.require(bclr[lookup_start:lookup_end], "gap_observe || jip_observe ||")

    def test_native_observer_topology_rejects_each_live_bypass_mutant(self):
        start = self.find(self.jit_alu, "case 16: /* bclr")
        end = self.find(self.jit_alu, "case 528: /* bcctr", start)
        bclr = self.jit_alu[start:end]
        mutants = (
            ("not-taken chain", "!gap_observe && !jip_observe &&",
             "!gap_observe && true &&"),
            ("taken lookup",
             "jit_indirect_lookup_bclr_kind(pc,\n\t\t\t    gap_observe || jip_observe ||",
             "jit_indirect_lookup_bclr_kind(pc,\n\t\t\t    gap_observe || false ||"),
        )
        for label, before, after in mutants:
            with self.subTest(bypass=label):
                self.assertEqual(bclr.count(before), 1)
                probe = JitIndirectProfileCase(
                    "test_native_call_is_compile_time_gated_after_materialization"
                )
                probe.source = self.source
                probe.jit = self.jit
                probe.jit_alu = self.jit_alu[:start] + bclr.replace(before, after) + self.jit_alu[end:]
                with self.assertRaises(AssertionError):
                    probe.test_native_call_is_compile_time_gated_after_materialization()

    def test_unarmed_exact_blr_retains_its_short_compiler_path(self):
        """Behavior proves silence; only topology distinguishes two silent paths."""
        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        compile_body = self.jit[compile_start:]
        self.require(
            compile_body,
            "if (op == 0x4E800020 && !ns_jit_indirect_site_armed(cur_pc) &&",
        )

    def test_native_bclr_preserves_mixed_mode_before_masking_target(self):
        """Raw bit 0 is a mode tag; architectural PPC targets clear bits 0 and 1."""
        bclr_start = self.find(self.jit_alu, "case 16: /* bclr")
        bclr_end = self.find(self.jit_alu, "case 528: /* bcctr", bclr_start)
        bclr = self.jit_alu[bclr_start:bclr_end]
        raw_guard = self.find(bclr, "*mm_tbz = 0x36000000")
        target_mask = self.find(bclr, "emit_and_imm32(jit, RTMP2, RTMP2, ~3u, RTMP1)")
        self.assertLess(raw_guard, target_mask)

        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        shortcut_start = self.find(
            self.jit,
            "if (op == 0x4E800020 && !ns_jit_indirect_site_armed(cur_pc) &&",
            compile_start,
        )
        shortcut_end = self.find(
            self.jit, "/* Check if this is a block-terminating opcode */", shortcut_start
        )
        shortcut = self.jit[shortcut_start:shortcut_end]
        raw_guard = self.find(shortcut, "*mm_tbz = 0x36000000")
        target_mask = self.find(shortcut, "emit_and_imm32(jit, RTMP0, RTMP0, ~3u, RTMP1)")
        self.assertLess(raw_guard, target_mask)

    def test_bridge_captures_inputs_before_handler_and_output_after(self):
        method_start = self.find(self.source, "void powerpc_cpu::jit_interp_one(")
        wrapper_start = self.find(
            self.source, 'extern "C" void ppc_jit_interp_one(', method_start
        )
        method = self.source[method_start:wrapper_start]
        capture_ctr = self.find(method, "const uint32 indirect_ctr")
        capture_lr = self.find(method, "const uint32 indirect_lr")
        execute = self.find(method, "ii->execute(this, opcode);")
        record = self.find(method, "ns_jit_indirect_profile_record(", execute)
        self.assertLess(capture_ctr, execute)
        self.assertLess(capture_lr, execute)
        self.assertLess(execute, record)
        self.require(method[record:], "(uint32)pc()")

    def test_live_result_classifier(self):
        gate.verify_control(COMPLETE)
        gate.verify_native(NATIVE)
        gate.verify_bridge(BRIDGE)

    def test_classifier_rejects_dead_or_default_on_observer(self):
        with self.assertRaises(ValueError):
            gate.verify_control(COMPLETE + PROFILE_LINE)
        with self.assertRaises(ValueError):
            gate.verify_native(NATIVE.replace("hits=1", "hits=0", 1))
        with self.assertRaises(ValueError):
            gate.verify_bridge(BRIDGE.replace("shape=bridge", "shape=native"))
        with self.assertRaises(ValueError):
            gate.verify_native(NATIVE.replace(COMPLETE, ""))

    def test_classifier_rejects_malformed_or_truncated_schema(self):
        bad_native = (
            NATIVE.replace("shape=native", "shape=native shape=native"),
            NATIVE + "[JIT-INDIRECT-PROFILE] malformed\n",
            NATIVE + "[JIT-INDIRECT-TARGET] malformed\n",
            NATIVE.replace(UNSEEN_LINE, "[JIT-INDIRECT-PROFILE] pc=10004004 "
                "shape=unseen hits=0 ctr_low=0/0/0/0 lr_low=0/0/0/0\n"),
        )
        for payload in bad_native:
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                gate.verify_native(payload)


if __name__ == "__main__":
    unittest.main()
