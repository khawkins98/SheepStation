#include "jit_phase_work_state.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	JitPhaseWorkCounters start = {
		10, 20, 30, 40, 50, 60, 70, 80, 90
	};
	JitPhaseWorkCounters total = {
		11, 22, 33, 44, 55, 66, 77, 88, 99
	};
	const JitPhaseWorkCounters delta = jit_phase_work_delta(total, start);
	assert(delta.compile_attempts == 1);
	assert(delta.compile_complete == 2);
	assert(delta.invalidation_calls == 3);
	assert(delta.invalidation_chain_sites_scanned == 4);
	assert(delta.invalidation_blocks_scanned == 5);
	assert(delta.invalidation_chains_reverted == 6);
	assert(delta.invalidation_blocks_invalidated == 7);
	assert(delta.invalidation_write_windows == 8);
	assert(delta.invalidation_flushed_bytes == 9);

	const JitPhaseWorkCounters zero = jit_phase_work_delta(total, total);
	assert(zero.compile_attempts == 0 && zero.compile_complete == 0);
	assert(zero.invalidation_calls == 0);
	assert(zero.invalidation_chain_sites_scanned == 0);
	assert(zero.invalidation_blocks_scanned == 0);
	assert(zero.invalidation_chains_reverted == 0);
	assert(zero.invalidation_blocks_invalidated == 0);
	assert(zero.invalidation_write_windows == 0);
	assert(zero.invalidation_flushed_bytes == 0);

	const JitPhaseChainSiteCounters chain_start = {17, 131072};
	const JitPhaseChainSiteCounters chain_end = {23, 131072};
	const JitPhaseChainSiteCounters chain_delta =
		jit_phase_chain_site_delta(chain_end, chain_start);
	assert(chain_delta.dropped == 6);
	assert(chain_delta.high_water == 0); // The pool can be full before START.
	const JitPhaseChainSiteCounters growth_end = {23, 196608};
	const JitPhaseChainSiteCounters growth =
		jit_phase_chain_site_delta(growth_end, chain_start);
	assert(growth.dropped == 6);
	assert(growth.high_water == 65536);

	puts("jit-phase-work-state: PASS");
	return 0;
}
