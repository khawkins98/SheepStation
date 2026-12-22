/*
 *  test_cpu_boot_state.cpp - Unit test for CpuBootState warm-Restart reset
 *  and NS_USE_JIT=0 canonical-route refusal/fallback classification.
 */

#include <cassert>
#include <cstdio>

#include "../../kpx_cpu/src/cpu/ppc/cpu_boot_state.hpp"

int main()
{
	/* 1. Verify initial generation-1 defaults. */
	CpuBootState st;
	assert(st.probe68k_state == -1);
	assert(!st.dr68k_first_seen);
	assert(st.probe68k_prev == 0);
	assert(st.probe68k_hits == 0);
	assert(!st.dr_past_early_init);
	assert(!st.fw_handoff_done);
	assert(st.gate3_log_budget == 10);
	assert(st.restore_pending == -1);
	assert(!st.high_ifetch_logged);
	assert(st.dispatch_ring[0] == 0 && st.dispatch_ring[7] == 0);
	assert(st.dispatch_ring_idx == 0);
	assert(st.chain_log_budget == 20);
	assert(st.verify_divergence_budget == -1);
	assert(st.verify_pc_lo == 0 && st.verify_pc_hi == 0);
	assert(st.verify_pc_checked == 0);
	assert(st.verify_suppress_blocks == 0);
	assert(st.verify_cov[0] == 0 && st.verify_cov[5] == 0);
	assert(st.reported_pcs[0] == 0 && st.reported_n == 0);
	assert(st.jit_block_count == 0 && st.last_t == 0.0);
	assert(st.last_pc == 0 && st.stuck_count == 0);
	assert(st.prev_block_count == 0);
	assert(st.stall_last_compiled == 0 && st.stall_count == 0);
	assert(st.last_r24_page == 0 && st.r24_stuck == 0);
	assert(st.interp_block_count == 0 && st.interp_last_t == 0.0);
	assert(st.canonical_dispatch_count == 0);
	assert(!st.ijit_disabled_logged);

	/* 2. Dirty every field (simulating generation 1 runtime activity). */
	st.probe68k_state = 2;
	st.dr68k_first_seen = true;
	st.probe68k_prev = 0x50001234u;
	st.probe68k_hits = 8;
	st.dr_past_early_init = true;
	st.fw_handoff_done = true;
	st.gate3_log_budget = 0;
	st.restore_pending = 0;
	st.high_ifetch_logged = true;
	st.dispatch_ring[3] = 0x10004000u;
	st.dispatch_ring_idx = 5;
	st.chain_log_budget = 0;
	st.verify_divergence_budget = 3;
	st.verify_pc_lo = 0x10000000u;
	st.verify_pc_hi = 0x20000000u;
	st.verify_pc_checked = 1;
	st.verify_suppress_blocks = 4;
	st.verify_cov[2] = 99;
	st.reported_pcs[0] = 0xdeadbeefu;
	st.reported_n = 42;
	st.jit_block_count = 123456;
	st.last_t = 42.5;
	st.last_pc = 0x50100000u;
	st.stuck_count = 7;
	st.prev_block_count = 120000;
	st.stall_last_compiled = 900;
	st.stall_count = 3;
	st.last_r24_page = 0x68060000u;
	st.r24_stuck = 2;
	st.interp_block_count = 777;
	st.interp_last_t = 12.25;
	st.canonical_dispatch_count = 555;
	st.ijit_disabled_logged = true;

	/* 3. Warm-Restart reset() must restore exact generation-1 defaults. */
	st.reset();
	assert(st.probe68k_state == -1);
	assert(!st.dr68k_first_seen);
	assert(st.probe68k_prev == 0);
	assert(st.probe68k_hits == 0);
	assert(!st.dr_past_early_init);
	assert(!st.fw_handoff_done);
	assert(st.gate3_log_budget == 10);
	assert(st.restore_pending == -1);
	assert(!st.high_ifetch_logged);
	assert(st.dispatch_ring[3] == 0 && st.dispatch_ring_idx == 0);
	assert(st.chain_log_budget == 20);
	assert(st.verify_divergence_budget == -1);
	assert(st.verify_pc_lo == 0 && st.verify_pc_hi == 0);
	assert(st.verify_pc_checked == 0 && st.verify_suppress_blocks == 0);
	assert(st.verify_cov[2] == 0);
	assert(st.reported_pcs[0] == 0 && st.reported_n == 0);
	assert(st.jit_block_count == 0 && st.last_t == 0.0);
	assert(st.last_pc == 0 && st.stuck_count == 0);
	assert(st.prev_block_count == 0);
	assert(st.stall_last_compiled == 0 && st.stall_count == 0);
	assert(st.last_r24_page == 0 && st.r24_stuck == 0);
	assert(st.interp_block_count == 0 && st.interp_last_t == 0.0);
	assert(st.canonical_dispatch_count == 0);
	assert(!st.ijit_disabled_logged);

	/* 4. NS_USE_JIT=0 canonical-route classification (no mid-run abort). */
	static_assert(classify_ijit_when_jit_disabled(true, false) == IjitUseJitAction::AllowJit,
	              "JIT enabled allows canonical route");
	static_assert(classify_ijit_when_jit_disabled(true, true) == IjitUseJitAction::AllowJit,
	              "JIT enabled allows canonical route post-publish");
	static_assert(classify_ijit_when_jit_disabled(false, false) == IjitUseJitAction::StartupRefusal,
	              "Explicit A64 route with NS_USE_JIT=0 must refuse at startup");
	static_assert(classify_ijit_when_jit_disabled(false, true) == IjitUseJitAction::FallbackToInterpret,
	              "Mid-run VM shadow under NS_USE_JIT=0 must fall back to interpreter");

	std::printf("test_cpu_boot_state: PASS\n");
	return 0;
}
