/*
 * Private live authority for one uncached canonical AArch64 compile attempt.
 *
 * The caller can ask only for the current CPU fetch followed by contiguous
 * candidate words.  CPU/PML snapshots, walkers, physical readers, endpoint
 * receipts, and opcodes retained for final closure never leave the
 * implementation translation unit.
 */
#ifndef GUEST_INSTRUCTION_JIT_LIVE_H
#define GUEST_INSTRUCTION_JIT_LIVE_H

#include "guest_isi_live.h"

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

namespace newsheep {
namespace nkdr {
namespace internal {

/* Detail companion to the unchanged GUEST-IJIT entry-fault line. The caller
 * validates the outcome first and supplies the CPU MSR before applying the plan;
 * plan.msr() is the handler's MSR, not evidence of the original IR state. */
void guest_instruction_jit_live_report_entry_fault(
	FILE *stream, uint32_t fetch_pc, uint32_t pre_msr,
	const GuestIsiLiveOutcome &outcome);

enum class GuestInstructionJitLiveEntryStatus : uint8_t {
	Invalid = 0,
	EntryCompleted,
	FaultAtEntry,
	Rejected,
	Fatal
};

enum class GuestInstructionJitLiveProbeStatus : uint8_t {
	Invalid = 0,
	Word,
	StopAtCandidate,
	ArchitecturalFaultAtEntry,
	Rejected,
	Fatal
};

enum class GuestInstructionJitLiveStopCause : uint8_t {
	None = 0,
	BoundaryResolved,
	BoundaryNeedsReferenced,
	BoundaryFault,
	ObserverTarget
};

enum class GuestInstructionJitLiveFinalizeStatus : uint8_t {
	Invalid = 0,
	Ready,
	Discarded,
	Rejected,
	Fatal
};

/* Cache process intent only.  The execution query always composes it with the
 * existing sealed instruction/ISI route; intent alone grants no authority. */
bool guest_instruction_jit_live_route_requested(void);
bool guest_instruction_jit_live_route_enabled_slow(void);

}  // namespace internal
}  // namespace nkdr
}  // namespace newsheep

extern "C" uint8_t g_guest_instruction_jit_live_route_ready;
extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag;

namespace newsheep {
namespace nkdr {
namespace internal {

/* Inline fast-path for C dispatch loops: once #1366 receipts are registered and
 * NS_GUEST_INSTRUCTION_A64 is off, VM-off (ns_m18_vm_shadow_active_flag == 0)
 * cannot enable the live route.  Falls through to guest_instruction_jit_live_route_enabled_slow()
 * on the first call, when NS_GUEST_INSTRUCTION_A64=1, or once VM shadow publishes. */
static inline bool guest_instruction_jit_live_route_enabled(void) {
	if (__builtin_expect(g_guest_instruction_jit_live_route_ready != 0 &&
	                     ns_m18_vm_shadow_active_flag == 0, 1))
		return false;
	return guest_instruction_jit_live_route_enabled_slow();
}

class GuestInstructionJitLiveSession;
bool guest_instruction_jit_live_set_observer_stop(
	GuestInstructionJitLiveSession *session, uint32_t stop_before_pc);

class GuestInstructionJitLiveSession {
public:
	/* Invalid output placeholder.  Only begin() can mint a nonzero token. */
	GuestInstructionJitLiveSession()
		: token_(0), entry_status_(GuestInstructionJitLiveEntryStatus::Invalid),
		  entry_pc_(0), stop_cause_(GuestInstructionJitLiveStopCause::None),
		  has_entry_outcome_(false), entry_outcome_(), data_real_mode_(false) {}

	GuestInstructionJitLiveEntryStatus entry_status() const {
		return entry_status_;
	}
	uint32_t entry_pc() const { return entry_pc_; }
	GuestInstructionJitLiveStopCause stop_cause() const {
		return stop_cause_;
	}
	bool has_entry_outcome() const { return has_entry_outcome_; }
	/* Derived from the sealed entry CPU snapshot; no raw MSR or mutable live
	 * state escapes. Finalize rebinds it to the same snapshot before promotion. */
	bool data_real_mode() const { return data_real_mode_; }
	const GuestIsiLiveOutcome &entry_outcome() const {
		return entry_outcome_;
	}

private:
	GuestInstructionJitLiveSession(
		uint64_t token, GuestInstructionJitLiveEntryStatus entry_status,
		uint32_t entry_pc, bool has_entry_outcome,
		const GuestIsiLiveOutcome &entry_outcome,
		bool data_real_mode = false)
		: token_(token), entry_status_(entry_status), entry_pc_(entry_pc),
		  stop_cause_(GuestInstructionJitLiveStopCause::None),
		  has_entry_outcome_(has_entry_outcome),
		  entry_outcome_(entry_outcome), data_real_mode_(data_real_mode) {}

