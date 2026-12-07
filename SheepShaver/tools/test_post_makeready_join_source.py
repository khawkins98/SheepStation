#!/usr/bin/env python3
"""Source firewall for the default-off canonical post-MakeReady observer."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
EXECUTE_OPS = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
GLUE = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
STATE = (ROOT / "src/Unix/post_makeready_join_state.h").read_text()


def ordered(text: str, *needles: str) -> None:
    cursor = 0
    for needle in needles:
        found = text.find(needle, cursor)
        assert found >= 0, f"missing or out of order: {needle}"
        cursor = found + len(needle)


canonical = CPU[CPU.index("do_instruction_jit:"):CPU.index("do_interpret:", CPU.index("do_instruction_jit:"))]
ordered(
    canonical,
    'ns_m18_vm_postpublish_receipt_entry("ijit"',
	"guest_instruction_jit_live_begin();",
	"GuestInstructionJitLiveEntryStatus::EntryCompleted",
    "if (__builtin_expect(ns_post_mr_enabled(), false))",
    "ns_post_mr_instruction(regs_ptr(), fetch_pc, NsPostMrFe01Lifecycle::ROUTE_CANONICAL);",
	"ns_post_mr_should_install_stop(fetch_pc, post_mr_stop_pc)",
	"guest_instruction_jit_live_set_observer_stop(",
	"ppc_jit_aarch64_compile_canonical(fetch_pc, &session);",
)
ordered(
    CPU,
	"ns_m18_vm_postpublish_receipt_exit(fetch_pc, (uint32)pc(),",
	"ns_post_mr_schedule_poll(fetch_pc, (uint32_t)pc(),",
	"if (!spcflags().empty() && !check_spcflags())",
)
assert CPU.count("ns_post_mr_schedule_poll(fetch_pc, (uint32_t)pc(),") == 1
schedule_poll = CPU[CPU.index("static inline void ns_post_mr_schedule_poll"):
                    CPU.index("static bool ns_post_mr_snapshot")]
for forbidden in ("getenv", "fprintf", "printf", "vm_read", "pml_translate",
                  "WriteMac", "spcflags().set", "check_spcflags"):
    assert forbidden not in schedule_poll
assert "schedule_poll.record(entry_pc, exit_pc, raw_spcflags, msr)" in schedule_poll
assert "POST-MR-SCHEDULE-POLL" in CPU
assert "0x6806e8c0u" in STATE
assert "0x00f132a4u" in STATE and "0x00f24394u" in STATE
assert "0x6806da60u" in STATE and "0x6806e1a4u" in STATE
assert "++total_polls" in STATE
assert "flags != previous_spcflags" in STATE and "ee != previous_ee" in STATE
assert "const bool first = landmark.count == 0" in STATE
assert "if (!transition && !landmark_first) return true" in STATE
assert "last_spcflags" in STATE and "first_entry_pc" in STATE
assert "raw-control-word-not-interrupt-pending" in CPU
assert "post_mr_stop_pc = ns_post_mr_next_exact_pc(fetch_pc);" in canonical
assert "ns_post_mr_boundary(regs_ptr(), fetch_pc);" in canonical
assert "ns_post_mr_forward_session_stop(fetch_pc, post_mr_stop_pc)" in canonical
assert "s_post_mr_join.stage != NS_POST_MR_AWAIT_RESUME" not in canonical

execute = CPU[CPU.index("void powerpc_cpu::execute(uint32 entry)"):CPU.index("do_instruction_jit:")]
ordered(
    execute,
    "execute_depth++;",
    "(void)ns_post_mr_enabled();",
    "guest_instruction_jit_live_route_enabled();",
    "goto do_instruction_jit;",
)
assert "ns_post_mr_instruction(regs_ptr()" not in execute[:execute.index("goto do_instruction_jit;")]

family_gate = CPU[CPU.index("static bool ns_post_mr_enabled(void)"):CPU.index("static bool ns_post_mr_block_needs_exact")]
assert "RomCompatParityProbeCompleted()" in family_gate
assert "RomCompatIsV0227(), RomCompatIsV0228(), RomCompatIsV0213()" in family_gate
assert "exact-v02.27" in family_gate
assert "exact-v02.28" not in family_gate
ordered(
    family_gate,
    "else if (!MachineProfileIsNewWorld() || !PagedMmuEnabled())",
	'const char *ledger = getenv("NS_M18_VM_RETURN_LEDGER");',
	'if (!(ledger && strcmp(ledger, "1") == 0)) {',
    "s_post_mr_armed = 0;",
	"[POST-MR-JOIN] REFUSED: requires NS_M18_VM_RETURN_LEDGER=1",
    "} else s_post_mr_armed = 2;",
)
assert "ns_vm_postpublish_receipt_enabled_now()" not in family_gate
assert 'getenv("NS_VM_RETURN_LEDGER")' not in family_gate

receipt_gate = CPU[CPU.index("static bool ns_vm_postpublish_receipt_enabled_now()"):
                   CPU.index('extern "C" bool ns_m18_vm_postpublish_receipt_postanchor_active')]
assert 'getenv("NS_M18_VM_POSTPUBLISH_RECEIPT")' in receipt_gate
assert 'getenv("NS_M18_VM_POSTPUBLISH_RECEIPT_COMPONENTS")' in receipt_gate
assert 's_vm_postpublish_receipt_components = 0xfu' in receipt_gate
assert "atexit(ns_vm_postpublish_receipt_summary);" in receipt_gate
mode_values = {"0x0": "0u", "0x1": "1u", "0x3": "3u", "0x5": "5u",
               "0x7": "0x07u", "0xf": "15u", "0x17": "0x17u",
               "0x27": "0x27u", "0x47": "0x47u", "0x57": "0x57u",
               "0x77": "0x77u", "0x87": "0x87u", "0xf7": "0xf7u",
               "0x107": "0x107u", "0x207": "0x207u", "0x307": "0x307u"}
for mode, value in mode_values.items():
    assert f'!strcmp(text, "{mode}")) *mode = {value};' in CPU

def receipt_caps(mode: int) -> tuple[bool, bool, bool, bool]:
    legacy = mode == 0x0f
    return tuple(legacy or bool(mode & bit) for bit in (0x10, 0x20, 0x40, 0x80))

assert receipt_caps(0x0f) == receipt_caps(0xf7) == (True, True, True, True)
assert receipt_caps(0x07) == (False, False, False, False)
assert receipt_caps(0x87) == (False, False, False, True)
def external_caps(mode: int) -> tuple[bool, bool]:
    umbrella = receipt_caps(mode)[3]
    return (umbrella or bool(mode & 0x100), umbrella or bool(mode & 0x200))

assert external_caps(0x0f) == external_caps(0x87) == external_caps(0xf7) == (True, True)
assert external_caps(0x107) == (True, False)
assert external_caps(0x207) == (False, True)
assert external_caps(0x307) == (True, True)
assert "NS_VM_RECEIPT_FULL" in CPU
assert "ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_FULL)" not in CPU
capability_helper = CPU[CPU.index("static inline bool ns_vm_postpublish_receipt_legacy"):
                        CPU.index("static const uint32_t kVmPostpublishContinuationPcs")]
assert "s_vm_postpublish_receipt_components == 0x0fu" in capability_helper
assert "ns_vm_postpublish_receipt_legacy() ||" in capability_helper
postanchor_gate = CPU[CPU.index('extern "C" bool ns_m18_vm_postpublish_receipt_postanchor_active'):
                      CPU.index("static bool ns_vm_postpublish_scheduler_store")]
assert "NS_VM_RECEIPT_EXTERNAL" in postanchor_gate
assert "NS_VM_RECEIPT_EXTERNAL_OTHER" in postanchor_gate
assert "ns_vm_postpublish_receipt_capability" in postanchor_gate
assert "ns_m18_vm_postpublish_receipt_c5_active" in postanchor_gate
assert "NS_VM_RECEIPT_EXTERNAL_C5" in postanchor_gate
assert '"guard=%u external=%u ext-c5=%u ext-other=%u\\n"' in CPU
assert '"external-postanchor=%u edge-policy=%s dedup=%u "' in CPU
for capability in ("HISTORY", "POST_IO", "GUARD", "EXTERNAL"):
    assert f"NS_VM_RECEIPT_{capability}" in CPU

receipt_summary = CPU[CPU.index("static void ns_vm_postpublish_receipt_summary()"):
                      CPU.index("static bool ns_vm_postpublish_receipt_enabled_now()")]
ordered(
    receipt_summary,
    "for (unsigned i = 0; i < s_vm_postpublish_receipt_seq; ++i)",
    "const NsVmPostpublishReceiptEdge &edge",
    '"[NW-VM-RECEIPT] EDGE token=1 seq=%u entry=%08x exit=%08x n=%d compile=%u stop=%u dropped=%u\\n"',
    "edge.entry_pc, edge.exit_pc, edge.n_insns",
    "edge.compile_status, edge.stop_cause, s_vm_postpublish_receipt_dropped",
    '"[NW-VM-RECEIPT] summary state=%u edges=%u dropped=%u anchor-reached=%u "',
    "s_vm_postpublish_receipt_state == 3 ? 1u : 0u",
    "fflush(stderr);",
)

receipt_exit = CPU[CPU.index('extern "C" void ns_m18_vm_postpublish_receipt_exit'):
                   CPU.index("static inline void ns_m18_vm_shadow_consume_jit_flush")]
ordered(
    receipt_exit,
    "if (s_vm_postpublish_receipt_seq == kVmPostpublishReceiptCap)",
    "++s_vm_postpublish_receipt_dropped;",
    "NsVmPostpublishReceiptEdge &edge",
    "edge.entry_pc = entry_pc;",
    "edge.exit_pc = exit_pc;",
    "edge.n_insns = n_insns;",
    "edge.compile_status = compile_status;",
    "edge.stop_cause = stop_cause;",
)
assert '"[NW-VM-RECEIPT] EDGE' not in receipt_exit
assert receipt_exit.count('"[NW-VM-RECEIPT] ARMED') == 0
assert receipt_exit.count('"[NW-VM-RECEIPT] ANCHOR') == 1
assert CPU.count('"[NW-VM-RECEIPT] EDGE') == 1
assert "if (!ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY))" in receipt_exit
assert "for (unsigned i = 0; i < s_vm_postpublish_receipt_seq; ++i)" in receipt_exit
receipt_entry = CPU[CPU.index('extern "C" void ns_m18_vm_postpublish_receipt_entry'):
                    CPU.index('extern "C" void ns_m18_vm_postpublish_receipt_exit')]
assert "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY)" in receipt_entry
assert "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO)" in receipt_entry
assert "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD)" in receipt_entry
ordered(
    receipt_entry,
    "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY)",
    "ns_m18_vm_postpublish_receipt_store_history",
    "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO)",
    "ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD)",
    "ns_vm_postpublish_receipt_guard(pc, r1)",
)
guard = CPU[CPU.index("static void ns_vm_postpublish_receipt_guard"):
            CPU.index('extern "C" void ns_m18_vm_postpublish_receipt_entry')]
assert "NS_VM_RECEIPT_GUARD" in guard
assert "s_vm_postpublish_guard_count != 0" in guard
assert "history_available=%u" in guard
ordered(guard, "s_vm_postpublish_guard_count != 0", "++s_vm_postpublish_guard_count",
        "vm_read_memory_1(guarded_address)")
assert CPU.count("vm_read_memory_1(guarded_address)") == 1

outcome_start = CPU.index("const bool c5_outcome_sample")
outcome_hook = CPU[outcome_start:
                   CPU.index("/* SNAP68K and REACH", outcome_start)]
outcome_scope = CPU[outcome_start:
                    CPU.index("if (__builtin_expect(s_sac_vm_armed", outcome_start)]
assert outcome_scope.count("ns_m18_c5_ptch_check(regs_ptr()") == 2
assert outcome_scope.count("ns_c5_vm_outcome_check(regs_ptr()") == 1
assert "if (c5_outcome_sample && !c5_scope)" in outcome_scope
assert "if (other_scope)" in outcome_scope
assert "if (c5_scope)" in outcome_scope
assert outcome_scope.count("s_c5_payload_epilogue_observer_armed") >= 2
other_body = outcome_scope[outcome_scope.index("if (other_scope)"):
                           outcome_scope.index("if (c5_scope)")]
c5_body = outcome_scope[outcome_scope.index("if (c5_scope)"):]
for hook in ("snap68k_check", "reach_latch_record", "ns_vm_postpublish_aline_context",
             "ns_vm_postpublish_continuation_tuple", "ns_vm_organic_gestalt"):
    assert hook in other_body
    assert hook not in c5_body
assert "ns_m18_c5_ptch_check" not in other_body
assert "ns_m18_c5_ptch_check" in c5_body
assert "s_c5_payload_epilogue_preexec" in c5_body
for forbidden in ("getenv", "fprintf", "printf", "WriteMac", "vm_write"):
    assert forbidden not in outcome_hook
assert "fmap1=UNMEASURED-STOPPED-DISK-ONLY" in CPU
outcome_helper = CPU[CPU.index("static inline void ns_c5_vm_outcome_check"):
                     CPU.index("enum { NS_C5_INTERP_FRONTEND")]
assert "ns_c5_fetch_be16(ns_m18_natmem_emu_base, pc)" in outcome_helper
assert "pc < 0x00001000u || pc >= 0x20000000u" in outcome_helper
assert "s_c5_vm_outcome_previous_r24 == r24" in outcome_helper
assert "s_c5_vm_outcome_previous_opcode == opcode" in outcome_helper
assert "vm_read_memory_2" not in outcome_helper
for forbidden in ("getenv", "fprintf", "printf", "vm_write", "WriteMac"):
    assert forbidden not in outcome_helper
assert '"[VM-PAYLOAD-OUTCOME] stage=%u payload=%s vm=%s' in CPU
assert "fmap1=SEPARATE-STOPPED-DISK-AUTHORITY" in CPU
assert "s_c5_vm_err = (uint16_t)(s_vm_payload_outcome.vm_err & 0xffffu);" in CPU
assert "s_c5_vm_attrs = s_vm_payload_outcome.vm_attrs;" in CPU

c5_interp_resolver = CPU[CPU.index("static void ns_c5_interp_components_resolve"):
                         CPU.index("static inline void ns_c5_interp_cost_check")]
for mode, value in (("0x0", "0u"), ("0x1", "1u"), ("0x3", "3u"),
                    ("0x1f", "0x1fu"),
                    ("0x3f", "NS_C5_INTERP_FULL")):
    assert f'!strcmp(e, "{mode}")) s_c5_interp_components = {value};' in c5_interp_resolver
assert 'getenv("NS_M18_C5_INTERP_COMPONENTS")' in c5_interp_resolver
ordered(c5_interp_resolver, 'getenv("NS_M18_C5_INTERP_COMPONENTS")',
        "if (!e) return;", "atexit(ns_c5_interp_components_summary);")
assert "s_c5_interp_components = 0u;" in c5_interp_resolver
assert "s_c5_interp_components_invalid = true;" in c5_interp_resolver
assert "atexit(ns_c5_interp_components_summary);" in c5_interp_resolver

c5_interp_helper = CPU[CPU.index("static inline void ns_c5_interp_cost_check"):
                        CPU.index("static inline void ns_c5_postinit_semantic_prefix_poll")]
for required in ("ns_dr_r24_live(bpc)", "pc < 0x1000u || pc > 0x1ffffffcu",
                 "ns_c5_fetch_be16(ns_m18_natmem_emu_base, pc)",
                 "ns_c5_fetch_be16(ns_m18_natmem_emu_base, r24)",
                 "ns_c5_ptch_be32(0x0cf0u)", "ns_c5_ptch_be32(services + 0x4cu)",
                 "helper_words", "s_c5_interp_auth_reads"):
    assert required in c5_interp_helper
for forbidden in ("getenv", "fprintf", "printf", "fflush", "malloc", "calloc",
                  "new ", "vm_write", "WriteMac", "abort", "s_c5_ptch_payload_active"):
    assert forbidden not in c5_interp_helper

execute_init = CPU[CPU.index("void powerpc_cpu::execute(uint32 entry)"):
                   CPU.index("const bool guest_isi_fetch_route")]
assert "ns_c5_interp_components_resolve();" in execute_init
c5_dispatch = outcome_scope[outcome_scope.index("if (c5_scope)"):]
ordered(c5_dispatch,
		"s_c5_payload_epilogue_observer_armed ||",
        "s_c5_interp_components == NS_C5_INTERP_FULL",
        "ns_m18_c5_ptch_check(regs_ptr()",
        "else if (s_c5_interp_components == 0x1fu)",
        "const bool saved = s_c5_ptch_live_publication_suppressed",
        "s_c5_ptch_live_publication_suppressed = true",
        "ns_m18_c5_ptch_check(regs_ptr()",
        "s_c5_ptch_live_publication_suppressed = saved",
        "else",
        "ns_c5_interp_cost_check(regs_ptr()")
assert c5_dispatch.count("ns_m18_c5_ptch_check(regs_ptr()") == 2
assert c5_dispatch.count("ns_c5_interp_cost_check(regs_ptr()") == 1
uncached_common = CPU[CPU.rindex("if (ns_dr_r24_live((uint32)pc()))"):
                      CPU.index("#endif", CPU.rindex("if (ns_dr_r24_live((uint32)pc()))"))]
ordered(uncached_common, "ns_vm_payload_outcome_poll(regs_ptr()",
        "const bool c5_scope", "ns_m18_c5_ptch_check(regs_ptr()")
assert "ns_vm_payload_outcome_pending()" in uncached_common

tail_poll = CPU[CPU.index("static inline void ns_c5_postinit_semantic_tail_poll"):
                CPU.index("static void ns_vm_payload_outcome_summary")]
ordered(tail_poll, "const uint32_t offset = pc - s_c5_ptch_mp",
        "offset != 0x76eeu", "const uint16_t opcode = ns_c5_fetch_be16",
        "s_c5_postinit_semantic_tail.poll")
for required in ("s_c5_ptch_state != 1",
                 "s_c5_provider_loop_receipt_enabled != 1",
                 "!s_c5_ptch_payload_active", "!ns_dr_r24_live(bpc)"):
    assert required in tail_poll
for forbidden in ("fprintf", "printf", "getenv", "vm_write", "WriteMac",
                  "spcflags", "set_register"):
    assert forbidden not in tail_poll
assert CPU.count("ns_vm_payload_outcome_poll(regs_ptr()") == 4
assert CPU.count("ns_c5_postinit_semantic_tail_poll(regs_ptr()") == 0
assert CPU.count("s_c5_postinit_semantic_tail.poll(") == 1
assert CPU.count("s_c5_postinit_semantic_tail.arm_provider_entry(") == 2
decode_scope = CPU[CPU.index("const bool c5_payload_observer ="):
                   CPU.index("} else if (__builtin_expect(ledger_exact_block")]
ordered(decode_scope, "ns_vm_payload_outcome_poll(regs_ptr(), ipc)",
        "ns_m18_c5_ptch_check(regs_ptr(), ipc")
assert "else\n\t\t\t\t\tns_c5_interp_cost_check" in c5_dispatch
assert "inference=NONE" in CPU
assert "auth-read-ops=%llu" in CPU
assert "live-publication-bundle=%u" in CPU
assert "quiet-skips-format-and-print-only-reads=1" in CPU
assert "publication-scope=direct-checker-only" in CPU
assert "attempt-unit=fprintf-fragment" in CPU
assert "delegated-helper-publication=LIVE" in CPU
c5_full_body = CPU[CPU.index("static inline void ns_m18_c5_ptch_check"):
                   CPU.index("/* #1148, default-off:",
                             CPU.index("static inline void ns_m18_c5_ptch_check"))]
assert "fprintf(" not in c5_full_body
assert c5_full_body.count("NS_C5_PTCH_FPRINTF(") > 100
publication_macro = CPU[CPU.index("#define NS_C5_PTCH_FPRINTF"):
                        CPU.index("static inline void ns_m18_c5_ptch_check")]
assert "s_c5_ptch_live_publication_suppressed" in publication_macro
assert "s_c5_ptch_publication_attempted" in publication_macro
assert "s_c5_ptch_publication_emitted" in publication_macro
assert "s_c5_ptch_publication_suppressed_count" in publication_macro
assert "#undef NS_C5_PTCH_FPRINTF" in CPU

async_state = STATE[STATE.index("enum { NS_ASYNC_DELIVERY_CAPTURE_CAP"):
                    STATE.index("struct NsPostMakeReadyJoin")]
assert "NS_ASYNC_DELIVERY_CAPTURE_CAP = 256" in async_state
for forbidden in ("getenv", "fprintf", "printf", "malloc", "new ", "vm_read",
                  "WriteMac", "VirtClock", "ExcEnter", "Pending"):
    assert forbidden not in async_state
assert "overflow = 1" in async_state and "monotonic = 0" in async_state

async_resolver = CPU[CPU.index("static void ns_async_delivery_capture_resolve"):
                     CPU.index("bool powerpc_cpu::check_spcflags()")]
assert 'getenv("NS_M18_ASYNC_DELIVERY_CAPTURE")' in async_resolver
assert 'strcmp(e, "1") != 0' in async_resolver
assert "s_async_delivery_capture.configure();" in async_resolver
assert "atexit(ns_async_delivery_capture_summary);" in async_resolver
ordered(async_resolver, "} else {", "s_async_delivery_capture.configure();",
        "atexit(ns_async_delivery_capture_summary);")
execute_init = CPU[CPU.index("void powerpc_cpu::execute(uint32 entry)"):
                   CPU.index("const bool guest_isi_fetch_route")]
assert "ns_async_delivery_capture_resolve();" in execute_init

spcflags_body = CPU[CPU.index("bool powerpc_cpu::check_spcflags()"):
                    CPU.index("#if DYNGEN_DIRECT_BLOCK_CHAINING")]
assert spcflags_body.count("s_async_delivery_capture.poll()") == 1
ordered(spcflags_body, "s_async_delivery_capture.configured != 0",
        "s_async_delivery_capture.authenticate", "s_async_delivery_capture.poll()")
assert spcflags_body.count("s_async_delivery_capture.record(") == 2
assert "NS_ASYNC_DELIVERY_PROMOTION" in spcflags_body
assert "NS_ASYNC_DELIVERY_ARBITRATION" in spcflags_body
assert "async_finish();" in spcflags_body
assert "async_chosen = NS_ASYNC_DELIVERY_UNKNOWN" in spcflags_body
ordered(spcflags_body, "if (SheepExcDeliverExtInjection()) {",
        "async_chosen = NS_ASYNC_DELIVERY_EXT; async_finish();", "return true;")
ordered(spcflags_body, "if (SheepExcDeliverDecInjection()) {",
        "async_chosen = NS_ASYNC_DELIVERY_DEC; async_finish();", "return true;")
ordered(spcflags_body, "if (SheepExcDeliverPending()) {",
        "async_chosen = NS_ASYNC_DELIVERY_UNKNOWN;", "async_finish();", "return true;")
capture_hook = spcflags_body[spcflags_body.index("s_async_delivery_capture.authenticate"):
                             spcflags_body.index("spcflags().clear(SPCFLAG_CPU_HANDLE_INTERRUPT)")]
for forbidden in ("VirtClockDECExpire", "VirtClockClearDECPending", "ExcEnter",
                  "TriggerInterrupt", "spcflags().set", "vm_read", "WriteMac",
                  "getenv", "fprintf", "malloc", "new "):
    assert forbidden not in capture_hook
assert "no-replay=1 no-guest-read=1 no-guest-write=1" in CPU
delivery_body = GLUE[GLUE.index("bool sheepshaver_cpu::deliver_pending_dec_exception"):
                     GLUE.index("bool SheepExcDeliverPending")]
for forbidden in ("s_async_delivery_capture", "NS_ASYNC_DELIVERY_"):
    assert forbidden not in delivery_body

observer = CPU[CPU.index("static bool ns_post_mr_block_needs_exact"):
               CPU.index("static void ns_m18_paged_read_arm")]
assert "if (s_post_mr_join.selection.next_pending) return true;" in observer
assert "selection.next_pending || pc == ns_post_mr_selection_exact_pc()" in observer
assert "s_post_mr_join.general_receipt_open()" in observer
assert "if (!s_post_mr_join.consumers)" not in observer
assert "selection.pending() &&\n\t    ns_post_mr_block_contains(start, count, 0x00f24460u)" in observer
ordered(STATE, "if (next_pending)", "if (pc != next_pc) return reject();")
ordered(observer,
        "const bool current_valid = kdp >= 8u && ns_blue_ctx_rd(kdp - 8u, &kdp_current)",
        "const bool selected_valid = r30 == s_post_mr_join.provider.tcb &&",
        "ns_post_mr_snapshot(r30, &selected_snapshot)")
assert "s_post_mr_join.legacy_census_" not in observer
ordered(
    observer,
	"const uint32_t selection_target = ns_post_mr_selection_exact_pc();",
	"const uint32_t target = ns_post_mr_next_exact_pc(start);",
	"s_post_mr_join.predicate_active()",
	"ns_post_mr_predicate_pc(i)",
	"const int predicate_index = ns_post_mr_predicate_index(pc);",
	"s_post_mr_join.predicate_record(pc, current_valid,",
	"pc == 0x00f12cb0u",
	"s_vm_return_ledger_state != 3",
	"s_post_mr_join.bind_provider(true, s)",
	"pc == 0x00f23e4cu",
	"s_post_mr_join.unready(current, s, (uint32_t)regs->lr)",
	"s_post_mr_join.unready_returned(pc, s)",
	"pc == 0x00f23ed8u",
	"s_post_mr_join.ready(current, s, (uint32_t)regs->lr)",
	"s_post_mr_join.ready_returned(pc, s)",
	"static uint32_t ns_post_mr_next_exact_pc(uint32_t fetch_pc)",
	"ns_post_mr_selection_exact_pc()",
	"ns_post_mr_next_predicate_pc(",
	"case NS_POST_MR_IDLE:",
	"s_vm_return_ledger_state == 2 ? 0x00f12cb0u : 0",
	"case NS_POST_MR_AWAIT_UNREADY: return 0x00f23e4cu;",
	"case NS_POST_MR_AWAIT_UNREADY_RETURN: return s_post_mr_join.unready_caller_pc;",
	"case NS_POST_MR_AWAIT_READY: return 0x00f23ed8u;",
	"case NS_POST_MR_AWAIT_READY_RETURN: return s_post_mr_join.ready_caller_pc;",
)
for exact in ("0x00f24460u", "0x7d9ef800u", "0x00f24464u", "0x572806f7u",
              "0x00f24468u", "0x408e00e0u", "0x00f244ccu", "0x81010edcu",
	          "0x00f244d8u", "0x7d5a03a6u", "0x00f244dcu", "0x7d7b03a6u",
	          "0x00f24524u", "0x4c000064u", "srr0 != target",
	          "srr1 != restorable_msr"):
    assert exact in STATE
for required in ("CommonFailure", "COMMON_FAIL_WORD_READ", "COMMON_FAIL_PC",
                 "COMMON_FAIL_WORD", "COMMON_FAIL_KDP_CURRENT_READ",
                 "COMMON_FAIL_KDP_CONTEXT_READ", "COMMON_FAIL_CURRENT",
                 "COMMON_FAIL_CONTEXT", "COMMON_FAIL_R6", "record_common_failure",
                 "[POST-MR-FINAL-SELECTION] common-failure mask=%02x"):
    assert required in STATE or required in CPU
for exact in ("case 0x6806e1a0u:", "opcode == 0x8023010cu",
              "case 0x6806e1a4u:", "opcode == 0x807f0710u",
              "case 0x6806e1a8u:", "opcode == 0x88c30000u"):
    assert exact in STATE
for label in ('return "none"', 'return "full-context"',
              'return "post-r1"', 'return "post-r3"'):
    assert label in STATE
assert "resume-mode=%s entry=%08x/%08x" in CPU
for required in ("NsPostMrFe01Lifecycle", "0x68069740u", "0xab780000u",
                 "source != 0xfe01u", "0x68069754u", "0xaf780002u",
                 "0x68069758u", "0x9481fffcu", "retired_r24 != active.source_r24 + 2u",
                 "0x6806e19cu", "0x408a0729u", "0x6806e8c4u",
                 "0x0fff0001u", "[POST-MR-FE01] SUMMARY",
                 "BRANCH_SUCCESSOR", "RESTORE_TARGET", "SATURATED",
                 "fe01-native-suspends-hot-tail=1"):
    assert required in CPU or required in STATE
for required in ("NS_M18_POST_MR_FE01_WINDOW", "ns_post_mr_fe01_window_parse",
                 "WINDOW_CAP = 4", "authenticated_starts", "active_selected",
	             "return false;", "tail_suppressed", "cap-reached=%u"):
	assert required in CPU or required in STATE
assert "ns_post_mr_fe01_candidate(opcode);" in EXECUTE_OPS
candidate_body = CPU.split('extern "C" void ns_post_mr_fe01_candidate', 1)[1].split(
    'extern "C" void ns_post_mr_syscall', 1)[0]
for forbidden in ("gpr[", "ns_nk_live_kdp_base", "ns_blue_ctx_rd",
                  "ns_post_mr_snapshot", "ns_c5_fetch_be16", "ns_post_mr_read_effective"):
    assert forbidden not in candidate_body
boundary = CPU.split("static void ns_post_mr_boundary", 1)[1]
early = boundary.index("!fe.should_observe_arm()")
for later in ("regs->gpr[24]", "regs->gpr[1]", "ns_nk_live_kdp_base",
              "ns_blue_ctx_rd", "ns_c5_fetch_be16"):
    assert early < boundary.index(later)
assert "s_post_mr_join.fe01.should_observe_arm()" in CPU
assert "refuse_window()" in CPU and 'return "CONFIG-ERROR"' in STATE
assert 'return "PARTIAL"' in STATE
assert "foreign_dispatch +" in STATE and "foreign_rfi +" in STATE
assert "candidate-proxy-ordinal=%llu" in CPU
assert "after-candidate-count=%llu" in CPU
assert "candidate-staged=%u" in CPU
assert "fe.window_skip + i" not in CPU
for required in ("SCHED_CAP = 32", "NsPostMrSchedulerEvent", "pretoken_rfi",
                 "postdispatch_extra_dispatch", "selected_rfi_identity_mismatch",
                 "observer_read_retry", "scheduler_event_overflow"):
    assert required in STATE
for required in ("[POST-MR-FE01-LEGACY-CENSUS] event=%u", "stage-before=%u",
                 "read-valid=%u", "observer-read-retry-site=%08x"):
    assert required in CPU
assert "++fe.mismatch; return" not in CPU
for route in ("ROUTE_DECODE", "ROUTE_CANONICAL", "ROUTE_RAW"):
    assert route in CPU and route in STATE
for reason in ("OBS_OWNER", "OBS_INSN_WORD", "OBS_PARKED_WORD",
               "OBS_RESTORE_SOURCE", "OBS_RESTORE_FETCH", "OBS_RESTORE_WORD"):
    assert reason in CPU and reason in STATE
assert "window_selected_completed < WINDOW_CAP" in STATE
for required in ("NsPostMakeReadySnapshot owner_snapshot = {}",
                 "ns_post_mr_snapshot(current, &owner_snapshot)",
                 "owner_snapshot.context != s_post_mr_join.provider.context",
                 "s_post_mr_join.provider.tcb, owner_snapshot.context"):
    assert required in CPU
for required in ("NsPostMrFinalSelection &selection", "ns_post_mr_selection_exact_pc()",
                 "selection.observe(pc, word", "(uint32_t)regs->gpr[30]",
                 "(uint32_t)regs->gpr[31]", "(uint32_t)regs->gpr[25]",
	             "(uint32_t)regs->gpr[6]", "(uint32_t)regs->srr0",
	             "(uint32_t)regs->srr1", "(uint32_t)regs->gpr[10]",
	             "(uint32_t)regs->gpr[11]"):
    assert required in CPU
assert "fe.dispatch(" not in observer and "fe.rfi(" not in observer
fe01_state = STATE[STATE.index("struct NsPostMrFe01Lifecycle"):STATE.index("struct NsPostMakeReadyJoin")]
for forbidden in ("JIP", "XCUR", "jip", "xcur"):
    assert forbidden not in fe01_state
restore_switch = STATE[STATE.index("bool restore_arm("):STATE.index("bool restore_bind(")]
assert "switch (pc)" in restore_switch
for forbidden in ("pc >=", "pc <=", "pc &", "opcode &"):
    assert forbidden not in restore_switch
for required in (
    "s_post_mr_join.restore_bind(current, live_r5, saved_r24)",
    "pc == 0x6806e1f4u",
    "word != 0x8305003cu",
    "pc == 0x6806e1f8u",
    "word != 0x57390566u",
    "pc == 0x6806e200u",
    "word != 0xab780000u",
    "pc == 0x6806e204u",
    "word != 0x4bffebd4u",
    "pc == 0x6806cdd8u",
    "s_post_mr_join.boundary(current_valid, current, ppc_pc, r24, a7, opcode)",
    "[POST-MR-NEXT68K]",
    "[POST-MR-TAIL]",
):
    assert required in CPU
assert "r24 != 0x5000dfa2u" not in CPU[CPU.index("static void ns_post_mr_boundary"):CPU.index("/* NS_M18_ATRAP_HIST")]
assert "ns_dr_r24_live(ppc_pc)" in CPU[CPU.index("static void ns_post_mr_boundary"):CPU.index("/* NS_M18_ATRAP_HIST")]
restore_e1f4_start = observer.rindex("pc == 0x6806e1f4u")
restore_e1f4 = observer[restore_e1f4_start:observer.index("pc == 0x6806e1f8u", restore_e1f4_start)]
ordered(restore_e1f4,
        "word != 0x8305003cu",
        "const uint32_t live_r5 = (uint32_t)regs->gpr[5]",
        "live_r5 > 0xffffffc3u",
        "ns_post_mr_read_effective(live_r5 + 0x3cu, 4u, &saved_r24)",
        "s_post_mr_join.restore_bind(current, live_r5, saved_r24)")
selection_start = observer.index("if (selection.pending() &&\n\t    (selection.next_pending || pc == ns_post_mr_selection_exact_pc()))")
selection_scope = observer[selection_start:observer.index(
    "if (fe.stage != NsPostMrFe01Lifecycle::IDLE", selection_start)]
ordered(selection_scope,
        "selection.observe(pc, word, word_valid, route",
        "selection.stage == NsPostMrFinalSelection::COMPLETE",
        "s_post_mr_join.restore_arm(selection.selected_tcb, pc, word)")
assert "if (s_post_mr_join.stage == NS_POST_MR_AWAIT_RESUME)" not in observer
assert "s_post_mr_join.resumed(pc" not in observer
assert "ns_post_mr_predicate_class(" in CPU
assert "owned && r31 == s_post_mr_join.provider.tcb" in observer
assert "s_post_mr_join.predicate_record(pc, current_valid," in observer
assert "ns_m18_vm_postpublish_receipt_postanchor_active()" not in observer
ordered(
    observer,
    "ns_post_mr_sc_next_exact_pc()",
    "s_post_mr_join.sc_census.instruction(pc, current_valid,",
)
assert "(uint32_t)regs->gpr[15], (uint32_t)regs->srr0" in observer
assert '"UNMEASURED"' in CPU
assert '"INCONCLUSIVE"' in CPU
assert "complete=%u failed=%llu mismatch=%u invalid=%u" in CPU
assert "unmatched-dispatch=%llu" in CPU
assert "row = &rows[count - 1u]" in STATE
assert "++order_violation" in STATE
assert "unknown_depth = 1" in STATE
assert "selector >= 0xfffffffdu" in STATE
assert "special_samples[si]" in STATE
assert "selector >= 0x86u" in STATE
assert "selector-range-invalid=%llu" in CPU
assert "SPECIAL-NONGENERIC" in CPU
assert "terminal-observed=0" in CPU
assert "generic-callers=%llu" in CPU
assert "s_post_mr_join.sc_census.total_failed ||" in CPU
sc_scope = CPU[CPU.index("static uint32_t ns_post_mr_sc_next_exact_pc(void)"):
               CPU.index("static bool ns_post_mr_block_needs_exact")]
ordered(
    sc_scope,
    "s_post_mr_join.consumers == 0",
    "s_post_mr_join.sc_census.next_exact_pc()",
)
syscall_census = CPU[CPU.index('extern "C" void ns_post_mr_syscall'):
                     CPU.index("static uint32_t ns_post_mr_next_exact_pc")]
ordered(
    syscall_census,
    "s_post_mr_join.provider.tcb",
    "s_post_mr_join.consumers != 0",
    "ns_blue_ctx_rd(kdp - 8u, &current)",
    "s_post_mr_join.sc_census.caller(true, current_valid,",
)
ordered(
    EXECUTE_OPS[EXECUTE_OPS.index("void powerpc_cpu::execute_syscall"):],
    "ns_post_mr_syscall(regs_ptr(), pc());",
    "SheepExcSyscallVectorNk(pc(), regs().msr,",
    # WP3 Stage 3 (#3116) reads the interrupted r1/LR into locals first, because the
    # opt-in applier rewrites them; the shim still receives those same values.
    "const uint32 caller_r1 = gpr(1), caller_lr = lr();",
    "SheepExcSyscallShim(caller_r1, caller_lr, gpr(0), tnk.pc);",
)
assert '"[POST-MR-SC]' not in EXECUTE_OPS
for forbidden_write in ("vm_write_memory", "WriteMacInt", "regs->pc ="):
    assert forbidden_write not in observer
    assert forbidden_write not in syscall_census
decode_exact = CPU[CPU.index("NS_M18_DECODE_TRACE: this decode-cache block"):
                   CPU.index("The legacy Duff loop assumes", CPU.index("NS_M18_DECODE_TRACE: this decode-cache block"))]
ordered(
    decode_exact,
    "ns_post_mr_instruction(regs_ptr(), ipc, NsPostMrFe01Lifecycle::ROUTE_DECODE);",
    "bi->di[k].execute(this, bi->di[k].opcode);",
    "ipc == 0x00f24524u",
    "pc() != ipc + 4u",
    "break;",
)
tail_guard = decode_exact[decode_exact.index("ipc == 0x00f24524u"):
                          decode_exact.index("break;", decode_exact.index("ipc == 0x00f24524u"))]
assert "stage" not in tail_guard

print("post-makeready-join-source: PASS")
