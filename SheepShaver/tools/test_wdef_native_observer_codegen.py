#!/usr/bin/env python3
"""Guard #2043's exact pre-store witness against a canonical-lane blind spot.

The legacy interpreter-range diagnostic never applied to canonical IJIT. This
test pins both native compiler call sites and the register barrier before the
callback; an owned guest boot remains necessary to establish live coverage.
"""

import unittest
import os
import re
import struct
from pathlib import Path


SOURCE = (Path(__file__).resolve().parents[1] /
          "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
OBSERVER = (Path(__file__).resolve().parents[1] /
            "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


class WdefNativeObserverCodegenTest(unittest.TestCase):
    def test_cdef_native_barriers_and_completed_byte_provenance(self):
        self.assertEqual(SOURCE.count("emit_2043_cdef_instruction(cur_pc,op);"), 2)
        hook = SOURCE.split("static void emit_2043_cdef_instruction", 1)[1]
        hook = hook.split('extern "C" void ppc_2043_pio_instruction', 1)[0]
        self.assertLess(hook.index("if (!decision && !enabled) return;"),
                        hook.index("lazy_flush_cr0();"))
        self.assertLess(hook.index("ra_flush_all();"), hook.index("a64_blr(16);"))
        self.assertIn("ra_reset(); ra_fp_reset();", hook)
        execute = (Path(__file__).resolve().parents[1] /
                   "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
        block = execute.split("uint32_t cdef_auth=0", 1)[1].split("switch (i & 3)", 1)[0]
        self.assertLess(block.index("PPC_CANONICAL_DR1_REQUIRE_COMPLETED"),
                        block.index("result.witness.authenticated()"))
        self.assertLess(block.index("result.load_value"), block.index("ppc_2043_cdef_loaded_byte"))
        self.assertNotIn("pml_live_translate", block)

    @unittest.skipUnless(os.environ.get("NS_CDEF16_RETAINED_T"), "retained T not supplied")
    def test_cdef_controls_match_retained_instructions_and_resource_identity(self):
        # The oracle is retained guest bytes, independently of the observer's
        # state fixture. Proprietary artifacts remain local and optional in CI.
        control = (Path(__file__).resolve().parents[1] /
                   "src/include/ns_2043_cdef_observer.h").read_text()
        controls = [(int(a,16), int(b,16)) for a,b in re.findall(
            r"case 0x([0-9a-f]+)u: return 0x([0-9a-f]+)u", control)]
        self.assertEqual(len(controls),20)
        with open(os.environ["NS_CDEF16_RETAINED_T"],"rb") as ram:
            def word(pa):
                ram.seek(pa)
                return struct.unpack(">I", ram.read(4))[0]
            for ea,opcode in controls:
                if 0x3f8b6000 <= ea < 0x3f8b8000:
                    pa=0x088a4000+(ea-0x3f8b6000)
                else:
                    pa=0x00f6ab00+(ea-0x6806ab00)
                self.assertEqual(word(pa),opcode,hex(ea))
            for pa,opcode in ((0xb43cc,0xb01f0002),(0xb43dc,0xb01f0004),(0xb43ec,0xb01f0006)):
                self.assertEqual(word(pa),opcode)
            self.assertEqual(word(0x43348),0xab6300)
            self.assertEqual(word(0xab6e9a),0x0010ffff)
            self.assertEqual(word(0xab6e9e),0x40683ba3)
            self.assertEqual(word(0xab6ea2),0x4044c)
            self.assertEqual(word(0x4044c),0x72e460)
            tag,extent,back = (word(a) for a in (0x72e454,0x72e458,0x72e45c))
            self.assertEqual(extent-12-(tag&255),0)
            self.assertEqual(back,0x44c)
            self.assertEqual(word(0xfc61ea3),396)
            self.assertEqual(word(0x7e81ea3),0)
            self.assertEqual(word(0xe8b48),0)

    def test_pio_boundaries_follow_actual_execution(self):
        self.assertEqual(SOURCE.count("emit_2043_pio_instruction(cur_pc,op,0);"), 2)
        scalar = SOURCE.split("static bool emit_canonical_scalar_terminator", 1)[1]
        scalar = scalar.split("ppc_jit_aarch64_canonical_shape_epoch", 1)[0]
        self.assertLess(scalar.index("a64_strh_reg(22, 10, 21);"),
                        scalar.index("emit_2043_pio_instruction(pc,op,1);"))
        self.assertLess(scalar.index("emit_2043_pio_instruction(pc,op,1);"),
                        scalar.index("uint32_t *slow = jit_code_ptr;"))
        hook = SOURCE.split("static void emit_2043_pio_instruction", 1)[1]
        hook = hook.split("static void emit_2043_wdef_native_pre_store", 1)[0]
        self.assertLess(hook.index("if (!jit_2043_pio_armed()) return;"),
                        hook.index("lazy_flush_cr0();"))
        self.assertIn("ra_reset();", hook)
        self.assertIn("ra_fp_reset();", hook)
        self.assertIn("if (jit_2043_pio_armed() || jit_2043_cdef_decision_armed()) limit -= 4u * 1024u;", SOURCE)

    def test_cdef_decision_native_gate_and_dispatch(self):
        self.assertIn('getenv("NS_M18_2043_CDEF16_DECISION")', SOURCE)
        hook = SOURCE.split("static void emit_2043_cdef_instruction", 1)[1]
        hook = hook.split('extern "C" void ppc_2043_pio_instruction', 1)[0]
        self.assertIn("ns2043::cdef_decision_opcode(pc)==op", hook)
        self.assertIn("decision && jit_2043_cdef_decision_armed()", hook)
        self.assertIn("lazy_flush_cr0(); ra_flush_all();", hook)
        observer = (Path(__file__).resolve().parents[1] /
                    "src/kpx_cpu/src/cpu/ppc/ppc-2043-cdef-observer.inc").read_text()
        dispatch = observer.split("extern \"C\" void ppc_2043_cdef_instruction", 1)[1]
        self.assertLess(dispatch.index("cdef_decision_instruction(r,pc,op)"),
                        dispatch.index("if (!ns_2043_cdef_armed || s_cdef.capped) return;"))

    def test_pio_exact_read_context_and_refusal_boundaries(self):
        execute = (Path(__file__).resolve().parents[1] /
                   "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
        read = execute.split("static inline bool ppc_data_mmio_read", 1)[1]
        read = read.split("static inline bool ppc_data_mmio_write", 1)[0]
        self.assertLess(read.index("MMIOBusReadResolvedStrict"),
                        read.index("ppc_2043_pio_read_caller"))
        self.assertIn("instruction_pc,ea,msr,width", read)
        self.assertNotIn("ns_m18_guest_pc_ppc", read)
        self.assertIn("ppc_2043_pio_fault(pc(),ea)", execute)

    def test_exact_gate_and_register_barrier(self):
        hook = SOURCE.split("static void emit_2043_wdef_native_pre_store", 1)[1]
        hook = hook.split("/* #2043: sample the Resource Manager", 1)[0]
        self.assertIn("pc != 0x3fa47cfcu", hook)
        self.assertIn('getenv("NS_M18_2043_WDEF_RETURN")', hook)
        self.assertLess(hook.index("if (!enabled) return;"),
                        hook.index("lazy_flush_cr0();"))
        for step in ("lazy_flush_cr0();", "ra_flush_all();",
                     "a64_mov_reg(0, RSTATE);",
                     "&ppc_jit_2043_wdef_native_observe", "a64_blr(16);",
                     "ra_reset();", "ra_fp_reset();"):
            self.assertIn(step, hook)
        self.assertEqual(hook.count("a64_blr(16);"), 1)

    def test_both_compilers_observe_before_word(self):
        # The two compile_one sites are distinct: the second is the canonical
        # VM-on path. A hook in only the legacy loop recreates U's no-coverage.
        call = "emit_2043_wdef_native_pre_store(cur_pc);"
        self.assertEqual(SOURCE.count(call), 2)
        legacy = SOURCE.split("bool compile_one_exits = false;", 1)[0]
        canonical = SOURCE.split("bool all_paths_exit = false;", 1)[0]
        self.assertIn(call, legacy[-1200:])
        self.assertIn(call, canonical[-1200:])
        self.assertLess(legacy.rindex(call), len(legacy))

    def test_empty_rel_header_is_reported_without_using_slack_as_payload(self):
        body = OBSERVER.split("static void ns_2043_wdef_observe", 1)[1]
        body = body.split("static void jit_ring_record_armed", 1)[0]
        for fragment in ("payload - 12u, &rel_tag",
                         "payload - 8u, &rel_extent",
                         "payload - 4u, &rel_backlink",
                         "rel_backlink == handle - syszone",
                         "ns_2043_lowmem_read32(0x2a6u",
                         "rel_extent >= overhead",
                         'logical_size == 0 ? "ZERO"'):
            self.assertIn(fragment, body)
        self.assertIn("rel_status=%s", body)


if __name__ == "__main__":
    unittest.main()
