#!/usr/bin/env python3
"""#1621 S3 PR1 (NS_M18_XLATE): source-shape guards for the default-off wiring.

What this pins, and why each matters:
  * tlbie/tlbia/tlbsync are decoded with the PEM extended opcodes, with the same
    CFLOW_TRAP flow the "invalid" entry has (same decode-cache block ends), and
    each executor's FIRST action when XLATE is unarmed is the named no-op
    (ns_tlb_unarmed_nop; increment_pc(4); return).  #2927 replaced the earlier
    execute_illegal(opcode) fall-back: the guest-visible effect (skip the word)
    is unchanged, but the ops no longer count as illegal and no longer abort
    under ignoreillegal=false.
  * No other primary-31 X-form entry already owns those extended opcodes.
  * Every pml_live_notify_* gate the plan names also opens for XLATE, and every
    SR/SDR1/BAT write site flushes the software TLB.
  * The interpreter's granted-access serve sits at the TOP of
    ppc_data_shadow_address (before every EA-keyed route), and the data check
    sits in ppc_data_needs_canonical_dr1 before the admission verdicts.

What this does NOT establish: that any of it runs, or is correct at runtime.
It is a token/ordering guard over source, like test_guest_instruction_mmu_scope.
The library itself is tested by src/machine/test_guest_tlb; the S1a coupling
rule by test_s1_lowmem_core.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
PPC = ROOT / "src/kpx_cpu/src/cpu/ppc"


def _body(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for pos in range(brace, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                return text[start:pos + 1]
    raise AssertionError(f"unterminated {signature}")


class XlateS3Pr1Wiring(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.decode = (PPC / "ppc-decode.cpp").read_text(encoding="utf-8")
        cls.execute = (PPC / "ppc-execute.cpp").read_text(encoding="utf-8")
        cls.instructions = (PPC / "ppc-instructions.hpp").read_text(encoding="utf-8")

    def entry(self, mnemonic: str) -> str:
        match = re.search(r'\{ "' + mnemonic + r'",\s*\n(.*?)\n\t\},', self.decode, re.S)
        self.assertIsNotNone(match, f"no decode entry for {mnemonic}")
        return match.group(1)

    def test_tlb_ops_decode_with_pem_xo_and_invalid_flow(self):
        invalid = self.entry("invalid")
        self.assertIn("CFLOW_TRAP", invalid)
        for mnemonic, xo, enum in (("tlbie", 306, "TLBIE"), ("tlbia", 370, "TLBIA"),
                                   ("tlbsync", 566, "TLBSYNC")):
            with self.subTest(mnemonic=mnemonic):
                body = self.entry(mnemonic)
                self.assertIn(f"EXECUTE_0({mnemonic})", body)
                self.assertIn(f"PPC_I({enum})", body)
                self.assertIn(f"X_form, 31, {xo}, CFLOW_TRAP", body)
                self.assertIn(f"PPC_I({enum}),", self.instructions)

    def test_no_other_x_form_31_entry_owns_those_xos(self):
        owners = re.findall(r'\{ "([a-z.]+)",[^{}]*?X_form, 31, (306|370|566),', self.decode, re.S)
        self.assertEqual(sorted(owners), [("tlbia", "370"), ("tlbie", "306"), ("tlbsync", "566")])

    def test_unarmed_executors_are_the_named_noop(self):
        for name in ("tlbie", "tlbia", "tlbsync"):
            with self.subTest(name=name):
                body = _body(self.execute, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                code = re.sub(r"//[^\n]*", " ", re.sub(r"/\*.*?\*/", " ", body, flags=re.S))
                first = code[code.index("{") + 1:].lstrip()
                # #3117: the opt-in privileged-instruction gate may come first (a 7400 checks
                # privilege before the instruction does anything). For tlbie/tlbia, flushing
                # a pending deferred icbi range and clearing lwarx reserve_valid precede the
                # unarmed no-op; nothing else may.
                gate = "NS_WP4_PRIVILEGED_GATE(opcode);"
                if first.startswith(gate):
                    first = first[len(gate):].lstrip()
                if name in ("tlbie", "tlbia"):
                    m_pre = re.match(
                        r"if \(__builtin_expect\(cache_range\.start != cache_range\.end, false\)\)\s*"
                        r"execute_invalidate_cache_range\(\(uint32\)pc\(\), 1\);\s*"
                        r"regs\(\)\.reserve_valid = 0;\s*",
                        first, re.S)
                    if m_pre:
                        first = first[m_pre.end():]
                arm = re.match(r"if \(__builtin_expect\(ns_xlate_armed == 0, 1\)\) \{(.*?)\n\t\}",
                               first, re.S)
                self.assertIsNotNone(arm, first[:160])
                steps = [t.strip() for t in arm.group(1).split(";") if t.strip()]
                self.assertEqual(steps, ["ns_tlb_unarmed_nop()", "ns_ct_illegal_nop(opcode, pc())",
                                         "increment_pc(4)", "return"])
                self.assertNotIn("execute_illegal", code)

    def test_pml_gates_open_for_xlate_and_mapping_writes_flush(self):
        # Main's sdr1 gate became a `caller_notify` boolean (terminated by `;`), and main added
        # a sixth, BAT-arena gate after the BAT notify that deliberately stays XLATE-free
        # ("broadening it would remap executing code during a DBAT update").
        gates = re.findall(r"guest_isi_live_route_requested\(\)( \|\|\n\s*ns_xlate_requested)?[);]",
                           self.execute)
        self.assertEqual(len(gates), 7,
                         "msr, mtsr, mtsrin, sdr1, bat notify gates + bat-arena gate + "
                         "swap_register_bank (#334), in source order")
        self.assertTrue(all(g for g in gates[:5]), "every pml_live_notify gate must include XLATE")
        self.assertFalse(gates[5], "the BAT shadow-arena activation gate must not widen to XLATE")
        # #334: the bank swap writes SR, BAT, SDR1 and MSR at once, so it is held to the same
        # rules: notify under XLATE too, flush, and leave the BAT shadow arena alone.
        self.assertTrue(gates[6], "swap_register_bank's notify gate must include XLATE")
        swap = _body(self.execute, "bool powerpc_cpu::swap_register_bank(")
        for call in ("pml_live_notify_sr(i, r.sr[i]);", "pml_live_notify_bat(528u + i, r.bat[i]);",
                     "pml_live_notify_sdr1(r.sdr1);", "set_msr_architectural(r.msr,",
                     'ns_xlate_flush(only_segments ? "mtsr" : "bank-swap");'):
            self.assertIn(call, swap)
        self.assertNotIn("ns_m18_bat_arena_notify_bat", swap)
        # The latch deliberately admits only the process-latched PagedMmuEnabled
        # subset; its behavioral fixture exercises changing runtime routes.
        for name, arg in (("mtsr", "mtsr_idx"), ("mtsrin", "mtsrin_idx")):
            with self.subTest(name=name):
                body = _body(self.execute, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                self.assertIn(f"ns_xlate_flush_segment({arg});", body)
        self.assertEqual(self.execute.count('ns_xlate_flush("mtsdr1");'), 1)
        self.assertEqual(self.execute.count('ns_xlate_flush_bat(is_dbat, old_batu, new_batu);'), 1)
        glue = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text(encoding="utf-8")
        self.assertEqual(glue.count('ns_xlate_flush("host-bat");'), 1)

    def test_granted_serve_precedes_every_ea_keyed_route(self):
        body = _body(self.execute, "static inline uint8 *ppc_data_shadow_address(")
        serve = body.index("ns_xlate_served(instruction_pc, msr, ea, width)")
        for later in ("ns_edp_redirect_offset(ea, width)",
                      "ns_s1_low_armed", "NsVmArenaInstructionPc(instruction_pc)"):
            self.assertLess(serve, body.index(later), later)

    def test_data_check_precedes_admission(self):
        body = _body(self.execute, "static inline bool ppc_data_needs_canonical_dr1(")
        check = body.index("ns_xlate_data_check(instruction_pc, msr, ea, width,")
        self.assertLess(body.index("ns_lmwo_hook_ppc(NS_LMWO_AGENT_DR0_INTERP"), check)
        self.assertLess(check, body.index("const bool production_shape_active"))
        self.assertLess(check, body.index("VmDataRealmClassify(request)"))


class XlateS3DecodeCacheWiring(unittest.TestCase):
    """#1621 S3: the translation-safe decode cache (ppc-cpu.cpp ns_xlate_dcache_gate).

    Pins, as source shape only: no blanket IR=1 divert survives; the two reuse sites
    (pdi_execute and the block-to-block edge) and the decode site each call the gate;
    a mapping change sets the pending whole-cache invalidation; the cached executor
    stops at a precise DSI while XLATE is armed; and the uncached lane rejoins the
    dispatcher after one instruction instead of staying uncached while IR=1.
    NOT established: that the gate is reached at runtime, or that blocks are exact.
    """

    @classmethod
    def setUpClass(cls):
        cls.cpu = (PPC / "ppc-cpu.cpp").read_text(encoding="utf-8")
        cls.execute = (PPC / "ppc-execute.cpp").read_text(encoding="utf-8")

    def test_no_blanket_ir1_divert(self):
        self.assertNotIn("ns_xlate_fetch_divert", self.cpu)
        self.assertNotIn("(ns_xlate_armed != 0 && (regs().msr & 0x20u) != 0)", self.cpu)

    def test_gate_at_decode_and_both_reuse_sites(self):
        self.assertEqual(self.cpu.count("ns_xlate_dcache_gate(NULL, &xl_mode, &xl_pa)"), 1)
        self.assertEqual(self.cpu.count("ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa)"), 3)
        pdi = self.cpu.index("\t\t  pdi_execute:")
        skip_jit = self.cpu.index("\t\t  skip_jit:")
        edge = self.cpu.index("if ((block_pc != pc() || spcflags_ran) && ((bi = my_block_cache.find(pc())) == NULL))")
        first_reuse = self.cpu.index("ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa)")
        second_reuse = self.cpu.index("ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa)", first_reuse + 1)
        third_reuse = self.cpu.index("ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa)", second_reuse + 1)
        self.assertLess(pdi, first_reuse)
        self.assertLess(first_reuse, skip_jit)
        self.assertLess(skip_jit, second_reuse)
        self.assertLess(second_reuse, edge)
        self.assertLess(edge, third_reuse)

    def test_pending_invalidation_set_by_every_mapping_change(self):
        flush = _body(self.execute, 'extern "C" void ns_xlate_flush(const char *why)')
        self.assertIn("ns_xlate_dcache_flush_pending |= 1u;", flush)
        flush_seg = _body(self.execute, 'extern "C" void ns_xlate_flush_segment(uint32_t sr_idx)')
        self.assertIn("ns_xlate_dcache_flush_pending |= 1u;", flush_seg)
        flush_bat = _body(self.execute, 'extern "C" void ns_xlate_flush_bat(bool is_dbat, uint32_t old_batu, uint32_t new_batu)')
        self.assertIn("ns_xlate_dcache_flush_pending |= 1u;", flush_bat)
        for name, bit in (("tlbie", "2u"), ("tlbia", "1u")):
            with self.subTest(name=name):
                body = _body(self.execute, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                self.assertIn(f"ns_xlate_dcache_flush_pending |= {bit};", body)
        gate = _body(self.cpu, "int powerpc_cpu::ns_xlate_dcache_gate(")
        self.assertLess(gate.index("invalidate_cache();"), gate.index("ns_xl_expected_key("))

    def test_cached_executor_stops_at_precise_dsi_when_armed(self):
        self.assertEqual(self.cpu.count("ns_xlate_armed != 0 ||"), 3)


if __name__ == "__main__":
    unittest.main()
