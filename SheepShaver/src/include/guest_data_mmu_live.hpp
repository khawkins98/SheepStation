/*
 * guest_data_mmu_live.hpp - Canonical live data-MMU transaction facade.
 *
 * The public surface is deliberately request-only. Callers cannot inject an
 * architectural snapshot, endpoint backend, physical reader, or pre-resolved
 * candidate. Platform geometry registration and complete low-map teardown
 * are process-lifecycle operations; instruction adapters use the request-only
 * transaction and preflight surfaces below within a real CPU execution scope.
 */
#ifndef GUEST_DATA_MMU_LIVE_HPP
#define GUEST_DATA_MMU_LIVE_HPP

#include "guest_data_mmu.hpp"
#include "namespace_admission.h"
#include <stdio.h>

namespace newsheep {
namespace nkdr {

/* Diagnostic RFI query only: no CPU/MSR installation, R/C updates or payload
 * access. Permission and registered RAM backing cover every byte. The actual
 * retried instruction still owns translation and transaction revalidation. */
enum class ProposedAccessStatus { Permitted, Denied, Unavailable, StateChanged, UnsupportedBacking, Invalid };
ProposedAccessStatus guest_data_mmu_live_proposed_access(
	uint32_t ea, unsigned width, bool write, uint32_t proposed_msr,
	uintptr_t expected_owner);

/* Entry-time diagnostic evidence only. Neither a resolved walk nor this
 * summary authorizes an access, installs a mapping, or claims copy completion. */
enum class NativeCopyEntryDispositionStatus {
	ObservedConsistent, Unavailable, Incoherent, Changed, InvalidExtent,
	PageCap, ReadCap, OutputCap, OutputFailure, BackendFailure
};
struct NativeCopyEntryObservationRequest {
	uint64_t run_nonce, entry_serial;
	uint32_t pc, opcode, source, destination, length, lr, ctr, r1, r24, sprg0, sprg3;
	bool shadow, arena, namespace_early_authority, canonical_authority;
};
struct NativeCopyEntryObservationSummary {
	NativeCopyEntryObservationSummary()
		: status(NativeCopyEntryDispositionStatus::Unavailable), passes(0), walks(0),
		  attempted_reads(0), emitted_bytes(0), completed_records(0) {}
	NativeCopyEntryDispositionStatus status;
	unsigned passes, walks, attempted_reads, emitted_bytes, completed_records;
};
/* CPU-thread-only, nonreentrant; geometry registration precedes execution.
 * FILE is an output destination, never a snapshot/backend injection surface. */
NativeCopyEntryDispositionStatus guest_data_mmu_live_observe_copy_entry(
	const NativeCopyEntryObservationRequest &, NativeCopyEntryObservationSummary *, FILE *);

/* Bounded diagnostic snapshot only: EA walk + private registered-RAM reads,
 * two identical read passes under full CPU/PML/geometry brackets. No R/C
 * updates or guest writes. Independent endpoints do not establish within-call
 * mapping continuity, actual backend PA, exclusivity or writer identity. */
struct CopyCallSnapshot {
    paged_mmu_arch_state_t cpu, pml;
    uintptr_t owner;
    uint64_t scope, geometry;
    uint32_t register_pc, lr, r1, sprg0, sprg3, size;
    uint8_t source[848], destination[848];
    paged_mmu_data_walk_t walks[4];
    unsigned walk_count;
    CopyCallSnapshot() : cpu(), pml(), owner(0), scope(0), geometry(0),
        register_pc(0), lr(0), r1(0), sprg0(0), sprg3(0), size(0),
        source(), destination(), walks(), walk_count(0) {}
};
NativeCopyEntryDispositionStatus guest_data_mmu_live_copy_call_snapshot(
    uint32_t source_ea, uint32_t destination_ea, unsigned size,
    CopyCallSnapshot *out);

/* CPU execution thread only. The private CPU-snapshot provider, corroborating
 * PML shadow, and device registry are not concurrent-dispatch APIs. */
DataTransactionResult guest_data_mmu_execute_live(
	const DataAccessRequest &request);

/* Read-only admission preflight against the real executing CPU and matching
 * PML registers. This is no access certificate: the transaction must consume
 * the original EA and revalidate translation, backing and R/C independently. */
admission::SpanEvaluation guest_data_mmu_live_evaluate_span(
	uint32_t ea, uint32_t width, VmDataAccessKind access);

/* One architectural memory operation whose byte span may be unaligned or cross
 * a page. The live implementation admits at most 32 bytes, preflights every
 * byte/page/permission/endpoint under one snapshot, and only then commits RAM.
 * Composite MMIO is rejected because device reads/writes cannot be rolled back. */
struct DataCompositeAccessRequest {
	DataCompositeAccessRequest()
		: source(), kind(AccessKind::Unknown), width(0), wrap_32bit(false),
		  fault_pc(0), bytes() {}
	GuestAddress source;
	AccessKind kind;
	uint8_t width;
	/* 32-bit PowerPC scalar/FP/multiple accesses wrap effective addresses
	 * modulo 2^32 across 0xffffffff -> 0x00000000; default callers keep false
	 * so explicit overflow rejection (AddressOverflow) remains intact. */
	bool wrap_32bit;
	uint32_t fault_pc;
	uint8_t bytes[32];
};

struct DataCompositeTransactionResult {
	DataCompositeTransactionResult()
		: status(DataTransactionStatus::Invalid), reject(DataRejectCause::None),
		  fault_result(), bytes() {}
	DataTransactionStatus status;
	DataRejectCause reject;
	/* Genuine scalar canonical fault for the first failing byte. It may be
	 * submitted to guest_dsi_live_execute because no endpoint committed. */
	DataTransactionResult fault_result;
	uint8_t bytes[32];
};

DataCompositeTransactionResult guest_data_mmu_execute_composite_live(
	const DataCompositeAccessRequest &request);

/*
 * #1170 Task-1a: read-only HTAB/PTE-state fingerprint for one guest EA at one
 * instant. Design doc docs/planning/newsheep/2026-09-06-1170-fault-chain-
 * design.md S3's stop condition ("retry without guest mapping production is a
 * stop") needs a way to answer "did the guest's own HTAB/PTE state relevant to
 * this EA change between a nested fault and its retry" -- S6 item 3 and S7's
 * Task-1a confirmed neither guest_data_mmu_live_capture_readable_memory_span
 * nor GuestDataMmuCpuSnapshot captures HTAB or PTE state, so this is new.
 *
 * This is deliberately NOT a general HTAB walker/dumper: it answers exactly
 * one question, for exactly one address, at exactly one instant, matching the
 * narrow scope every other #1170 diagnostic in this tree already uses (see
 * ns_nk_copy_dsisr_trace.h). Every field is copied verbatim from a real
 * paged_mmu_walk_data() walk against live guest register/memory state -- the
 * exact same read-only walk guest_data_mmu_live.cpp's own canonical
 * transactions already perform (final_walk_problem()) -- so this can never
 * synthesize, infer, or supply a PTE value (design doc S3/S4's no-synthetic-
 * completion rule).
 */
struct HtabPteFingerprint {
	HtabPteFingerprint()
		: valid(false), status(PAGED_MMU_DATA_INVALID_ARGUMENT),
		  pte0_address(0), pte1_address(0), pte0(0), pte1(0),
		  pte_secondary(false), pte_slot(0xffu) {}

