#!/usr/bin/env python3
"""Pin #2043's exact Resource Manager native boundary and read-only labels.

These checks establish instrumentation structure, not a live resource lookup.
"""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
JIT = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


class WdefResourceObserverCodegenTest(unittest.TestCase):
    def test_exact_sites_gate_and_barrier(self):
        hook = JIT.split("static void emit_2043_wdef_resource_native_pre_instruction", 1)[1]
        hook = hook.split("/* ---- #1937", 1)[0]
        for site in ("0x3fa47c98u", "0x3fa47ca0u", "0x3f93e8e0u",
                     "0x3f8b67e4u", "0x3f8b6818u", "0x3f8b7154u",
                     "0x3f8b72acu", "0x3f8b73d4u"):
            self.assertIn(site, hook)
        self.assertIn('getenv("NS_M18_2043_WDEF_RESOURCE")', hook)
        self.assertLess(hook.index("if (!enabled) return;"),
                        hook.index("lazy_flush_cr0();"))
        for step in ("lazy_flush_cr0();", "ra_flush_all();",
                     "a64_mov_reg(0, RSTATE);", "emit_load_imm32(1, (int32_t)pc);",
                     "&ppc_jit_2043_wdef_resource_native_observe", "a64_blr(16);",
                     "ra_reset();", "ra_fp_reset();"):
            self.assertIn(step, hook)
        self.assertEqual(hook.count("a64_blr(16);"), 1)

    def test_both_compilers_call_before_instruction(self):
        call = "emit_2043_wdef_resource_native_pre_instruction(cur_pc);"
        self.assertEqual(JIT.count(call), 2)
        for marker in ("bool compile_one_exits = false;",
                       "bool all_paths_exit = false;"):
            before = JIT.split(marker, 1)[0][-500:]
            self.assertIn(call, before)

    def test_phase_local_map_and_handle_receipts(self):
        body = CPU.split("static void ns_2043_wdef_resource_observe", 1)[1]
        body = body.split("static void ns_2043_wdef_observe", 1)[0]
        for fragment in ("!RomCompatIsV0227()", "0x0a5eu", "0x0a60u",
                         "ns_2043_resource_lowmem_read16", "ns_2043_lowmem_read32",
                         "syszone == 0x00040000u", "sys_body + 0x18u",
                         "type_base + 2u + i * 8u", "ref_base + 12u * j",
                         "0x00606e2eu",
                         '"UNREADABLE"', '"MISMATCH"', '"ZERO"',
                         '"PRE"', '"POST"', '"RESLOAD-BRANCH"',
                         '"REF-STORE"', '"ALLOC-REQ"',
                         '"FORK-READ-STATUS"', '"LENGTH-READY"',
                         "pending_match"):
            self.assertIn(fragment, body)
        self.assertNotIn("ns_2043_flat_write", body)


if __name__ == "__main__":
    unittest.main()
