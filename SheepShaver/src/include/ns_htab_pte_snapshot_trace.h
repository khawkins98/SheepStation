/*
 * #1170 Task-1a verification instrument: proves guest_data_mmu_live.hpp's new
 * HtabPteFingerprint/guest_data_mmu_live_htab_pte_mapping_changed() primitive
 * (design doc docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md
 * S3/S7's mandatory Task-1a) correctly distinguishes "guest mapping
 * production occurred" from "unchanged" across a REAL fault-then-retry
 * sequence, without needing the not-yet-built custody state machine.
 *
 * This is read-only, diagnostic-only instrumentation -- like
 * ns_nk_copy_dsisr_trace.h it only ever observes an already-applied
 * GuestDsiLiveDeliveryPlan and captures fingerprints of already-materialized
 * guest state; it never constructs, mutates, or authorizes anything. Default-
 * off (NS_M18_HTAB_PTE_SNAPSHOT_TRACE=1), single getenv() memoized to a
 * static bool: unset, every call site below is one branch with zero effect.
 *
 * Hook shape: PPC_CANONICAL_DR1_REQUIRE_COMPLETED's FaultPrepared branch
 * fires for EVERY ordinary canonical-DR1 DSI (not just the 57 NanoKernel copy
 * sites -- this generalizes past that closed table on purpose, since design
 * doc S7's Task-1.0-replacement already established that VM-off never faults
 * at those 57 sites at all; ordinary demand-paging faults elsewhere in the
 * boot are the only VM-off source of a genuine fault-then-retry sequence to
 * verify against). At that point `pc()` is still the ORIGINAL faulting
 * instruction PC (the assignment to the handler PC happens after). This
 * instrument records a "before" fingerprint of the faulting EA keyed by that
 * origin PC. The ordinary DSI contract is that the guest's own handler will
 * eventually `rfi` back to re-execute that exact same instruction -- when the
 * interpreter next reaches a Completed outcome for that same origin PC, this
 * instrument captures an "after" fingerprint of the SAME EA and reports
 * whether guest_data_mmu_live_htab_pte_mapping_changed() says mapping
 * production occurred in between. Keying by origin PC (not EA) is what lets
 * the "after" call site recover which EA to re-snapshot without needing a new
 * parameter threaded through every one of PPC_CANONICAL_DR1_REQUIRE_
 * COMPLETED's ~13 call sites.
 */
#ifndef NS_HTAB_PTE_SNAPSHOT_TRACE_H
#define NS_HTAB_PTE_SNAPSHOT_TRACE_H

#include "guest_data_mmu_live.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline bool NsHtabPteSnapshotTraceRequested() {
	static const bool enabled = []() {
		const char *s = getenv("NS_M18_HTAB_PTE_SNAPSHOT_TRACE");
		return s && !strcmp(s, "1");
	}();
	return enabled;
}

/* Bounded pending table: one "before" observation per distinct origin PC,
 * awaiting its matching Completed outcome. Small fixed capacity (matches the
 * scale of concurrently-outstanding DSIs this single-CPU-thread interpreter
 * can ever have open at once -- in practice at most a handful of nested
 * frames, never anywhere near this table's size) with overwrite-oldest on
 * exhaustion, so a boot that reaches this many outstanding faults degrades to
 * dropping the oldest unmatched observation rather than growing unbounded. */
namespace ns_htab_pte_snapshot_trace_detail {

static const size_t kMaxPending = 32;

struct PendingEntry {
	bool in_use;
	uint32_t origin_pc;
	uint32_t ea;
	bool write_access;
	newsheep::nkdr::HtabPteFingerprint before;
};

static inline PendingEntry *PendingTable() {
	static PendingEntry table[kMaxPending] = {};
	return table;
}

static inline size_t *NextSlot() {
	static size_t next = 0;
	return &next;
}

} // namespace ns_htab_pte_snapshot_trace_detail

/* Called at first fault (FaultPrepared) for an ordinary canonical-DR1 DSI.
 * origin_pc is the faulting instruction's own PC (pc() at the call site, per
 * this header's own doc comment above); ea/write_access come straight from
 * the already-applied GuestDsiLiveDeliveryPlan (plan.dar(), and the DSISR
 * store bit 0x02000000 -- a real captured value, never inferred or
 * synthesized). No-op when the gate is off. */