	friend GuestInstructionJitLiveSession
	guest_instruction_jit_live_begin(void);
	friend GuestInstructionJitLiveProbeStatus
	guest_instruction_jit_live_probe(void *, uint32_t, uint32_t *);
	friend bool guest_instruction_jit_live_set_observer_stop(
		GuestInstructionJitLiveSession *, uint32_t);
	friend GuestInstructionJitLiveFinalizeStatus
	guest_instruction_jit_live_finalize(GuestInstructionJitLiveSession *);
	friend void guest_instruction_jit_live_discard(
		GuestInstructionJitLiveSession *);

	uint64_t token_;
	GuestInstructionJitLiveEntryStatus entry_status_;
	uint32_t entry_pc_;
	GuestInstructionJitLiveStopCause stop_cause_;
	bool has_entry_outcome_;
	GuestIsiLiveOutcome entry_outcome_;
	bool data_real_mode_;
};

/* Requestless: the Effective source is always the actual TLS CPU current PC. */
GuestInstructionJitLiveSession guest_instruction_jit_live_begin(void);

/* Default-off compiler boundary: after a completed entry, request that one
 * later contiguous candidate remain wholly unprobed and become the next
 * canonical dispatch. Zero is deliberately not a request. */
bool guest_instruction_jit_live_set_observer_stop(
	GuestInstructionJitLiveSession *session, uint32_t stop_before_pc);

/* Callback-shaped compiler seam. `opaque` must be the exact session returned by
 * begin().  The first request is the entry PC; later requests are contiguous.
 * StopAtCandidate never writes `out_opcode`. */
GuestInstructionJitLiveProbeStatus guest_instruction_jit_live_probe(
	void *opaque, uint32_t ea, uint32_t *out_opcode);

/* Consumes the active authority on every entry outcome.  Ready is possible only
 * for EntryCompleted after at least one Word and complete final closure. */
GuestInstructionJitLiveFinalizeStatus guest_instruction_jit_live_finalize(
	GuestInstructionJitLiveSession *session);

/* ---------------------------------------------------------------------------
 * #1151 canonical translation cache (NS_IJIT_CACHE, NewWorld-DEFAULT-ON since
 * the four-gate #1151 graduation; `NS_IJIT_CACHE=0` opts out).  It is the
 * downstream end of the chain whose upstream is the three span predicates.
 *
 * The lane's standing invariant is unchanged and is NOT relaxed:
 *   "Once the VM publishes a shadow mapping, raw PC-keyed JIT lookup is no
 *    longer authoritative: the same EA may name a different instruction after a
 *    live PTE change."
 * The authority that lets a canonical block execute has always been finalize()'s
 * re-validation - live CPU/PML pair identity plus, per recorded word, a fresh
 * architectural walk, a fresh endpoint read and an exact opcode compare.  This
 * cache re-uses EXACTLY that certification against a record set retained from an
 * earlier session.  A hit therefore executes only what finalize() would have
 * certified this instant; any live PTE change, any SR/BAT/SDR1/MSR change, any
 * byte change and any cleared PTE R bit makes some record fail and forces the
 * full uncached path.  Nothing is chained and nothing is published to the legacy
 * PC-keyed pool.
 *
 * Records still never leave this translation unit; only opaque block metadata
 * crosses the boundary.
 * ------------------------------------------------------------------------ */
struct GuestInstructionJitLiveCachedBlock {
	void *code;
	size_t code_size;
	uint32_t ppc_end_pc;
	int32_t n_insns;
	uint8_t compile_status;
	uint8_t stop_cause;
	uint64_t code_generation;
	uint64_t execution_token;
};

/* Read-only #1164 ceiling for a future guarded real-mode chain. A candidate
 * still needs a native entry guard and all dispatcher seams; this grants no
 * execution authority. Counts are zero when the opt-in census is not armed. */
struct GuestInstructionJitRealChainCensus {
	uint64_t cache_hits;
	uint64_t consecutive_edges;
	uint64_t ir_off_hits;
	uint64_t all_real_hits;
	uint64_t candidate_hits;
	uint64_t candidate_edges;
	uint64_t candidate_records;
	uint64_t candidate_instructions;
	/* #1164 Track 3 stage (a): per-edge admission ceiling. The source is the
	 * previous cache-hit block, classified from its last executed opcode
	 * against the next PC. Fresh-compile sources count as src_unknown. An
	 * "admitted" edge needs all of the following: a static successor
	 * (b/bc/fallthrough), the same 4 KiB page, spcflags & 0x3EF clear
	 * before scheduler service, and an IR=0 target retained as a
	 * contiguous Word-only REAL RAM span outside the shadow window. This is
	 * an upper bound. It does not audit what the source block executed. */
	uint64_t src_unknown_edges;
	uint64_t src_branch_edges;
	uint64_t src_bc_edges;
	uint64_t src_fallthrough_edges;
	uint64_t src_indirect_edges;
	uint64_t src_other_edges;
	uint64_t static_same_page_edges;
	uint64_t static_same_page_spc_clear_edges;
	uint64_t static_same_page_bit4_only_edges;
	uint64_t admitted_edges;
	uint64_t admitted_strict_edges;
	uint64_t admitted_instructions;
};
bool guest_instruction_jit_live_real_chain_census_enabled(void);
void guest_instruction_jit_live_real_chain_entry(uint32_t pc);
/* `spcflags_before_service` is the raw spcflags word read just before the
 * dispatcher's check_spcflags(), i.e. what a native edge guard would see. */
void guest_instruction_jit_live_real_chain_exit(uint32_t next_pc,
	uint32_t spcflags_before_service = 0);
void guest_instruction_jit_live_real_chain_leave(void);
void guest_instruction_jit_live_real_chain_census(
	GuestInstructionJitRealChainCensus *out);

/* #1546 observer-only execution custody.  Failure never grants permission to,
 * nor withholds permission from, the canonical guest call. */
uint64_t guest_instruction_jit_live_execution_bind_fresh(
	uint32_t pc, const void *code, uint64_t code_generation);
bool guest_instruction_jit_live_execution_enter(
	uint64_t token, uint32_t pc, const void *code,
	uint64_t code_generation, const void *registers);
/* The generated A64 callback carries only its compile-time PPC PC.  The
 * adapter resolves the active runtime authority token and selected record; a
 * compile/cache token must never be embedded in generated code. */
bool guest_instruction_jit_live_execution_instruction_enter(
	uint64_t token, uint32_t pc, unsigned *record_index = 0);
bool guest_instruction_jit_live_execution_emitted_instruction_enter(
	uint32_t pc);
/* The collector's strong gate controls production codegen.  It is deliberately
 * a bool here: the ON/OFF retention mode belongs to the collector, while this
 * adapter only needs to know whether emitted observation is installed. */
bool guest_instruction_jit_live_execution_codegen_enabled(void);
bool guest_instruction_jit_live_execution_leave(uint64_t token);
bool guest_instruction_jit_live_execution_active(void);

/* Readonly adapter evidence for the private dispatch fixture.  It describes
 * observer activity only and cannot influence guest dispatch or registers. */
/* Structural test telemetry for the exact authority-dispatch fixture. It never
 * exposes literal-OFF access payloads; production output remains external. */
struct GuestInstructionJitLiveLedgerObservation {
	uint32_t ifetch_attempts, ifetch_results, iexec_enters;
	uint8_t armed, frozen, outcome, first_failure;
	uint8_t first_source_domain, first_source_status, first_source_fault,
		first_source_reject, first_walk_available, first_pa_known, first_backing_known;
	uint8_t first_transaction_present, first_transaction_status,
		first_transaction_fault, first_transaction_reject, first_candidate_present,
		first_candidate_known, first_endpoint_known, first_endpoint_kind, first_route;
};
bool guest_instruction_jit_live_access_ledger_observe(
	GuestInstructionJitLiveLedgerObservation *out);

struct GuestInstructionJitLiveExecutionObservation {
	uint64_t fresh_stage_count, cache_stage_count, cache_revalidated_count;
	uint64_t bind_count, enter_count, emitted_instruction_enter_count, leave_count;
	uint64_t postblock_checks, active_failures;
	uint64_t first_token, last_token;
	uint32_t first_record_index, last_record_index, first_pc, last_pc;
	uint8_t first_failure;
};
bool guest_instruction_jit_live_execution_observe(
	GuestInstructionJitLiveExecutionObservation *out);
/* #1634: NS_CHRP_ACCESS_LEDGER is read once and cached (a per-block getenv
 * cost ~65% of the CPU thread).  Anything that setenv/unsetenv's it after
 * startup MUST call the reload, or the previous mode stays in force. */
void ns_chrp_access_ledger_mode_reload(void);
/* Test-visible read of the cached NsChrpAccessMode (as uint8_t). */
uint8_t ns_chrp_access_ledger_mode_current(void);
/* Post-block assertion only: a stale active scope is recorded as capture
 * failure, never used to alter the selected guest path. */
bool guest_instruction_jit_live_execution_postblock_check(void);
/* Diagnostic custody state only; it never gates canonical execution. */
bool guest_instruction_jit_live_execution_incomplete(void);
/* NsChrpAuthorityFailure encoded as uint8_t; readonly diagnostic only. */
uint8_t guest_instruction_jit_live_execution_failure(void);
typedef void (*GuestInstructionJitLiveEntryFn)(void *registers);
void guest_instruction_jit_live_execute_block(
	uint64_t token, uint32_t pc, const void *code,
	uint64_t code_generation, GuestInstructionJitLiveEntryFn entry,
	void *registers);

bool guest_instruction_jit_live_cache_enabled(void);

/* Bit 0 of ppc_jit_aarch64_canonical_shape_epoch(): the VM-activation
 * boundaries are armed (the JIT then splits one-word blocks at the FE06/NK
 * bridge PCs).  The epoch's upper bits are the code-cache generation.  Named
 * here so every reader of the epoch agrees with ppc-jit.cpp, which builds it.
 * (#2239 introduced it for the D1 successor lookup; kept when D1 was removed.) */
static const uint64_t kCanonicalShapeEpochActivationArmed = 1u;

/* A hit revalidates every retained word before returning true.  `code_generation`
 * is the host code-cache flush counter: a rollover retires every cached pointer. */
bool guest_instruction_jit_live_cache_lookup(
	uint32_t pc, uint64_t code_generation,
	GuestInstructionJitLiveCachedBlock *out);

/* Retain the session most recently finalized Ready at `pc` together with the
 * emitted block.  Ignored unless the cache is enabled and that session was
 * retainable (no observer stop, bounded record count). */
void guest_instruction_jit_live_cache_commit(
	uint32_t pc, const GuestInstructionJitLiveCachedBlock *block);

void guest_instruction_jit_live_cache_counters(
	uint64_t *out_hits, uint64_t *out_misses, uint64_t *out_stale);

/* #2163: Fast hit-certification for all-REAL mode blocks. When enabled (default ON),
 * cached blocks whose records are all RESOLVED_REAL skip redundant per-record
 * CPU/PML snapshots, relying on the entry/exit live_pair bracket and memory span
 * opcode checks. NS_IJIT_FAST_HIT_CERT=0 falls back to legacy per-record walks. */
bool guest_instruction_jit_live_fast_hit_cert_enabled(void);
/* #1164: bracketed certification (default on; NS_IJIT_BRACKET_CERT=0 disarms): records skip their per-record
 * live-pair check, and one full live_pair_current closes the certification. */
bool guest_instruction_jit_live_bracket_cert_enabled(void);
void guest_instruction_jit_live_bracket_cert_reload(void);
void guest_instruction_jit_live_fast_hit_cert_reload(void);

/* Read-only diagnostic snapshot. `first_*` partitions successful post-shadow
 * cache hits by the first retained instruction; `record_*` covers every
 * retained record, including boundary lookahead. Zero hits cannot size a
 * route fraction even when lookup attempts are nonzero. */
struct GuestInstructionJitLiveRouteCensus {
	uint64_t attempts, hits, records;
	uint64_t first_ram_miss, first_bat, first_pte, first_real, first_rom, first_other;
	uint64_t record_word, record_ram_miss, record_rom_word;
	uint64_t record_rom_boundary, record_boundary_resolved;
	uint64_t record_boundary_needs_referenced, record_boundary_fault;
};
bool guest_instruction_jit_live_route_census_snapshot(
	GuestInstructionJitLiveRouteCensus *out);

/* Observational only (no authority, no gating): composition of the most
 * recently *finalized* session.  Returns the record count; *out_all_rom is set
 * to 1 when every record was a sealed-ROM word or ROM boundary, i.e. a realm
 * whose bytes are immutable for the life of the process.  Used by the
 * NS_IJIT_STATS instrument to size the reachable cacheable fraction. */
unsigned guest_instruction_jit_live_last_composition(unsigned *out_all_rom);

/* Compiler-local failure cleanup.  It can only retire authority; it never
 * validates or promotes a partially emitted block. */
void guest_instruction_jit_live_discard(
	GuestInstructionJitLiveSession *session);

} // namespace internal
} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_INSTRUCTION_JIT_LIVE_H */
