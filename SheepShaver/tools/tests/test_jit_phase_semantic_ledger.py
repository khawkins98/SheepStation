#!/usr/bin/env python3
"""Guard #536's structural phase boundaries and production seam ownership.

Platform delta/report behavior is exercised by ``make test-phase-ledger-state``.
This residual audit keeps properties a state test cannot see: exact generated
boundary placement and delegation from the authentic guest/device producers.
"""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
JIT = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
UNIX = ROOT / "src/Unix/newworld_bus_wiring.cpp"


class JitPhaseSemanticLedgerCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.jit = JIT.read_text()
        cls.unix = UNIX.read_text()

    def find(self, haystack, needle, start=0):
        try:
            return haystack.index(needle, start)
        except ValueError:
            self.fail(f"could not find code under test: {needle!r}")

    def require(self, haystack, needle):
        return self.find(haystack, needle)

    def test_boundary_call_is_exact_site_and_half_open(self):
        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        body = self.jit[compile_start:]
        poll = self.find(body, "emit_entry_spcflags_poll(jit, pc);")
        arm = self.find(body, "if (phase_auto_site)", poll)
        call = self.find(body, "ppc_jit_aarch64_profile_phase_auto_boundary", arm)
        count = self.find(body, "&prof_slot->count", call)
        self.assertLess(poll, arm)
        self.assertLess(arm, call)
        self.assertLess(call, count)
        self.require(body[poll:count], "[START, STOP)")

    def test_ordinary_codegen_has_no_boundary_call(self):
        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        body = self.jit[compile_start:]
        condition = "pc == jit_phase_auto_start_pc || pc == jit_phase_auto_stop_pc"
        self.assertEqual(body.count(condition), 1)
        self.assertEqual(
            body.count("&ppc_jit_aarch64_profile_phase_auto_boundary"), 1
        )
        self.require(body, "const bool phase_auto_site = prof_slot")
        self.require(body, "if (phase_auto_site)")

    def test_span_is_exact_site_default_off_and_post_poll(self):
        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        body = self.jit[compile_start:]
        poll = self.find(body, "emit_entry_spcflags_poll(jit, pc);")
        span_guard = self.find(body, "if (phase_span_site)", poll)
        span_call = self.find(
            body, "&ppc_jit_aarch64_profile_phase_span_boundary", span_guard
        )
        count = self.find(body, "&prof_slot->count", span_call)
        self.assertLess(poll, span_guard)
        self.assertLess(span_guard, span_call)
        self.assertLess(span_call, count)
        self.assertEqual(
            body.count("pc == jit_phase_span_entry_pc || pc == jit_phase_span_return_pc"),
            1,
        )
        self.assertEqual(
            body.count("&ppc_jit_aarch64_profile_phase_span_boundary"), 1
        )
        self.require(body, "Only these\n\t * two blocks emit clock-taking calls")

    def test_span_is_truthful_and_inclusive(self):
        helper_start = self.find(
            self.jit, 'extern "C" void ppc_jit_aarch64_profile_phase_span_boundary'
        )
        helper_end = self.find(self.jit, "/* find-or-create the slot", helper_start)
        helper = self.jit[helper_start:helper_end]
        state_done = self.require(helper, "if (state == 2)")
        done_return = self.find(helper, "return;", state_done)
        pre_start = self.require(helper, "if (state == 0)")
        observe = self.find(helper, "jit_phase_span.observe_before_start", pre_start)
        pre_start_return = self.find(helper, "return;", observe)
        clock = self.find(helper, "clock_gettime(CLOCK_MONOTONIC, &now)", observe)
        enter = self.find(helper, "jit_phase_span.enter(now_ns, args)", clock)
        leave = self.find(helper, "jit_phase_span.leave(now_ns)", enter)
        self.assertLess(state_done, done_return)
        self.assertLess(done_return, pre_start)
        self.assertLess(pre_start, observe)
        self.assertLess(observe, pre_start_return)
        self.assertLess(pre_start_return, clock)
        self.assertLess(observe, clock)
        self.assertLess(clock, enter)
        self.assertLess(enter, leave)
        self.assertEqual(helper.count("jit_phase_span.observe_before_start("), 2)
        self.assertEqual(helper.count("jit_phase_span.enter("), 1)
        self.assertEqual(helper.count("jit_phase_span.leave("), 1)

        begin_start = self.find(self.jit, "static void jit_phase_begin(uint64_t epoch)")
        begin_end = self.find(self.jit, "static void jit_phase_end(uint64_t epoch)", begin_start)
        begin = self.jit[begin_start:begin_end]
        self.require(begin, "jit_phase_span.begin(")
        self.assertEqual(begin.count("jit_phase_span.begin("), 1)
        end_end = self.find(self.jit, "/* Called only by the two explicitly armed", begin_end)
        end = self.jit[begin_end:end_end]
        self.require(end, "jit_phase_span.end(")
        self.assertEqual(end.count("jit_phase_span.end("), 1)

        freeze_start = self.find(self.jit, "static void jit_phase_freeze(uint64_t epoch)")
        freeze_end = self.find(self.jit, "static void jit_phase_begin(uint64_t epoch)", freeze_start)
        freeze = self.jit[freeze_start:freeze_end]
        # The extracted state owns the measurements, while this freeze step owns
        # their public JSON snapshot. Pin every bridge so a newly callable helper
        # cannot pass while production quietly publishes stale legacy fields.
        for destination, source in {
            "span_total_ns": "total_ns",
            "span_max_ns": "max_ns",
            "span_entries": "entries",
            "span_completed": "completed",
            "span_unmatched_returns": "unmatched_returns",
            "span_nested_entries": "nested_entries",
            "span_stack_overflow": "stack_overflow",
            "span_open_depth": "depth",
            "span_union_ns": "union_ns",
            "span_clipped_start_depth": "clipped_start_depth",
            "span_clipped_end_depth": "clipped_end_depth",
            "span_max_entry_ordinal": "max_entry_ordinal",
        }.items():
            self.require(freeze, f"next.{destination} = jit_phase_span.{source};")
        self.require(
            freeze,
            "next.span_min_ns = jit_phase_span.completed ? jit_phase_span.min_ns : 0;",
        )
        copy = self.require(
            freeze,
            "memcpy(next.span_max_entry_gprs, jit_phase_span.max_entry_gprs,",
        )
        self.require(freeze[copy:], "sizeof(next.span_max_entry_gprs)")
        self.require(self.jit, "INCLUSIVE span")
        self.require(self.jit, '"coverage\\\":\\\"inclusive-host-monotonic')
        self.require(self.jit, "expected continuation")
        self.require(self.jit, '"unionSeconds\\\":%.9f')
        self.require(self.jit, "START clips an already-open frame")
        self.require(self.jit, '"maxEntryGprs\\\":[')
        self.require(self.jit, "for (unsigned guest_r = 3, arg_x = 1")

    def test_requested_pcs_survive_top_n_cutoff(self):
        self.require(self.jit, "requestedBlocks")
        freeze_start = self.find(self.jit, "static void jit_phase_freeze(uint64_t epoch)")
        freeze_end = self.find(self.jit, "static void jit_phase_begin(uint64_t epoch)", freeze_start)
        freeze = self.jit[freeze_start:freeze_end]
        delegate = self.require(freeze, "next.requested_n = jit_phase_requested.freeze(")
        # Passing TOP_MAX here would make the helper itself test green while
        # production searched only the first 100 raw hash slots. Pin the full
        # slot-table extent that gives a cold requested landmark its meaning.
        self.require(
            freeze[delegate:],
            "jit_prof_slots, jit_prof_words, JIT_PROF_SLOTS, next.requested)",
        )
        self.assertEqual(freeze.count("jit_phase_requested.freeze("), 1)

        add_start = self.find(self.jit, "static void jit_phase_add_requested_pc(uint32_t pc)")
        add_end = self.find(self.jit, "static bool jit_phase_parse_pc", add_start)
        add = self.jit[add_start:add_end]
        self.require(add, "jit_phase_requested.add(pc)")
        self.assertEqual(add.count("jit_phase_requested.add("), 1)
        self.require(self.jit, "zero means zero executions")

    def test_relocation_safe_follower_is_default_off_and_post_poll(self):
        compile_start = self.find(self.jit, "bool ppc_jit_aarch64_compile(")
        body = self.jit[compile_start:]
        resolve = self.find(body, "if (jit_target_words_enabled)")
        prologue = self.find(body, "/* Prologue: save callee-saved regs", resolve)
        poll = self.find(body, "emit_entry_spcflags_poll(jit, pc);", prologue)
        site = self.find(body, "if (target_words_site)", poll)
        helper = self.find(body, "&ppc_jit_aarch64_target_words_hit", site)
        count = self.find(body, "&prof_slot->count", helper)
        self.assertLess(resolve, prologue)
        self.assertLess(poll, site)
        self.assertLess(site, helper)
        self.assertLess(helper, count)
        self.require(self.jit, "if (!env || !*env)\n\t\treturn;")
        self.require(body[poll:helper], "matches=0 explicitly")

        # Relocated CFM entry arguments alone do not identify the fragment that
        # called an exported routine.  Caller LR plus the live stack/TOC make
        # that provenance measurable without a guessed static TOC.
        target_hook = body[site:helper]
        self.require(target_hook, "a64_ldr_w_imm(jit.emit, 5, RSTATE, PPCR_LR);")
        self.require(target_hook, "a64_ldr_w_imm(jit.emit, 6, RSTATE, PPCR_GPR(1));")
        self.require(target_hook, "a64_ldr_w_imm(jit.emit, 7, RSTATE, PPCR_GPR(2));")
        for subject in (
            "lr=%08x r1=%08x r2=%08x",
            "caller-code lr=%08x words=",
            "vm_read_memory_4(addr)",
            "LR is valid at a real function entry",
            'getenv("NS_JIT_TARGET_WORDS_R4_WORDS")',
            "r4-words addr=%08x words=",
            "invalid R4 word count",
            "PPC r3-r12 are call-clobbered",
            "a pointer label does not survive a call",
            "offset > 252",
            "inspect one named field, not an",
            'getenv("NS_JIT_TARGET_WORDS_R3_PTR_WORD_OFFSET")',
            "offset > 0x100000",
            'getenv("NS_JIT_TARGET_WORDS_QUIET")',
            "exit-time sample instead of turning the observer",
            "r3PtrSamples=%llu",
            "#define JIT_TARGET_WORDS_MAX 16",
            "prologues collide across large CodeWarrior",
            "ABI guard: r3/r4 words describe the matched",
        ):
            self.require(self.jit, subject)

    def test_relocation_safe_follower_fails_loudly(self):
        for truth_guard in (
            "additional match pc=%08x",
            "summary matches=%u",
            "follower without a preceding entry",
            "invalid aligned follower delta",
        ):
            self.require(self.jit, truth_guard)

    def test_auto_and_rpc_cannot_mix(self):
        request_start = self.find(
            self.jit, "bool ppc_jit_aarch64_profile_phase_request("
        )
        request = self.jit[request_start:request_start + 1500]
        self.require(request, "jit_phase_auto_start_pc != 0")
        self.require(request, "mutually exclusive")

    def test_platform_hooks_delegate_to_callable_state(self):
        start = self.find(self.unix, "/* #536 phase-local semantic ledger.")
        end = self.find(self.unix, "/* #537 exact platform delta", start)
        ledger = self.unix[start:end]
        self.require(ledger, "ppc_jit_platform_profile_phase_start")
        self.require(ledger, "ppc_jit_platform_profile_phase_stop")
        self.require(ledger, "ns_phase_platform_build_delta(")
        self.require(ledger, "ns_phase_platform_format_json(")
        self.require(ledger, "ns_phase_ata_capture(&ns_phase_ata_start)")
        self.require(ledger, "ns_phase_ata_capture(&end)")
        self.require(ledger, "No command, sector")
        self.assertNotIn(
            "end.reads - ns_phase_ata_start.reads",
            ledger,
            "production hooks must not rederive the callable delta policy",
        )

    def test_whole_boot_platform_delta_uses_authentic_phase_producers(self):
        start = self.find(self.unix, "/* #537 exact platform delta")
        end = self.find(self.unix, "// #449 exploration", start)
        ledger = self.unix[start:end]
        self.require(ledger, '"boot_volume_mount_continuation"')
        self.require(ledger, '"sysv_identified"')
        self.require(ledger, "ns_phase_ata_capture")
        self.require(ledger, "ns_phase_platform_build_delta")
        self.require(ledger, "ns_phase_platform_format_json")
        self.require(ledger, "private snapshot")
        self.require(ledger, "adds no per-access work")
        self.require(ledger, "[BOOT-PHASE-PLATFORM]")

    def test_phase_host_sample_is_attribution_only_and_poll_qualified(self):
        harness = (ROOT / "e2e/run_newworld.py").read_text()
        self.require(harness, '"--boot-phase-sample"')
        self.require(harness, "validate_emulator_pid")
        self.require(harness, "poll-delayed sampled subinterval")
        self.require(harness, "not an exact phase duration")

    def test_resume_ledger_and_redundant_write_negative_are_explicit(self):
        glue = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        self.require(glue, "removed about 3.8M writes per launch but timing was")
        self.require(glue, "NS_RESUME_RESET_BOTH_EQUAL")
        self.require(glue, "NS_RESUME_RESET_WRITES")

    def test_lightweight_rpc_ledger_emits_no_generated_counters(self):
        self.require(self.jit, "NS_JIT_PHASE_LEDGER")
        self.require(self.jit, "semantic-ledger-only")
        self.require(self.jit, "if (jit_profile_enabled) {")
        self.require(self.jit, "lightweight semantic ledger enabled (no generated counters)")

    def test_lightweight_ledger_delegates_aggregate_jit_work(self):
        for field in (
            '"jitWork\\\":{',
            '"compileAttempts\\\":%llu',
            '"compileComplete\\\":%llu',
            '"invalidationCalls\\\":%llu',
            '"chainSitesScanned\\\":%llu',
            '"blocksScanned\\\":%llu',
            '"chainsReverted\\\":%llu',
            '"blocksInvalidated\\\":%llu',
            '"writeWindows\\\":%llu',
            '"flushedBytes\\\":%llu',
        ):
            self.require(self.jit, field)
        freeze_start = self.find(self.jit, "static void jit_phase_freeze(uint64_t epoch)")
        freeze_end = self.find(self.jit, "static void jit_phase_begin(uint64_t epoch)", freeze_start)
        freeze = self.jit[freeze_start:freeze_end]
        self.require(freeze, "jit_phase_work_delta(jit_phase_work_total, jit_phase_work_start)")
        self.assertEqual(
            freeze.count("jit_phase_work_delta("),
            1,
            "could not find code under test exactly once: phase STOP work-delta delegate",
        )
        for field in (
            "compile_attempts",
            "compile_complete",
            "invalidation_calls",
            "invalidation_chain_sites_scanned",
            "invalidation_blocks_scanned",
            "invalidation_chains_reverted",
            "invalidation_blocks_invalidated",
            "invalidation_write_windows",
            "invalidation_flushed_bytes",
        ):
            self.require(freeze, f"next.{field} = work.{field}")

        begin_start = freeze_end
        begin_end = self.find(self.jit, "static void jit_phase_end(uint64_t epoch)", begin_start)
        begin = self.jit[begin_start:begin_end]
        baseline = self.require(begin, "jit_phase_work_start = jit_phase_work_total")
        publish = self.require(begin, "jit_phase_state.store(1, std::memory_order_release)")
        self.assertLess(baseline, publish)

        # Existing cumulative chain-site counters are sampled only at the
        # quiescent phase boundaries; the JSON fields remain phase-local even
        # when saturation occurred before START.
        chain_start = self.require(begin, "jit_phase_chain_sites_start.dropped = chain_sites_dropped")
        self.assertLess(chain_start, publish)
        self.require(freeze, "next.chain_sites_end.dropped = chain_sites_dropped")
        self.require(freeze, "jit_phase_chain_site_delta(")
        for field in (
            '"chainSitePool\\\":{',
            '"highWaterStart\\\":%u',
            '"highWaterEnd\\\":%u',
            '"highWaterIncrease\\\":%u',
            '"droppedStart\\\":%llu',
            '"droppedEnd\\\":%llu',
            '"droppedDuringPhase\\\":%llu',
        ):
            self.require(self.jit, field)

        # Raw unsigned STOP-minus-START is valid only because this total is
        # process-lifetime cumulative. Reject reset assignments at the topology
        # layer; the callable unit deliberately does not invent discontinuity
        # policy for an invariant production says cannot occur.
        reset_assignment = re.compile(
            r"\bjit_phase_work_total(?:\.[A-Za-z0-9_]+)?\s*=(?!=)"
        )
        self.assertIsNone(
            reset_assignment.search(self.jit),
            "cumulative jit_phase_work_total must not be reset or assigned",
        )
        self.assertNotRegex(
            self.jit,
            r"memset\s*\(\s*&jit_phase_work_total\b",
            "cumulative jit_phase_work_total must not be reset with memset",
        )
        self.require(self.jit, "jit_profile_enabled || jit_phase_ledger_enabled")


if __name__ == "__main__":
    unittest.main()