static inline void NsHtabPteSnapshotOnFault(uint32_t origin_pc, uint32_t ea,
                                             bool write_access) {
	if (!NsHtabPteSnapshotTraceRequested())
		return;
	using namespace ns_htab_pte_snapshot_trace_detail;
	newsheep::nkdr::HtabPteFingerprint before;
	if (!newsheep::nkdr::guest_data_mmu_live_capture_htab_pte_fingerprint(
	        ea, write_access, &before))
		return; /* off the CPU thread or otherwise uncapturable -- nothing to record */

	PendingEntry *table = PendingTable();
	/* A retry of the SAME origin PC before its first observation was matched
	 * (e.g. a second first-level DSI at the identical instruction) refreshes
	 * the slot in place rather than growing the table -- this instrument only
	 * ever needs the most recent "before" per origin PC. */
	for (size_t i = 0; i < kMaxPending; ++i) {
		if (table[i].in_use && table[i].origin_pc == origin_pc) {
			table[i].ea = ea;
			table[i].write_access = write_access;
			table[i].before = before;
			return;
		}
	}
	size_t *next = NextSlot();
	table[*next] = PendingEntry{true, origin_pc, ea, write_access, before};
	*next = (*next + 1) % kMaxPending;
}

/* Called when the interpreter reaches a Completed outcome for `origin_pc`
 * (pc() at PPC_CANONICAL_DR1_REQUIRE_COMPLETED's Completed branch, before pc
 * advances past this instruction). Looks up the matching "before" recorded
 * above; a no-op (nothing printed) if this origin PC has no pending "before"
 * -- most Completed outcomes never faulted at all, and this instrument only
 * has something to say about the ones that did. On a match: captures the
 * "after" fingerprint of the SAME ea/write_access, reports the
 * mapping_changed verdict, and clears the pending entry (the fault-then-
 * retry sequence this instrument tracks is now closed). */
static inline void NsHtabPteSnapshotOnCompleted(uint32_t origin_pc) {
	if (!NsHtabPteSnapshotTraceRequested())
		return;
	using namespace ns_htab_pte_snapshot_trace_detail;
	PendingEntry *table = PendingTable();
	for (size_t i = 0; i < kMaxPending; ++i) {
		if (!table[i].in_use || table[i].origin_pc != origin_pc)
			continue;
		newsheep::nkdr::HtabPteFingerprint after;
		const bool captured =
			newsheep::nkdr::guest_data_mmu_live_capture_htab_pte_fingerprint(
				table[i].ea, table[i].write_access, &after);
		/* BLOCK-verdict fix (independent architecture review follow-up,
		 * 2026-09-06): report the real three-way result rather than folding
		 * "the after-capture itself failed" into the same boolean value a
		 * genuine Changed result would produce -- this is a read-only
		 * diagnostic printout, not a stop decision, but it must not print a
		 * misleading "mapping_changed=1" for a capture failure either. */
		const char *verdict = "unchanged";
		if (!captured) {
			verdict = "indeterminate-failure";
		} else {
			switch (newsheep::nkdr::guest_data_mmu_live_htab_pte_mapping_changed(
				table[i].before, after)) {
			case newsheep::nkdr::FingerprintComparisonResult::Changed:
				verdict = "changed";
				break;
			case newsheep::nkdr::FingerprintComparisonResult::IndeterminateFailure:
				verdict = "indeterminate-failure";
				break;
			case newsheep::nkdr::FingerprintComparisonResult::Unchanged:
			default:
				verdict = "unchanged";
				break;
			}
		}
		fprintf(stderr,
		        "[HTAB-PTE-SNAPSHOT] origin_pc=%08x ea=%08x write=%d "
		        "before_status=%u before_pte_slot=%u after_status=%u "
		        "after_pte_slot=%u mapping_changed=%s\n",
		        origin_pc, table[i].ea, (int)table[i].write_access,
		        (unsigned)table[i].before.status,
		        (unsigned)table[i].before.pte_slot,
		        captured ? (unsigned)after.status : 0xffffffffu,
		        captured ? (unsigned)after.pte_slot : 0xffu, verdict);
		table[i] = PendingEntry{};
		return;
	}
}

#endif /* NS_HTAB_PTE_SNAPSHOT_TRACE_H */