	/* false when the capture could not run at all (no live CPU snapshot
	 * available, e.g. called off the CPU thread) OR when the walk itself
	 * failed (status == PAGED_MMU_DATA_INVALID_ARGUMENT/BACKEND_FAILURE,
	 * e.g. a physical read that could not be serviced) -- BLOCK-verdict fix,
	 * 2026-09-06: this used to be true whenever the CPU snapshot capture
	 * succeeded, even if the subsequent walk itself failed, which made a
	 * failed walk indistinguishable from a real "walk succeeded, nothing
	 * there" result once compared by
	 * guest_data_mmu_live_htab_pte_mapping_changed(). A genuine
	 * TranslationMiss/BAT-resolve/direct-store result IS a valid,
	 * successfully captured fingerprint, not a failure -- only the two named
	 * walk-level failure statuses (and a failed CPU-snapshot capture) mean
	 * `valid` is false. */
	bool valid;
	paged_mmu_data_walk_status_t status;
	uint32_t pte0_address;
	uint32_t pte1_address;
	uint32_t pte0;
	uint32_t pte1;
	bool pte_secondary;
	/* 0xff means "no PTE slot was selected", matching paged_mmu_data_walk_t's
	 * own convention (paged_mmu.h) -- never treat 0xff as slot zero. */
	uint8_t pte_slot;
};

/*
 * Captures guest_ea's HTAB/PTE state right now, via the live CPU's real
 * architectural register snapshot (SDR1/SR/BAT/MSR) and a read-only
 * paged_mmu_walk_data() walk against live guest physical memory.
 * write_access selects read-vs-write protection classification only, exactly
 * as paged_mmu_walk_data's own contract documents -- it does not select or
 * authorize an access, and this function never commits, mutates PTE R/C bits,
 * or otherwise changes architectural state. Returns false (and leaves
 * *out_fingerprint default/invalid) if the live CPU snapshot itself could not
 * be captured; out_fingerprint->valid is additionally false if the walk
 * itself failed (PAGED_MMU_DATA_INVALID_ARGUMENT/BACKEND_FAILURE) even though
 * this function still returns true in that case (the CPU snapshot *was*
 * captured -- only the walk failed). A resolved miss/BAT/PTE/protection walk
 * result is a successful, valid capture; only those two walk-failure statuses
 * are not.
 */
bool guest_data_mmu_live_capture_htab_pte_fingerprint(
	uint32_t guest_ea, bool write_access,
	HtabPteFingerprint *out_fingerprint);

/*
 * BLOCK-verdict fix (independent architecture review follow-up, 2026-09-06):
 * a two-way bool collapsed "definitely changed" (the retry legitimately
 * progressed) and "cannot tell, a walk failed" (the fingerprint itself is
 * unusable) into the SAME `true` value. Every caller that fed that `true`
 * into a "did the retry legitimately progress?" decision -- e.g.
 * ns_nk_copy_access.h's NsNkCopyAccessRetryRequiresStop() -- therefore could
 * never distinguish "this retry is fine, the mapping really did change" from
 * "I have no idea what happened here, an earlier walk failed" and treated
 * both as equally fine, which defeats the whole point of a fail-closed
 * check: an indeterminate comparison was silently accepted as a legitimate
 * completion instead of forcing a stop. This three-way result makes that
 * distinction explicit and non-collapsible at the type level.
 */
enum class FingerprintComparisonResult {
	/* Both fingerprints valid, agree on status, and identify the same (or no)
	 * PTE -- a real, verified "nothing changed here" result. */
	Unchanged,
	/* Both fingerprints valid and they disagree -- real, verified evidence of
	 * guest mapping production (or, for a changed non-PTE status, of a real
	 * walk-outcome change). This is the one value that may legitimately
	 * satisfy a "did production occur" check. */
	Changed,
	/* At least one fingerprint is invalid (its own capture/walk failed) --
	 * the comparison could not actually run. This is NOT evidence of change
	 * and must NEVER be treated as equivalent to Changed by a caller deciding
	 * whether a retry may proceed: an indeterminate result must force the
	 * same fail-closed stop path a caller would take for "no change". */
	IndeterminateFailure,
};

/*
 * Pure comparison, no I/O: does `after` show real evidence of guest mapping
 * production relative to `before`, for the same EA? This is the exact check
 * design doc S3 requires before a nested-fault retry's closure may be
 * accepted rather than stopped. Two fingerprints that agree on walk status
 * and (when either identifies a PTE slot) on the identified PTE's address and
 * contents compare as Unchanged -- the "stop" signal S3 needs, because a
 * nested retry against literally the same unmapped/unchanged state is not a
 * legitimate guest-chosen retry.
 *
 * Fails toward IndeterminateFailure, never toward silently reporting
 * Unchanged, whenever either fingerprint is itself invalid (its own capture
 * or walk failed) -- an unverifiable comparison must never manufacture a
 * "this is fine" verdict. Only two fingerprints that are BOTH valid are ever
 * classified Unchanged or Changed: a changed walk status, or a
 * changed/newly-appeared/newly-vanished PTE identity or content, is Changed;
 * agreement on status and (when either identifies a PTE slot) on the
 * identified PTE's address and contents is Unchanged.
 */
FingerprintComparisonResult guest_data_mmu_live_htab_pte_mapping_changed(
	const HtabPteFingerprint &before, const HtabPteFingerprint &after);

namespace internal {
/* #1620 T8, NS_M18_DATA_TXN_HOST_APERTURE: exit/fatal-dump summary of canonical
 * DR=1 accesses backed by an attested host aperture (prints "gate=off" or
 * "gate=never-evaluated" when not armed), plus test hooks. The test hook
 * forces the gate without reading the environment and zeroes the counters. */
void guest_data_mmu_live_host_aperture_report(void);
void guest_data_mmu_live_host_aperture_gate_for_test(int on);
/* #1704, NS_M18_COMPOSITE_APERTURE_WRITES: the default-off sub-gate that admits
 * composite (multi-byte/vector) WRITES to an attested host aperture. It only has
 * an effect while the T8 gate above is also on. This hook forces it without
 * reading the environment and, unlike the T8 hook, leaves the counters alone. */
void guest_data_mmu_live_composite_aperture_write_gate_for_test(int on);
void guest_data_mmu_live_host_aperture_counts(uint64_t *classified,
                                              uint64_t *reads, uint64_t *writes);
} // namespace internal

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_DATA_MMU_LIVE_HPP */
