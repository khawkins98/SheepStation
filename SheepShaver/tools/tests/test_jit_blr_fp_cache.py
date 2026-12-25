#!/usr/bin/env python3
"""Every AArch64 JIT call into C must leave the FP register cache coherent.

The JIT caches PPC FPRs in V16-V23 (ra_fp_*). AAPCS64 treats those registers
as caller-saved, so a BLR into C may overwrite them. Two things can go wrong:

- codegen continues after the call and reads a clobbered cached FPR; or
- a later flush (including the one in a block epilogue) stores a clobbered
  cached FPR back over the guest's FPR.

So each call site must either store dirty FPRs before the call and drop the
FP cache after it (ra_flush_all()/ra_fp_flush_all() then ra_fp_reset()),
preserve Q16-Q23 across the call, run before the block-start ra_fp_reset(),
or never return. #3474 and #3479 each fixed one site that did none of these.

This test classifies every BLR site in ppc-jit.cpp, both a64_blr() and raw
0xD63F... encodings, by (enclosing function, callee). A new call site fails
here until someone decides which case it is. Direct BL calls are not scanned.
There are two: patched MMIO thunk sites target lay_mmio_thunk, which saves
Q16-Q31 itself, and emit_ilk_ram_site BLs to s_ilk_ram_stub when it is in
range, the same stub its classified raw BLR reaches. Both are listed below.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
JIT = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
JIT_FILES = [
    JIT.with_name("ppc-jit.cpp"),
    JIT.with_name("ppc-jit-alu.cpp"),
    JIT.with_name("ppc-jit-branches.cpp"),
    JIT.with_name("ppc-jit-canonical.cpp"),
    JIT.with_name("ppc-jit-fp-vec.cpp"),
    JIT.with_name("ppc-jit-mem.cpp"),
    JIT.with_name("ppc-jit-ra.cpp"),
    JIT.with_name("ppc-jit-internal.h"),
]

DEF_RE = re.compile(r'^(?:(?:static|inline)\s+|extern\s+"C"\s+)?(?:void|bool|int|uint32_t|uint64_t)\b[^;=]*?\b(\w+)\s*\(')
CALL_RE = re.compile(r"a64_blr\(|emit32\(jit,\s*0xD63F")
CALLEE_RE = re.compile(r"&\s*(?:[\w:]+::\s*)*([A-Za-z_]\w*)")
LOADED_RE = re.compile(r"emit_load_imm64\(\s*jit,\s*\w+\s*,\s*(?:\(uint64_t\))?\s*"
                       r"(?:\(uintptr_t\))?\s*([A-Za-z_]\w*)\s*\)")

# Sites whose code continues, or whose epilogue flushes, after the call: the
# function must store dirty FPRs before the BLR and call ra_fp_reset() after.
RESET_AFTER = {
    "emit_vm_postpublish_scheduler_transition:ns_m18_vm_postpublish_scheduler_transition",
    "emit_vm_postpublish_producer_receipt:ns_m18_vm_postpublish_receipt_store_value",
    "emit_chrp_access_ledger_instruction_enter:guest_instruction_jit_live_execution_emitted_instruction_enter",
    "emit_loader_read_instruction:ns_loader_read_instruction",
    "emit_copy_call_instruction:ns_copy_call_observe",
    "emit_dispatch_trace:ns_m18_dispatch_trace",
    "emit_dr_stack_transition_instruction:ns_dr_stack_transition_instruction",
    "emit_saverec_return_instruction:ns_saverec_return_instruction",
    "emit_emulop_fline_bridge:ns_m18_emulop_fline_bridge",
}

PROLOGUE = "block prologue/entry, before the block-start ra_fp_reset()"
NO_RETURN = "never returns"

# Each reason is the audited fact that makes the site safe.
EXEMPT = {
    "emit_xlate_overlay:ns_xlate_jit_miss_stub": "2-tier stub: Tier-1 -mgeneral-regs-only leaf touches zero FP/SIMD (objdump-verified); Tier-2 saves/restores q0-q31",
    "emit_xl_miss_call:ns_xlate_jit_miss_stub": "2-tier stub: Tier-1 -mgeneral-regs-only leaf touches zero FP/SIMD (objdump-verified); Tier-2 saves/restores q0-q31",
    "emit_string_x:ns_xlate_jit_miss_stub": "2-tier stub: Tier-1 -mgeneral-regs-only leaf touches zero FP/SIMD (objdump-verified); Tier-2 saves/restores q0-q31",
    "emit_ea_wrap_cold_call:ns_ea_wrap_stub": "stub saves and restores x0-x29, x30, NZCV, FPSR/FPCR and q0-q31",
    "emit_xl_cold_tails:ns_ea_wrap_stub": "stub saves and restores x0-x29, x30, NZCV, FPSR/FPCR and q0-q31",
    "emit_xl_multi_straddle_call:ns_xlate_multi_straddle_stub": "stub saves and restores caller-saved x0-x18, x29, x30, NZCV, FPSR/FPCR and q0-q31",
    "emit_xlate_overlay:ns_xlate_jit_unflushed_stop": NO_RETURN,
    "emit_xl_slow_exit_body:ns_xlate_jit_unflushed_stop": NO_RETURN,
    "emit_xl_slow_exit_stub:ppc_jit_interp_one": "terminal: the bare epilogue follows the call",
    "emit_stage6_edp_edge_tail:ns_edp_stage6_reject_span": NO_RETURN,
    "emit_xl_legacy_stub:ns_edp_stage6_reject_span": NO_RETURN,
    "emit_xl_legacy_stub_call:s_xl_legacy_stub": "JIT leaf stub using only x9/x10/x11/x16/x17 and returning by RET without calling C",
    "emit_wp4_native_complete:wp4_native_completed": "full bank save/restore around the call",
    "emit_routing_call:fn": "saves and restores x0-x30, NZCV, FPCR/FPSR and q0-q31",
    "emit_input_edge_trace:jit_input_edge_capture": "chain exit, after the flush",
    "emit_a0_watch:jit_a0_watch_report": PROLOGUE,
    "emit_passive_native_call:callback": "saves and restores Q8-Q31 around the call",
    "emit_ilk_ram_site:s_ilk_ram_stub": "JIT stub that returns by RET without calling C",
    "emit_pc_sample:ns_m18_pc_sample": PROLOGUE,
    "emit_ext_eoi_dr_stage:ns_ext_eoi_frame_stage": PROLOGUE,
    "emit_ext_eoi_dr_stage:ns_ext_eoi_dr_stage": PROLOGUE,
    "emit_entry_spcflags_poll:ns_nk_integrity_safe_boundary": PROLOGUE,
    "emit_entry_spcflags_poll:ns_nk_integrity_instruction_jit": PROLOGUE,
    "emit_virt_tick_body_entry:ppc_jit_aarch64_virt_tick_crossed": PROLOGUE,
    "emit_chrp_relocated_entry_observer:callback": PROLOGUE,
    "emit_fptb_native_note:ns_fptb_jit_tramp": "trampoline saves and restores q0-q31",
    "emit_scalar_fp_call_slow:ns_jit_fp_slow_tramp": "trampoline saves and restores q8-q31 and fpsr",
    "emit_vfp_explog:ns_jit_vfp_explog_tramp": "trampoline saves and restores q8-q31, nzcv, and fpsr",
    "emit_vfp_nj1_cold_tail:ns_jit_vfp_spec_deopt_pc": "terminal pre-body cold exit: emit_inline_interp_call and bare epilogue follow immediately",
    "emit_inline_interp_call:ppc_jit_interp_one": "terminal: the bare epilogue follows the call",
    "emit_indirect_observe:ns_jit_indirect_observe": "block exit after the flush; epilogue flushes nothing dirty",
    "emit_gap_target_observe:ns_jit_gap_target_observe_native": "block exit after the flush; epilogue flushes nothing dirty",
    "compile_one:ppc_jit_aarch64_pointer_chase_hit": "saves and restores Q8-Q31 around the call",
    "lay_mmio_thunk:ppc_jit_mmio_thunk_dispatch": "thunk saves and restores q8-q31 (slim) or q0-q31 (legacy)",
    # These four are in the block compiler; ns_xl_prof_maybe_start is just the
    # last column-0 definition above them.
    "ppc_jit_aarch64_compile_body:ppc_jit_aarch64_profile_phase_auto_boundary": PROLOGUE,
    "ppc_jit_aarch64_compile_body:ppc_jit_aarch64_profile_phase_span_boundary": PROLOGUE,
    "ppc_jit_aarch64_compile_body:ppc_jit_aarch64_target_words_hit": PROLOGUE,
    "emit_canonical_scalar_terminator:ppc_jit_canonical_scalar_realm": "ra_fp_reset() runs before the call",
    "emit_canonical_scalar_terminator:ns_m18_2337_history_fatal": "fatal arm; " + NO_RETURN,
    "emit_canonical_scalar_terminator:ppc_jit_canonical_scalar_fatal": NO_RETURN,
    "compile_one:s_mftb_tramp": "case 371 calls ra_vec_flush_and_invalidate_all() immediately before BL/BLR s_mftb_tramp",
    "emit_mftb_tramp:pk_guest_tb": "shared stub invoked only by case 371 after ra_vec_flush_and_invalidate_all()",
}

# Expected number of BLR sites per key. Pinning the count means a second call
# to the same callee in the same function is also caught.
COUNTS = {
    "emit_xlate_overlay:ns_xlate_jit_miss_stub": 1,
    "emit_xl_miss_call:ns_xlate_jit_miss_stub": 1,
    "emit_string_x:ns_xlate_jit_miss_stub": 1,
}

Q_STP = "emit32(jit, 0xAD800000u"
Q_LDP = "emit32(jit, 0xACC00000u"


def code_part(line):
    return line.split("//")[0].split("/*")[0]


def call_sites(text):
    """Yield (key, function_body, call_offset_in_body) for every BLR site."""
    lines = text.split("\n")
    starts = [(i, m.group(1)) for i, line in enumerate(lines)
              if (m := DEF_RE.match(line)) and not line.rstrip().endswith(";")]
    for n, (start, name) in enumerate(starts):
        end = starts[n + 1][0] if n + 1 < len(starts) else len(lines)
        body_lines = lines[start:end]
        body = "\n".join(body_lines)
        offset = 0
        offsets = []
        for line in body_lines:
            offsets.append(offset)
            offset += len(line) + 1
        for k, line in enumerate(body_lines):
            code = code_part(line)
            m = CALL_RE.search(code)
            if not m or code.lstrip().startswith("static"):
                continue
            # Search the preceding lines as one string: a callee address can
            # span lines (`&\n    ns::name`). The nearest match wins.
            window = " ".join(code_part(body_lines[j]) for j in range(max(0, k - 14), k))
            window += " " + code[:m.start()]
            found = [(mm.start(), mm.group(1)) for rx in (CALLEE_RE, LOADED_RE)
                     for mm in rx.finditer(window) if not mm.group(1).startswith("0x")]
            callee = max(found)[1] if found else "?"
            yield f"{name}:{callee}", body, offsets[k] + m.start()


class JitBlrFpCacheTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.texts = [p.read_text() for p in JIT_FILES]
        cls.text = "\n".join(cls.texts)
        cls.sites = [site for t in cls.texts for site in call_sites(t)]
        cls.keys = [key for key, _, _ in cls.sites]

    def test_every_blr_site_is_classified(self):
        unknown = sorted({k for k in self.keys if k not in RESET_AFTER and k not in EXEMPT})
        self.assertEqual(unknown, [], "classify each new BLR site in RESET_AFTER or EXEMPT")

    def test_classification_has_no_stale_entries(self):
        stale = sorted((RESET_AFTER | set(EXEMPT)) - set(self.keys))
        self.assertEqual(stale, [], "remove entries whose call site no longer exists")

    def test_each_key_has_one_site_unless_pinned(self):
        for key in set(self.keys):
            self.assertEqual(self.keys.count(key), COUNTS.get(key, 1), key)

    def test_reset_sites_flush_before_and_reset_after(self):
        for key, body, call in self.sites:
            if key not in RESET_AFTER:
                continue
            # Only flushes since the previous call site or `case` label count:
            # compile_one is thousands of lines, and an unrelated earlier flush
            # must not satisfy this check.
            starts = [0] + [mm.end() for mm in CALL_RE.finditer(body, 0, call)]
            starts += [mm.end() for mm in re.finditer(r"\n\s*case [^\n]*:", body[:call])]
            before = body[max(starts):call]
            self.assertTrue(
                "ra_flush_all(jit);" in before or "ra_fp_flush_all(jit);" in before,
                f"{key}: no FPR flush before the call")
            reset = body.find("ra_fp_reset(jit);", call)
            self.assertGreater(reset, call, f"{key}: no ra_fp_reset(jit) after the call")
            nxt = CALL_RE.search(body, call + 1)
            if nxt:
                self.assertLess(reset, nxt.start(), f"{key}: reset comes after the next call")

    def test_pointer_chase_preserves_q16_q23(self):
        for key, body, call in self.sites:
            if key == "compile_one:ppc_jit_aarch64_pointer_chase_hit":
                stp = body.rfind(Q_STP, 0, call)
                self.assertGreater(stp, body.rfind("&ppc_jit_aarch64_pointer_chase_hit", 0, call))
                ldp = body.find(Q_LDP, call)
                self.assertGreater(ldp, call)
                self.assertLess(ldp, body.index("uint32_t *done = jit.emit.code_ptr;", call))
                return
        self.fail("pointer-chase site not found")

    def test_bank_preserving_wrappers_still_save_q_registers(self):
        bodies = {key: body for key, body, _ in self.sites}
        passive = bodies["emit_passive_native_call:callback"]
        self.assertIn("for (unsigned q=8;q<32;q+=2)", passive)
        self.assertIn(Q_STP, passive)
        self.assertIn(Q_LDP, passive)
        self.assertIn("for (int q = 8; q < 32; q += 2", bodies["lay_mmio_thunk:ppc_jit_mmio_thunk_dispatch"])
        self.assertIn("for (unsigned q=0;q<32;++q)", bodies["emit_routing_call:fn"])
        self.assertIn("saves x0-x30, NZCV, FPSR and q0-q31", self.text)
        self.assertIn("stp q8, q9", self.text)
        self.assertIn("stp q16, q17", self.text)
        self.assertIn("ns_ea_wrap_stub", self.text)
        wrap_body = bodies["emit_ea_wrap_cold_call:ns_ea_wrap_stub"]
        self.assertIn("ns_ea_wrap_stub", wrap_body)
        straddle_body = bodies["emit_xl_multi_straddle_call:ns_xlate_multi_straddle_stub"]
        self.assertIn("ns_xlate_multi_straddle_stub", straddle_body)
        straddle_asm = self.text.split('NS_XL_SYM(ns_xlate_multi_straddle_stub) ":\\n"', 1)[1].split('"ret\\n"', 1)[0]
        for q in range(0, 32, 2):
            self.assertIn(f"stp q{q}, q{q + 1}", straddle_asm)
            self.assertIn(f"ldp q{q}, q{q + 1}", straddle_asm)
        fp_slow_body = bodies["emit_scalar_fp_call_slow:ns_jit_fp_slow_tramp"]
        self.assertIn("ns_jit_fp_slow_tramp", fp_slow_body)
        explog_body = bodies["emit_vfp_explog:ns_jit_vfp_explog_tramp"]
        self.assertIn("ns_jit_vfp_explog_tramp", explog_body)
        explog_asm = self.text.split('NS_JIT_VFP_SYM(ns_jit_vfp_explog_tramp) ":\\n"', 1)[1].split("ret\\n", 1)[0]
        self.assertIn("stp q8, q9", explog_asm)
        self.assertIn("ldp q8, q9", explog_asm)
        self.assertIn("stp q30, q31", explog_asm)
        self.assertIn("ldp q30, q31", explog_asm)
        fp_slow_asm = self.text.split('NS_JIT_FP_SYM(ns_jit_fp_slow_tramp) ":\\n"', 1)[1].split("ret\\n", 1)[0]
        self.assertIn("stp q8, q9", fp_slow_asm)
        self.assertIn("ldp q8, q9", fp_slow_asm)
        self.assertIn("stp q30, q31", fp_slow_asm)
        self.assertIn("ldp q30, q31", fp_slow_asm)
        p_chase = bodies["compile_one:ppc_jit_aarch64_pointer_chase_hit"]
        self.assertIn("for (unsigned q = 8; q < 32; q += 2)", p_chase)

    def test_c_to_jit_boundary_preserves_d8_d15_with_zero_block_bloat(self):
        ss_root = JIT.parents[6]
        jit_h = (JIT.parent / "ppc-jit.h").read_text()
        invoke_body = jit_h.split("ppc_jit_invoke(", 1)[1].split("\n}", 1)[0]
        for reg in ("v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15"):
            self.assertIn(f'"{reg}"', invoke_body)
        live_cpp = (ss_root / "src/kpx_cpu/guest_instruction_jit_live.cpp").read_text()
        live_fn = live_cpp.split("void guest_instruction_jit_live_execute_block(", 1)[1].split("\n}", 1)[0]
        for reg in ("v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15"):
            self.assertIn(f'"{reg}"', live_fn)
        bench_h = (ss_root / "rom-harness/bench-guard.h").read_text()
        for reg in ("v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15"):
            self.assertIn(f'"{reg}"', bench_h)
        raw_cast_call = re.compile(r"\(\(ppc_jit_entry_fn\)\(void\s*\*\)[^)]+\)\s*\(")
        scan_dirs = [
            ss_root / "src/kpx_cpu",
            ss_root / "rom-harness",
            ss_root / "tools/passive-caller-native-fixture",
            ss_root / "tools/passive-caller-chain-fixture",
        ]
        offenders = []
        for d in scan_dirs:
            for ext in ("*.cpp", "*.h", "*.inc"):
                for p in d.rglob(ext):
                    if raw_cast_call.search(p.read_text()):
                        offenders.append(str(p.relative_to(ss_root)))
        self.assertEqual(offenders, [], f"use ppc_jit_invoke() instead of direct calls: {offenders}")
        self.assertNotIn("emit_prologue_save_d8_d15", self.text)
        self.assertNotIn("emit_epilogue_restore_d8_d15", self.text)

    def test_block_start_reset_follows_the_prologue_hooks(self):
        prologue = self.text.index("&ppc_jit_aarch64_target_words_hit")
        self.assertGreater(self.text.index("\tra_fp_reset(jit);\n", prologue), prologue)

    def test_mftb_tramp_flushes_and_evicts_fp_vec_cache(self):
        flush_fn = self.text.split("void ra_vec_flush_and_invalidate_all(JitCompilerState &jit) {", 1)[1].split("\n}", 1)[0]
        self.assertIn("ra_fp_flush_all(jit);", flush_fn)
        self.assertIn("ra_vec_evict(jit, i);", flush_fn)
        for key, body, call in self.sites:
            if key == "compile_one:s_mftb_tramp":
                case_start = body.rfind("case 371:", 0, call)
                self.assertGreater(case_start, 0)
                case_block = body[case_start:body.index("case 119:", case_start)]
                flush_pos = case_block.index("ra_vec_flush_and_invalidate_all(jit);")
                bl_pos = case_block.index("emit32(jit, 0x94000000u")
                blr_pos = case_block.index("a64_blr(jit.emit, 16);")
                self.assertLess(flush_pos, bl_pos)
                self.assertLess(bl_pos, blr_pos)
                for idx, line in enumerate(self.text.splitlines(), 1):
                    code = code_part(line)
                    if "s_mftb_tramp" not in code:
                        continue
                    stripped = code.strip()
                    if stripped in (
                        "uint32_t *s_mftb_tramp = NULL;",
                        "extern uint32_t *s_mftb_tramp;",
                        "s_mftb_tramp = NULL;",
                        "s_mftb_tramp = stub;",
                        "check(s_mftb_tramp, false);",
                    ):
                        continue
                    self.assertIn(stripped, case_block, f"unexpected s_mftb_tramp site at line {idx}: {stripped}")
                return
        self.fail("compile_one:s_mftb_tramp site not found")


if __name__ == "__main__":
    unittest.main()
