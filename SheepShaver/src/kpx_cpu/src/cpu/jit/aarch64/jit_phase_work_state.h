#ifndef NEWSHEEP_JIT_PHASE_WORK_STATE_H
#define NEWSHEEP_JIT_PHASE_WORK_STATE_H

#include <stdint.h>

/* Cumulative process-local work counters. They are never reset: phase START
 * copies a baseline and STOP subtracts it, so unsigned interval subtraction is
 * valid by construction and does not need the platform ledger's external-
 * producer discontinuity policy. */
struct JitPhaseWorkCounters {
	uint64_t compile_attempts;
	uint64_t compile_complete;
	uint64_t invalidation_calls;
	uint64_t invalidation_chain_sites_scanned;
	uint64_t invalidation_blocks_scanned;
	uint64_t invalidation_chains_reverted;
	uint64_t invalidation_blocks_invalidated;
	uint64_t invalidation_write_windows;
	uint64_t invalidation_flushed_bytes;
};

/* Snapshot existing process-lifetime metadata counters only at phase
 * boundaries. A dropped site is an unregistered future direct edge, not a
 * counted execution of the dispatcher; high-water is a historical maximum,
 * not the number of live sites at either boundary. */
struct JitPhaseChainSiteCounters {
	uint64_t dropped;
	uint32_t high_water;
};

static inline JitPhaseChainSiteCounters jit_phase_chain_site_delta(
	const JitPhaseChainSiteCounters &end,
	const JitPhaseChainSiteCounters &start)
{
	JitPhaseChainSiteCounters out = {};
	out.dropped = end.dropped - start.dropped;
	out.high_water = end.high_water - start.high_water;
	return out;
}

static inline JitPhaseWorkCounters jit_phase_work_delta(
	const JitPhaseWorkCounters &total, const JitPhaseWorkCounters &start)
{
	JitPhaseWorkCounters out = {};
#define NS_JIT_PHASE_WORK_DELTA(field) out.field = total.field - start.field
	NS_JIT_PHASE_WORK_DELTA(compile_attempts);
	NS_JIT_PHASE_WORK_DELTA(compile_complete);
	NS_JIT_PHASE_WORK_DELTA(invalidation_calls);
	NS_JIT_PHASE_WORK_DELTA(invalidation_chain_sites_scanned);
	NS_JIT_PHASE_WORK_DELTA(invalidation_blocks_scanned);
	NS_JIT_PHASE_WORK_DELTA(invalidation_chains_reverted);
	NS_JIT_PHASE_WORK_DELTA(invalidation_blocks_invalidated);
	NS_JIT_PHASE_WORK_DELTA(invalidation_write_windows);
	NS_JIT_PHASE_WORK_DELTA(invalidation_flushed_bytes);
#undef NS_JIT_PHASE_WORK_DELTA
	return out;
}

#endif
