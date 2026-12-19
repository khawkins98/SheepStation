#!/usr/bin/env python3
"""Source-contract gate for the VM-active AArch64 correctness deopt."""

from pathlib import Path
import re
import unittest


SRC = Path(__file__).parents[1] / "src"
SOURCE = (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
POLICY = (SRC / "include/ppc_legacy_jit_data_policy.h").read_text()


def classifier_source():
    start = POLICY.index("bool NsPpcOpcodeHasArchitecturalDataAccess(")
    return POLICY[start:POLICY.index("bool NsPpcLegacyJitDataMustDeopt(", start)]


class VmJitCorrectnessDeoptTest(unittest.TestCase):
    def test_active_memory_opcode_uses_inline_interpreter_barrier(self):
        body = SOURCE[SOURCE.index("bool ppc_jit_aarch64_compile("):]
        guard = body.index("const bool vm_data_deopt = NsPpcLegacyJitDataMustDeopt(")
        compile_one = body.index("vm_data_deopt || !compile_one(op, cur_pc, &compile_one_exits,")
        inline_interp = body.index("emit_inline_interp_call(op, cur_pc,", compile_one)
        self.assertIn("vm_data_deopt ? JIT_EXIT_WHY_VM_DEOPT", body[inline_interp:inline_interp + 160])
        self.assertLess(guard, compile_one)
        self.assertLess(compile_one, inline_interp)

    def test_immediate_memory_primary_opcodes_are_covered(self):
        helper = classifier_source()
        self.assertIn("opc >= 32u && opc <= 58u", helper)
        self.assertRegex(helper, re.compile(r"opc\s*==\s*62u"))

    def test_indexed_atomic_and_cache_zero_forms_are_covered(self):
        helper = classifier_source()
        for xo in (20, 23, 84, 150, 151, 214, 343, 1014):
            self.assertRegex(helper, rf"(?:case\s+{xo}:|\b{xo}u\b)")

    def test_vector_memory_is_xo31_not_altivec_primary4(self):
        helper = classifier_source()
        self.assertNotIn("opc == 4u", helper)
        for xo in (7, 39, 71, 103, 135, 167, 199, 231, 359, 487):
            self.assertRegex(helper, rf"case\s+{xo}:")

    def test_non_memory_blocks_are_not_unconditionally_rejected(self):
        helper = classifier_source()
        self.assertIn("if (opc != 31u)\n\t\treturn false;", helper)

    def test_arena_emulator_preserves_shadow_exceptions(self):
        body = SOURCE[SOURCE.index("const bool arena_emulator ="):]
        body = body[:body.index("vm_data_deopt || !compile_one(")]
        self.assertIn("cur_pc >= NS_M18_ARENA_LO", body)
        self.assertIn("cur_pc < NS_M18_ARENA_HI", body)
        self.assertIn("shadow_active, subpage_shadow, arena_emulator, op", body)
        self.assertIn("NsPpcLegacyJitArenaHostAliasDataMustDeopt(", body)
        self.assertIn("shadow_active && (!arena_instruction || subpage_shadow)", POLICY)
        self.assertIn("postpublish_arena_jit && NsPpcOpcodeHasArchitecturalDataAccess(op)", POLICY)


if __name__ == "__main__":
    unittest.main()
