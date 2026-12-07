/*
 * nk_dr_boundary_observer.cpp - authenticated NanoKernel/DR boundaries.
 *
 * The explicitly armed exact transition stream commits NkDrBoundaryState only
 * for complete receipt-bearing routes. Numeric values never mint realm,
 * ownership, or stack authority; incomplete and ambiguous routes remain
 * evidence-only or explicitly rejected.
 */
#include "nk_dr_boundary_observer.h"
#include "nk_dr_boundary_state.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace newsheep::nkdr;

/* Sealed runtime-plan identity; unlike an early ROM hash, this becomes true
 * only after the exact v02.27 compatibility transaction commits. */
extern bool RomCompatIsV0227(void);

namespace {

NkDrBoundaryState g_state;
bool g_initialized = false;

bool env_explicitly_on(const char *e)
{
	if (!e || !*e) return false;
	char token[6] = {};
	unsigned i = 0;
	for (; e[i] && i + 1 < sizeof(token); ++i) {
		const unsigned char c = static_cast<unsigned char>(e[i]);
		token[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
	}
	if (e[i]) return false;
	return strcmp(token, "1") == 0 || strcmp(token, "on") == 0 || strcmp(token, "true") == 0;
}

void ensure_initialized()
{
	if (g_initialized) return;
	g_initialized = true;
	/* Emulator-private root for authenticated boundary lifetimes. */
	FrameClaim root;
	root.id = FrameId::from_producer(0x0b5e0001u);
	root.owner = OwnerId::from_producer(0x0b5e0002u);
	root.producer_generation = 1;
	root.current_stream = StreamRef::known(StreamRealm::DrPrivate, RefEncoding::RealmNative,
		ProducerId::from_producer(0x0b5e0003u), OwnerId::from_producer(0x0b5e0002u), 1);
	root.stack = StackRef::known(StreamRealm::DrPrivate, RefEncoding::RealmNative,
		ProducerId::from_producer(0x0b5e0004u), OwnerId::from_producer(0x0b5e0002u), 1);
	g_state.initialize(root);
}

struct StackTransitionAdapter {
	uint32_t pc, opcode, successor_pc, successor_opcode;
	/* policy: 0=reject, 1=semantic, 2=MOVEC compound, 3=reset compound. */
	uint8_t kind, policy;
	int8_t operand_a, operand_b, operand_c;
};

enum StackTransitionAuthorityEffect {
	STACK_EFFECT_UNCLASSIFIED = 0,
	STACK_EFFECT_CENSUS_ONLY,
	STACK_EFFECT_INVALIDATE_CURSOR_CORRELATIONS,
	STACK_EFFECT_INVALIDATE_AUTHORITY
};

const StackTransitionAdapter kStackTransitionAdapters[] = {
#include "nk_dr_stack_transition_table.inc"
};
const unsigned kStackTransitionAdapterCount =
	sizeof(kStackTransitionAdapters) / sizeof(kStackTransitionAdapters[0]);

struct StackTransitionPending {
	bool active;
	unsigned adapter;
	uint32_t a, b, c;
};

struct StackTransitionTuple {
	uint32_t pc, a, b, c;
};

enum { kStackTransitionTupleCapacity = 16384 };
struct StackTransitionCensus {
	uint64_t engine_instructions[3];
	uint64_t exact_hits, started, completed, abandoned;
	uint64_t semantic_hits, explicit_reject_hits, identity_mismatch;
	uint64_t opcode_mismatch, tuple_overflow, generic_started;
	uint64_t generic_completed, generic_abandoned, selector_mismatch;
	uint64_t fixed_started, fixed_completed, fixed_abandoned;
	uint64_t movec_started, movec_vbr_completed, movec_stack_completed;
	uint64_t movec_abandoned;
	uint64_t reset_started, reset_completed, reset_abandoned, reset_base_mismatch;
	struct RejectEvidence {
		uint64_t hits;
		uint32_t first_a, first_b, first_c;
		uint8_t varied;
	} rejects[kStackTransitionAdapterCount];
	StackTransitionTuple tuples[kStackTransitionTupleCapacity];
	unsigned tuple_count;
};

static int g_stack_transition_gate = -1;
/* #1148 has one deliberately narrower diagnostic mode.  It is not a relaxed
 * spelling of the broad observer: only the pinned activation/restore words are
 * emitted, then the C5-owned receiver rejects every unarmed occurrence. */
extern "C" void ns_m18_vm_payload_return_stack_transition(int engine,
	uint32_t pc, uint32_t opcode, uint32_t opa, uint32_t opb, uint32_t opc);
static StackTransitionPending g_stack_pending = {};
static StackTransitionCensus g_stack_census = {};
static unsigned g_generic_step = 0;
static uint32_t g_generic_old_sr = 0, g_generic_new_mode = 0;
static bool g_generic_sr_valid = false;
static unsigned g_generic_engine = 0;
static uint64_t g_generic_sr_epoch = 0;
static unsigned g_fixed_kind = 0, g_fixed_step = 0;
static unsigned g_fixed_engine = 0;
static bool g_fixed_selected_msp = false;
static StackTransitionPending g_movec_pending = {};
static unsigned g_reset_step = 0, g_reset_engine = 0;
static StackTransitionPending g_reset_ssp = {}, g_reset_pc = {};

enum StackEpochState {
	STACK_EPOCH_UNESTABLISHED = 0,
	STACK_EPOCH_VALID,
	STACK_EPOCH_SUSPENDED,
	STACK_EPOCH_INVALID
};

struct StackEpochObserver {
	StackEpochState state;
	uint64_t serial, opens, rotations, suspensions, invalidations, repeated_invalidations;
	uint64_t boundary_censors, boundary_censored_frames, boundary_censor_failures;
	uint64_t pending_shutdown;
};

static StackEpochObserver g_stack_epoch = {};

enum { kOrdinaryEpochCapacity = 16384, kOrdinaryReceiptCapacity = 32,
	kOrdinaryPushSiteCount = 6, kTargetLifecycleCapacity = 64,
	kTargetMismatchCapacity = 32, kR1RelocationCapacity = 8,
	kR1BaseEvidenceCapacity = 8 };
enum TargetDisposition {
	TARGET_OUTSTANDING = 0, TARGET_TOP_MATCH, TARGET_TOP_MISMATCH,
	TARGET_DEEPER, TARGET_CENSORED_DEEPER, TARGET_CENSORED_INVALIDATION,
	TARGET_CENSORED_ROTATION
};
struct TargetLifecycle {
	uint64_t push_event, epoch, consumer_event;
	uint32_t cell, saved_r24, returned_r24;
	uint8_t push_engine, push_site, successor_engine, disposition;
};
struct TargetMismatchReceipt {
	uint64_t push_event, epoch, consumer_event;
	uint32_t cell, saved_r24, returned_r24;
	uint8_t push_engine, push_site, successor_engine;
};
struct OrdinaryEpochEntry {
	uint32_t cell;
	/* Correlation token earned only by the exact relocation compound. It is
	 * not a StackRef and confers no realm, ownership, route, or access. */
	uint32_t relocated_cell;
	uint32_t saved_r24;
	uint64_t epoch;
	uint64_t sequence;
	uint8_t push_engine;
	uint8_t push_site;
	uint8_t target_index;
	uint8_t relocated_valid;
	uint8_t state; /* 1=outstanding, 2=censored/stale */
	FrameId boundary_frame;
	ReturnRef boundary_return;
	uint8_t boundary_committed;
	/* Set only by the exact retained inner-call JSR grammar. This is a route
	 * receipt, not an address-derived claim, and may bind only the top LINK. */
	uint8_t activation_candidate;
	/* Evidence-only receipt for the complete shared-JSR grammar.  These fields
	 * deliberately confer no BoundaryState authority; they let the activation
	 * census discover which real producer owns an otherwise unbound frame. */
	uint32_t evidence_jsr_producer;
	uint32_t evidence_jsr_target_base;
	uint32_t evidence_context_key;
	uint64_t evidence_jsr_sequence;
	uint64_t evidence_context_incarnation;
	uint8_t evidence_parent_kind, evidence_parent_present;
	uint8_t evidence_jsr_engine, evidence_jsr_commit_engine;
	uint8_t evidence_jsr_complete, evidence_route;
};
enum OrdinaryReceiptKind {
	ORDINARY_RECEIPT_DEEPER = 1,
	ORDINARY_RECEIPT_UNMATCHED
};
struct OrdinaryReceipt {
	uint64_t epoch, event_sequence, match_sequence;
	uint32_t cell, match_saved_r24, returned_r24, successor_r1;
	uint32_t active[kOrdinaryPushSiteCount][2];
	uint32_t censored[kOrdinaryPushSiteCount][2];
	uint8_t kind, return_engine, successor_engine, match_site, match_engine;
};
struct OrdinaryReturnPending {
	bool active;
	int match;
	uint64_t event_sequence;
	uint32_t cell, r1;
	uint8_t return_engine, receipt_index;
	bool is_top, via_relocation;
};
struct OrdinaryEpochJoin {
	OrdinaryEpochEntry entries[kOrdinaryEpochCapacity];
	OrdinaryReceipt receipts[kOrdinaryReceiptCapacity];
	unsigned count;
	unsigned receipt_count;
	uint64_t event_sequence;
	uint64_t pushes[2], stale_push[2], stale_pop[2], aline_excluded[2];
	uint64_t top[2][2], deeper[2][2], cross_epoch[2][2];
	uint64_t unmatched[2], censored_invalidation[2], censored_rotation[2];
	uint64_t censored_deeper[2];
	uint64_t successor[2][2], successor_completed, successor_abandoned;
	uint64_t successor_orphan, successor_r1_mismatch, successor_opcode_mismatch;
	uint64_t overflow, receipt_overflow, opcode_mismatch, invalid_engine;
	TargetLifecycle target[kTargetLifecycleCapacity];
	TargetMismatchReceipt mismatch[kTargetMismatchCapacity];
	unsigned target_count, mismatch_count;
	uint64_t target_overflow, mismatch_overflow;
};
static OrdinaryEpochJoin g_ordinary_epoch = {};
static OrdinaryReturnPending g_ordinary_return = {};

enum DrStackBank { DR_BANK_UNKNOWN = 0, DR_BANK_USP, DR_BANK_ISP, DR_BANK_MSP };
enum BoundaryProducer {
	PRODUCER_RESET_ISP = 0x68100101u,
	PRODUCER_BSR_TARGET = 0x68100102u,
	PRODUCER_BSR_RETURN = 0x68100103u,
	PRODUCER_ORDINARY_JSR_TARGET = 0x68100104u,
	PRODUCER_ORDINARY_JSR_RETURN = 0x68100105u,
	PRODUCER_EXCEPTION_TARGET = 0x68100106u,
	PRODUCER_EXCEPTION_RETURN = 0x68100107u,
	PRODUCER_HOST_REENTRY = 0x68100108u,
	PRODUCER_PC_RELATIVE_JSR_TARGET = 0x68100109u,
	PRODUCER_PC_RELATIVE_JSR_RETURN_A = 0x6810010au,
	PRODUCER_PC_RELATIVE_JSR_RETURN_B = 0x6810010bu,
	OWNER_COLD_RESET = 0x68100201u
};
struct CurrentBankLedger {
	StackRef ref[4];
	OwnerId owner;
	uint64_t generation;
	DrStackBank current;
	uint64_t transfers, known_to_known, known_to_unknown;
	uint64_t unknown_to_known, unknown_to_unknown;
	uint64_t mismatch, unclassified, movec_nonbank;
};
static CurrentBankLedger g_current_bank = {};

enum { kHostReentryCapacity = kMaxBoundaryDepth };
struct HostReentryEntry {
	bool active, committed;
	uint64_t token;
	FrameId frame, parent;
	OwnerId owner;
	StackRef stack;
	ReturnRef return_ref;
	TxnId txn;
};
struct HostReentryCensus {
	uint64_t entered, committed, exited, nested;
	uint64_t no_authority, stale, wrong_owner, wrong_top, pending, capacity;
	uint64_t missing_exec_return, censored;
	uint64_t epoch_invalid, bank_unknown, bank_ref_unknown;
	uint64_t stack_authority_missing, stream_unknown;
	uint64_t owner_mismatch, generation_mismatch, stack_mismatch;
	uint64_t pending_shutdown;
};
static HostReentryEntry g_host_reentry[kHostReentryCapacity] = {};
static unsigned g_host_reentry_depth = 0;
static uint32_t g_host_reentry_serial = 1;
static HostReentryCensus g_host_reentry_census = {};

/* These MixedMode context-cell sites are pinned reject adapters.  Correlate
 * exact grammar, cell identity, and a committed typed ContextBlock join, but
 * classify rather than equate ambient state across RunAlternateContext: that
 * call is supposed to switch stacks and contexts.  Numeric r5+0x3c never
 * becomes identity, and the census remains evidence-only. */
enum { kMixedContextCapacity = 64, kMixedContextSiteCount = 22,
	       kMixedContextOpcodeCapacity = 4, kMixedContextStepCount = 40 };
struct MixedContextOpcodeTuple {
	uint32_t opcode;
	uint64_t hits;
};
struct MixedContextEvidenceReceipt {
	bool active, context_joined;
	uint8_t step, engine, bank, top_kind;
	uint32_t cell, saved_r24, context_key;
	uint64_t sequence, context_version, context_incarnation, bank_generation;
	FrameId top_frame;
	OwnerId owner;
	StackRef stack;
};
struct MixedContextEvidenceCensus {
	MixedContextEvidenceReceipt receipt[kMixedContextCapacity];
	uint64_t next_sequence;
	uint64_t started, terminal, redispatch, cycles, wrong_order;
	uint64_t wrong_opcode, engine_mismatch, cell_mismatch, pending_shutdown;
	uint64_t ambiguity, overflow, untracked;
	uint64_t changed_epoch, changed_incarnation, changed_bank;
	uint64_t changed_owner, changed_generation, changed_stack;
	uint64_t changed_top_absent, changed_top_frame, changed_top_kind;
	uint64_t context_receipt_loss;
	uint64_t excluded, exclude_missing_receipt, exclude_no_active;
	uint64_t exclude_untyped, exclude_zero_version, exclude_wrong_key;
	uint64_t site_exact[kMixedContextSiteCount];
	uint64_t site_opcode_mismatch[kMixedContextSiteCount];
	MixedContextOpcodeTuple mismatch_opcode[kMixedContextSiteCount]
		[kMixedContextOpcodeCapacity];
	uint64_t mismatch_opcode_overflow[kMixedContextSiteCount];
	uint64_t pending_step[kMixedContextStepCount];
};
static MixedContextEvidenceCensus g_mixed_context_evidence = {};

void stack_epoch_invalidate();
void host_reentry_censor_all()
{
	stack_epoch_invalidate();
	g_host_reentry_depth = 0;
	for (unsigned i = 0; i < kHostReentryCapacity; ++i)
		g_host_reentry[i] = HostReentryEntry();
	++g_host_reentry_census.censored;
}

/* The exact e190/e194 save writes the current DR stack into a ContextBlock and
 * the exact e1a0/e1a4 restore later reloads it.  The numeric cell is only a
 * correlation guard: authority comes from this typed snapshot and is never
 * reconstructed from r1.  Entries are reusable because a ContextBlock may be
 * selected more than once; a later authenticated save to the same key
 * atomically supersedes the older version. */
enum { kContextReceiptCapacity = 8 };
struct ContextBankSnapshot {
	StackRef ref[4];
	OwnerId owner;
	uint64_t generation;
	DrStackBank current;
	uint32_t boundary_depth;
	uint64_t boundary_generation;
	FrameId boundary_top;
};
struct ContextReceipt {
	bool valid;
	uint32_t key, saved_r1;
	uint64_t version, incarnation;
	ContextBankSnapshot snapshot;
};
struct ContextPending {
	bool active;
	bool typed;
	bool boundary_staged;
	bool rac_one_way;
	uint8_t engine;
	uint16_t rac_child_slot;
	uint32_t key, saved_r1, direct_saved_r1, rac_rfi_r1;
	uint64_t version, incarnation;
	ContextBankSnapshot snapshot;
	TxnId boundary_txn;
};
struct ContextReceiptCensus {
	uint64_t save_started, save_completed, restore_started, restore_completed;
	uint64_t retries, superseded, missing, wrong_order, wrong_opcode;
	uint64_t wrong_value, engine_mismatch, overlap, capacity, version_mismatch;
	uint64_t context_mismatch, pending_shutdown, engine[2][2];
	uint64_t boundary_stage, boundary_commit, boundary_reject;
};
static ContextReceipt g_context_receipts[kContextReceiptCapacity] = {};
static unsigned g_context_receipt_count = 0;
static uint64_t g_context_version = 0;
static ContextPending g_context_save = {}, g_context_restore = {};
static ContextReceiptCensus g_context_census = {};
int nk_context_receipt_find(uint32_t key);

void mixed_context_evidence_restore_committed(uint8_t engine, uint32_t key,
	uint64_t version)
{
	MixedContextEvidenceReceipt *found = 0;
	unsigned matches = 0;
	for (unsigned i = 0; i < kMixedContextCapacity; ++i) {
		MixedContextEvidenceReceipt &r = g_mixed_context_evidence.receipt[i];
		if (!r.active || (r.step != 9 && r.step != 10) ||
		    r.engine != engine || r.context_key != key ||
		    r.context_version != version)
			continue;
		++matches;
		if (!found || r.sequence > found->sequence) found = &r;
	}
	if (matches > 1) {
		++g_mixed_context_evidence.ambiguity;
		return;
	}
	if (found) found->context_joined = true;
}

/* RunAlternateContext moves EWA.r1 through CB+0x10c in supervisor code, not
 * through the DR arena's e190/e1a0 mirror. These six relocated v02.27 words
 * are kept as a separate evidence-only grammar: their numeric key/value pairs
 * may explain which transition must later carry typed authority, but can never
 * manufacture a StackRef or change the current bank. The first and last words
 * make each memory operation restart-safe without pretending a pre-store hook
 * proves completion. */
enum { kNkContextReceiptCapacity = 8, kNkContextFirstCapacity = 16 };
struct NkContextReceipt {
	bool valid;
	uint32_t key, value;
	uint64_t version, incarnation;
	ContextBankSnapshot snapshot;
};
struct NkContextPending {
	uint8_t kind, step, engine;
	bool typed, boundary_staged, scoped_child;
	uint16_t scoped_slot;
	uint32_t ewa, key, value;
	uint64_t version, incarnation;
	TxnId boundary_txn;
};
struct NkContextCensus {
	uint64_t raw[6], started[2], completed[2], retries;
	uint64_t wrong_order, wrong_opcode, wrong_value, engine_mismatch;
	uint64_t overlap, capacity, missing, value_matched, value_changed;
	uint64_t ewa_mismatch, version_mismatch, pending_shutdown;
	uint64_t typed_save, untyped_save, typed_restore, suspended_restore;
	uint64_t second_typed_key, receipt_revoked, poisons, boundary_mismatch;
	uint64_t bind_attempted, bind_retention, bind_shadow, bind_foreign;
	uint64_t evidence_restore, evidence_save;
	uint64_t boundary_stage, boundary_commit, boundary_reject;
	uint64_t engine[2][2][2];
	uint32_t first_pc[kNkContextFirstCapacity];
	uint32_t first_a[kNkContextFirstCapacity], first_b[kNkContextFirstCapacity];
	unsigned first_count;
};
static NkContextReceipt g_nk_context_receipts[kNkContextReceiptCapacity] = {};
static unsigned g_nk_context_receipt_count = 0;
static NkContextPending g_nk_context_pending = {};
static NkContextCensus g_nk_context_census = {};
static uint32_t g_nk_context_ewa = 0;
static uint32_t g_nk_context_typed_key = 0, g_nk_context_active_key = 0;
static uint64_t g_nk_context_incarnation = 1;
static uint32_t g_nk_evidence_key = 0;
static uint64_t g_nk_evidence_incarnation = 1, g_nk_evidence_version = 0;

enum { kRacChildCapacity = 64 };
struct RacChildLineage {
	bool active;
	bool scheduler_save_sealed;
	/* DR and NK hooks name separate execution rails.  Each rail must remain
	 * internally stable; equality between the two engines is not required. */
	uint8_t step, engine, nk_engine, rfi_disposition;
	uint16_t direct_slot;
	uint32_t child_key, parent_key, old_value, new_value;
	uint32_t scheduler_saved_r1;
	uint64_t direct_version, parent_version, incarnation;
	ContextBankSnapshot child_snapshot;
};
struct RacChildCensus {
	uint64_t started, child_restore, child_save, parent_restore, consumed, one_way;
	uint64_t rejected, ambiguity, overflow, pending_shutdown;
	uint64_t state_mismatch, value_mismatch, incarnation_mismatch;
	uint64_t snapshot_depth, snapshot_generation, snapshot_top;
};
static RacChildLineage g_rac_child[kRacChildCapacity] = {};
static RacChildCensus g_rac_child_census = {};
static int g_rac_scoped_active = -1;
enum { kRacFirstChronologyCapacity = 8 };
struct RacChronologyEvent {
	uint32_t pc, key;
	uint8_t engine, step;
	int16_t slot;
};
struct RacFirstContextMismatch {
	bool valid;
	uint8_t child_step, engine;
	int16_t child_slot, scoped_active;
	uint32_t typed_key, active_key, direct_key, parent_key, pc, opcode;
	uint64_t direct_version, parent_version, incarnation;
	RacChronologyEvent chronology[kRacFirstChronologyCapacity];
	unsigned chronology_count;
};
static RacChronologyEvent g_rac_chronology[kRacFirstChronologyCapacity] = {};
static unsigned g_rac_chronology_next = 0, g_rac_chronology_count = 0;
static RacFirstContextMismatch g_rac_first_context_mismatch = {};
struct RacRfiReturnCensus {
	uint64_t observed, nested, retained, joined, censored, replay, mismatch;
	uint64_t pending_shutdown;
	uint64_t preload_equal, preload_mismatch, loaded_equal, loaded_different;
	uint32_t first_target, first_lr, first_key;
	uint32_t first_rfi_r1, first_loaded_r1, first_direct_r1;
};
struct RacRfiReturnReceipt {
	bool active;
	uint8_t child_slot, dr_engine, nk_engine;
	uint32_t key, target, lr, rfi_r1;
	uint64_t incarnation, direct_version;
};
static RacRfiReturnCensus g_rac_rfi_census = {};
static RacRfiReturnReceipt g_rac_rfi_receipt = {};
static uint32_t g_rac_last_join_r1 = 0;
enum { kRacRfiRouteCapacity = 8 };
struct RacRfiRouteTuple {
	uint32_t source, target, lr, first_r1, first_key;
	uint64_t first_direct_version, first_incarnation, count;
	uint64_t r1_changed, lineage_changed;
	uint8_t first_dr_engine, first_nk_engine, first_child_slot;
};
struct RacRfiRouteCensus {
	uint64_t observed, known_source, other_source, target_e1a0, wrong_target;
	uint64_t lr_e1a0, wrong_lr, overflow;
	RacRfiRouteTuple route[kRacRfiRouteCapacity];
	unsigned route_count;
};
static RacRfiRouteCensus g_rac_rfi_route_census = {};
struct RacOneWayFirstFailure {
	bool valid;
	uint32_t reason, expected_r1, observed_r1, key, rfi_target, rfi_lr;
	uint32_t rfi_r1;
	uint16_t slot;
	uint64_t direct_version, child_version, incarnation;
	uint32_t snapshot_depth, current_depth;
	uint64_t snapshot_generation, current_generation;
	FrameId snapshot_top, current_top;
};
static RacOneWayFirstFailure g_rac_one_way_first_failure = {};
struct RacSchedulerSavePending {
	bool active;
	uint8_t step, engine, child_slot;
	uint32_t key, value;
	uint64_t direct_version, incarnation;
};
struct RacSchedulerSaveCensus {
	uint64_t started, stored, sealed, retries, rejected, pending_shutdown;
	uint32_t first_key, first_value;
	uint8_t first_engine, first_child;
	uint64_t first_version, first_incarnation;
};
static RacSchedulerSavePending g_rac_scheduler_save = {};
static RacSchedulerSaveCensus g_rac_scheduler_save_census = {};
int context_receipt_find(uint32_t key);
int ordinary_engine_index(int engine);
void rac_child_reject(unsigned slot);

void rac_scheduler_save_reject(unsigned slot)
{
	if (slot<kRacChildCapacity) {
		g_rac_child[slot].scheduler_save_sealed=false;
		g_rac_child[slot].scheduler_saved_r1=0;
	}
	g_rac_scheduler_save=RacSchedulerSavePending();
	++g_rac_scheduler_save_census.rejected;
	if (slot<kRacChildCapacity) rac_child_reject(slot);
}

void rac_scheduler_save_intervening(uint32_t pc)
{
	if (!g_rac_scheduler_save.active) return;
	const RacSchedulerSavePending &p=g_rac_scheduler_save;
	const bool allowed=(p.step==1 && (pc==0x00f245a0u || pc==0x00f245a4u)) ||
		(p.step==2 && (pc==0x00f245a4u || pc==0x00f245a8u));
	if (!allowed) rac_scheduler_save_reject(p.child_slot);
}

bool rac_scheduler_save_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	if (pc!=0x00f245a0u && pc!=0x00f245a4u && pc!=0x00f245a8u)
		return false;
	const int ei=ordinary_engine_index(engine);
	if (g_rac_scoped_active<0 || ei<0) {
		++g_rac_scheduler_save_census.rejected; return true;
	}
	const unsigned slot=(unsigned)g_rac_scoped_active;
	if (slot>=kRacChildCapacity || !g_rac_child[slot].active ||
	    g_rac_child[slot].step!=5) {
		++g_rac_scheduler_save_census.rejected; return true;
	}
	RacChildLineage &l=g_rac_child[slot];
	if (l.nk_engine!=(uint8_t)ei || l.incarnation!=g_nk_context_incarnation) {
		rac_scheduler_save_reject(slot); return true;
	}
	if (pc==0x00f245a0u) {
		if (g_rac_scheduler_save.active && g_rac_scheduler_save.step==1 &&
		    opcode==0x810e0004u) {
			++g_rac_scheduler_save_census.retries; return true;
		}
		if (opcode!=0x810e0004u || g_rac_scheduler_save.active ||
		    l.scheduler_save_sealed) {
			rac_scheduler_save_reject(slot); return true;
		}
		RacSchedulerSavePending &p=g_rac_scheduler_save;
		p=RacSchedulerSavePending(); p.active=true; p.step=1;
		p.engine=(uint8_t)ei; p.child_slot=(uint8_t)slot;
		p.direct_version=l.direct_version; p.incarnation=l.incarnation;
		++g_rac_scheduler_save_census.started; return true;
	}
	RacSchedulerSavePending &p=g_rac_scheduler_save;
	if (!p.active || p.child_slot!=slot || p.direct_version!=l.direct_version ||
	    p.incarnation!=l.incarnation || p.engine!=(uint8_t)ei) {
		rac_scheduler_save_reject(slot); return true;
	}
	if (pc==0x00f245a4u) {
		if (p.step==2 && opcode==0x9106010cu && a==p.key && b==p.value) {
			++g_rac_scheduler_save_census.retries; return true;
		}
		if (p.step!=1 || opcode!=0x9106010cu || a!=l.child_key) {
			rac_scheduler_save_reject(slot); return true;
		}
		p.key=a; p.value=b; p.step=2;
		++g_rac_scheduler_save_census.stored; return true;
	}
	if (p.step!=2 || opcode!=0x90460114u || a!=p.key) {
		rac_scheduler_save_reject(slot); return true;
	}
	l.scheduler_saved_r1=p.value; l.scheduler_save_sealed=true;
	++g_rac_scheduler_save_census.sealed;
	if (!g_rac_scheduler_save_census.first_version) {
		g_rac_scheduler_save_census.first_key=p.key;
		g_rac_scheduler_save_census.first_value=p.value;
		g_rac_scheduler_save_census.first_engine=p.engine;
		g_rac_scheduler_save_census.first_child=p.child_slot;
		g_rac_scheduler_save_census.first_version=p.direct_version;
		g_rac_scheduler_save_census.first_incarnation=p.incarnation;
	}
	p=RacSchedulerSavePending(); return true;
}

void rac_scheduler_save_clear(unsigned slot)
{
	if (!g_rac_scheduler_save.active || g_rac_scheduler_save.child_slot!=slot)
		return;
	++g_rac_scheduler_save_census.rejected;
	g_rac_scheduler_save=RacSchedulerSavePending();
}

void rac_rfi_censor(unsigned slot)
{
	if (slot>=kRacChildCapacity) return;
	RacChildLineage &l=g_rac_child[slot];
	if (g_rac_rfi_receipt.active && g_rac_rfi_receipt.child_slot==slot) {
		g_rac_rfi_receipt=RacRfiReturnReceipt();
		++g_rac_rfi_census.censored;
	}
	if (!l.rfi_disposition) l.rfi_disposition=2;
}

void rac_rfi_intervening_instruction(int engine, uint32_t pc, uint32_t opcode,
	uint32_t key)
{
	if (!g_rac_rfi_receipt.active) return;
	const RacRfiReturnReceipt &r=g_rac_rfi_receipt;
	if (pc==0x6806e1a0u && opcode==0x8023010cu &&
	    ordinary_engine_index(engine)==r.dr_engine && key==r.key)
		return;
	++g_rac_rfi_census.mismatch;
	rac_rfi_censor(r.child_slot);
}

int rac_rfi_join_e1a0(uint8_t engine, uint32_t key, uint32_t preload_r1)
{
	if (g_rac_scoped_active<0) return -1;
	const unsigned slot=(unsigned)g_rac_scoped_active;
	if (slot>=kRacChildCapacity) return -1;
	RacChildLineage &l=g_rac_child[slot];
	if (l.rfi_disposition) { ++g_rac_rfi_census.replay; return -1; }
	if (!g_rac_rfi_receipt.active) {
		if (!l.scheduler_save_sealed) rac_child_reject(slot);
		return -1;
	}
	const RacRfiReturnReceipt r=g_rac_rfi_receipt;
	g_rac_rfi_receipt=RacRfiReturnReceipt();
	const int direct=context_receipt_find(key);
	if (r.child_slot!=slot || !l.active || l.step!=5 ||
	    !l.scheduler_save_sealed ||
	    l.child_key!=r.key || l.incarnation!=r.incarnation ||
	    l.direct_version!=r.direct_version || l.nk_engine!=r.nk_engine ||
	    engine!=r.dr_engine || key!=r.key || direct<0 ||
	    g_context_receipts[direct].version!=r.direct_version ||
	    r.target!=0x6806e1a0u || r.lr!=0x6806e1a0u) {
		++g_rac_rfi_census.mismatch; l.rfi_disposition=2; return -1;
	}
	if (preload_r1!=r.rfi_r1) {
		++g_rac_rfi_census.preload_mismatch;
		++g_rac_rfi_census.mismatch; l.rfi_disposition=2; return -1;
	}
	++g_rac_rfi_census.preload_equal;
	g_rac_last_join_r1=r.rfi_r1;
	l.rfi_disposition=1; ++g_rac_rfi_census.joined;
	if (!g_rac_rfi_census.first_target) {
		g_rac_rfi_census.first_target=r.target;
		g_rac_rfi_census.first_lr=r.lr;
		g_rac_rfi_census.first_key=r.key;
		g_rac_rfi_census.first_rfi_r1=r.rfi_r1;
	}
	return (int)slot;
}

void rac_chronology_record(uint32_t pc, uint8_t engine, uint32_t key,
	uint8_t step, int slot)
{
	RacChronologyEvent &e=g_rac_chronology[g_rac_chronology_next];
	e.pc=pc; e.engine=engine; e.key=key; e.step=step; e.slot=(int16_t)slot;
	g_rac_chronology_next=(g_rac_chronology_next+1)%kRacFirstChronologyCapacity;
	if (g_rac_chronology_count<kRacFirstChronologyCapacity) ++g_rac_chronology_count;
}

int rac_child_find(uint8_t step, uint8_t engine, uint32_t key)
{
	int found=-1;
	for (unsigned i=0;i<kRacChildCapacity;++i) {
		RacChildLineage &l=g_rac_child[i];
		if (!l.active || l.step!=step) continue;
		if (step == 3) {
			/* The first authenticated NK save chooses the NK engine. */
		} else if (step == 7) {
			if (l.engine != engine) continue;
		} else if (l.nk_engine != engine) continue;
		const uint32_t wanted=(step==3 || step==7) ? key :
			(step>=6 ? l.parent_key : l.child_key);
		if (wanted!=key) continue;
		if (found>=0) { ++g_rac_child_census.ambiguity; return -1; }
		found=(int)i;
	}
	return found;
}

void rac_child_reject(unsigned slot);

void rac_child_direct_saved(uint8_t engine, unsigned direct_slot)
{
	if (direct_slot>=g_context_receipt_count) return;
	for (unsigned i=0;i<kRacChildCapacity;++i) {
		if (!g_rac_child[i].active) continue;
		/* RAC exposes one nested child lineage at a time.  Opening another
		 * would let the keyless e19c milestone advance the wrong transaction.
		 * Reject the existing scoped claim and do not open the new one; both
		 * direct receipts remain ordinary evidence, not child authority. */
		++g_rac_child_census.ambiguity;
		rac_child_reject(i);
		return;
	}
	RacChildLineage *l=0;
	for (unsigned i=0;i<kRacChildCapacity;++i)
		if (!g_rac_child[i].active) { l=&g_rac_child[i]; break; }
	if (!l) { ++g_rac_child_census.overflow; return; }
	const ContextReceipt &d=g_context_receipts[direct_slot];
	*l=RacChildLineage(); l->active=true; l->step=1; l->engine=engine;
	l->nk_engine=0xffu;
	l->direct_slot=(uint16_t)direct_slot; l->child_key=d.key;
	l->parent_key=0; l->old_value=d.saved_r1;
	l->direct_version=d.version; l->parent_version=0;
	l->incarnation=g_nk_context_incarnation; l->child_snapshot=d.snapshot;
	++g_rac_child_census.started;
	rac_chronology_record(0x6806e194u,engine,d.key,l->step,
		(int)(l-g_rac_child));
}

void rac_child_reject(unsigned slot)
{
	if (slot >= kRacChildCapacity || !g_rac_child[slot].active) return;
	rac_rfi_censor(slot);
	rac_scheduler_save_clear(slot);
	g_rac_child[slot].active=false;
	if (g_rac_scoped_active == (int)slot) g_rac_scoped_active=-1;
	++g_rac_child_census.rejected;
}

void rac_child_abort_nk(uint8_t engine, uint32_t key)
{
	for (unsigned i=0;i<kRacChildCapacity;++i) {
		RacChildLineage &l=g_rac_child[i];
		if (!l.active || (l.nk_engine!=0xffu && l.nk_engine!=engine)) continue;
		if ((l.step==3) || (l.step<=5 && l.child_key==key) ||
		    (l.step==6 && l.parent_key==key)) rac_child_reject(i);
	}
}

void rac_child_abort_direct(uint8_t engine, uint32_t key)
{
	for (unsigned i=0;i<kRacChildCapacity;++i)
		if (g_rac_child[i].active && g_rac_child[i].engine==engine &&
		    g_rac_child[i].child_key==key) rac_child_reject(i);
}

void rac_child_abort_all()
{
	for (unsigned i=0;i<kRacChildCapacity;++i)
		if (g_rac_child[i].active) rac_child_reject(i);
	g_rac_scoped_active=-1;
}

void rac_capture_first_context_mismatch(uint8_t engine)
{
	if (g_rac_first_context_mismatch.valid) return;
	RacFirstContextMismatch &out=g_rac_first_context_mismatch;
	out.valid=true; out.engine=engine; out.scoped_active=(int16_t)g_rac_scoped_active;
	out.typed_key=g_nk_context_typed_key; out.active_key=g_nk_context_active_key;
	out.direct_key=g_context_restore.key; out.direct_version=g_context_restore.version;
	out.incarnation=g_context_restore.incarnation;
	/* This receipt is captured only from the exact e1a4 successor branch. */
	out.pc=0x6806e1a4u; out.opcode=0x807f0710u;
	out.child_slot=-1;
	for (unsigned i=0;i<kRacChildCapacity;++i) {
		const RacChildLineage &l=g_rac_child[i];
		if (!l.active || l.child_key!=out.direct_key) continue;
		out.child_slot=(int16_t)i; out.child_step=l.step;
		out.parent_key=l.parent_key; out.parent_version=l.parent_version;
		break;
	}
	out.chronology_count=g_rac_chronology_count;
	const unsigned first=(g_rac_chronology_next+kRacFirstChronologyCapacity-
		g_rac_chronology_count)%kRacFirstChronologyCapacity;
	for (unsigned i=0;i<out.chronology_count;++i)
		out.chronology[i]=g_rac_chronology[(first+i)%kRacFirstChronologyCapacity];
}

void rac_child_milestone(uint8_t engine, uint32_t pc, uint32_t key)
{
	const uint8_t from=pc==0x6806e19cu?1:2, to=from+1;
	int found=-1;
	for (unsigned i=0;i<kRacChildCapacity;++i)
		if (g_rac_child[i].active && g_rac_child[i].step==from &&
		    g_rac_child[i].engine==engine &&
		    (pc!=0x6806e8c4u || g_rac_child[i].child_key==key)) {
			if (found>=0) { ++g_rac_child_census.ambiguity; return; }
			found=(int)i;
		}
	if (found>=0) {
		g_rac_child[found].step=to;
		rac_chronology_record(pc,engine,key,to,found);
	}
}

/* First authority-order ledger. It records exact authenticated context words,
 * reset establishment, suspension/restoration, and the actual caller PC of a
 * global invalidation. Consecutive identical events are compressed so an
 * early hot reject cannot crowd the first context transition out of view. */
enum { kAuthorityFirstCapacity = 64 };
enum AuthorityFirstKind {
	AUTH_FIRST_RESET = 1, AUTH_FIRST_DIRECT, AUTH_FIRST_NK,
	AUTH_FIRST_SUSPEND, AUTH_FIRST_RESTORE, AUTH_FIRST_INVALIDATE
};
struct AuthorityFirstEvent {
	uint8_t kind, state, bank, engine;
	uint32_t pc, opcode, typed_key, active_key, detail_a, detail_b;
	uint64_t incarnation, repeats;
};
static AuthorityFirstEvent g_authority_first[kAuthorityFirstCapacity] = {};
static unsigned g_authority_first_count = 0;
static unsigned g_authority_first_invalidation_count = 0;
static uint64_t g_authority_first_invalidation_dropped = 0;
static uint32_t g_authority_current_pc = 0, g_authority_current_opcode = 0;
static uint32_t g_authority_current_a = 0, g_authority_current_b = 0;
static uint8_t g_authority_current_engine = 0;

/* A6 is a cursor into the current 68k stack, but its numeric value is not a
 * StackRef.  Only the exact LINK/UNLK compounds below copy already typed bank
 * authority into or out of this alias.  The small record stack exists solely
 * to bind optimized UNLK's saved-A6 load to the exact top LINK; it never
 * searches deeper and never creates boundary frames. */
enum { kA6LinkCapacity = 8 };
struct A6Alias {
	bool valid;
	StackRef ref;
	OwnerId owner;
	uint64_t generation;
};
struct A6LinkRecord {
	uint32_t frame_a6, saved_a6;
	A6Alias prior;
	FrameId boundary_frame;
	ReturnRef boundary_return;
	uint64_t boundary_epoch;
	uint16_t boundary_entry;
	bool activation_bound;
};
struct A6Pending {
	uint8_t kind, step, engine;
	uint32_t pre_r1, saved_a6, frame_a6, loaded_a6;
};
struct A6Census {
	uint64_t link_started, link_completed, generic_started, generic_completed;
	uint64_t optimized_started, optimized_completed, retries, wrong_order;
	uint64_t wrong_opcode, wrong_value, engine_mismatch, overlap, overflow;
	uint64_t unknown_restore, pending_shutdown, engine[2][2];
	uint64_t foreign_writes, foreign_pending, writer_opcode_mismatch;
	uint64_t activation_started, activation_staged, activation_completed;
	uint64_t activation_unbound, activation_wrong_continuation;
	uint64_t activation_wrong_stack, activation_commit_failed;
	uint64_t activation_restore_completed, activation_restore_failed;
	uint64_t activation_no_authority, activation_boundary_completed;
	uint64_t activation_engine[2][2];
};
static A6Alias g_a6_alias = {};
static A6LinkRecord g_a6_links[kA6LinkCapacity] = {};
static unsigned g_a6_link_count = 0;
static A6Pending g_a6_pending = {};
static A6Census g_a6_census = {};
struct ActivationPending {
	bool active, boundary_staged, continuation_known;
	uint8_t step, engine;
	uint16_t entry_index;
	uint32_t frame_a6, continuation;
	uint64_t epoch, entry_sequence;
};
static ActivationPending g_activation = {};
struct ActivationRestorePending {
	bool active;
	uint8_t step, engine;
	uint32_t saved_a6;
	uint64_t epoch;
	A6Alias prior;
};
static ActivationRestorePending g_activation_restore = {};

enum { kActivationOwnerSampleCapacity = 64,
	kActivationOwnerTupleCapacity = 64 };
struct GenericJsrEvidencePending {
	bool active;
	uint8_t expected, engine;
	uint16_t entry_index;
	uint32_t producer, target_base, continuation, cell;
	uint64_t epoch, entry_sequence;
	uint32_t context_key;
	uint64_t context_incarnation;
	uint8_t parent_kind, parent_present;
};
struct PcRelativeJsrEvidencePending {
	bool active, admission_eligible, authority_staged;
	uint8_t expected, engine;
	uint16_t entry_index;
	uint32_t producer, continuation, cell, context_key;
	uint64_t epoch, entry_sequence, context_incarnation;
	uint8_t parent_kind, parent_present;
	FrameId parent_frame;
	StackRef stack;
	OwnerId owner;
	uint64_t bank_generation;
	uint8_t bank;
};
struct ActivationOwnerSample {
	uint32_t frame_a6, continuation, saved_r24, producer, target_base;
	uint64_t epoch, entry_sequence;
	uint8_t engine, push_site, classification, continuation_match, producer_join;
	uint8_t producer_route;
};
struct ActivationOwnerTuple {
	uint64_t hits, context_incarnation;
	uint32_t producer, target_base, continuation, context_key;
	uint8_t producer_known, producer_route, push_site, parent_kind, parent_present, bank;
	uint8_t producer_engine, activation_engine;
};
struct ActivationOwnerCensus {
	GenericJsrEvidencePending jsr;
	PcRelativeJsrEvidencePending pc_relative_jsr;
	ActivationOwnerSample samples[kActivationOwnerSampleCapacity];
	ActivationOwnerTuple tuples[kActivationOwnerTupleCapacity];
	ActivationOwnerSample activation_sample;
	unsigned sample_count, tuple_count;
	uint64_t jsr_started, jsr_completed, jsr_rejected, jsr_pending_shutdown;
	uint64_t pc_relative_jsr_started, pc_relative_jsr_completed;
	uint64_t pc_relative_jsr_rejected, pc_relative_jsr_pending_shutdown;
	uint64_t pc_relative_jsr_alternate, pc_relative_jsr_untracked;
	uint64_t admitted_started, admitted_committed;
	uint64_t admitted_rejected;
	uint64_t activation_started, activation_completed, strict_top, deeper;
	uint64_t absent, multiple, continuation_match, continuation_mismatch;
	uint64_t continuation_no_match, producer_join, producer_missing;
	uint64_t sample_overflow, tuple_overflow, tuple_hits, activation_rejected;
	uint64_t activation_pending_shutdown;
	bool activation_active;
	uint8_t activation_step, activation_engine;
	uint32_t activation_frame, activation_continuation;
	int activation_match;
};
static ActivationOwnerCensus g_activation_owner = {};

/* Complete fixed-v02.27 mirror of decoded instructions that write r22/A6.
 * It is deliberately not a RAM or recompiler coverage claim. Three rows are
 * consumed by the admitted LINK/UNLK compounds; every other exact row destroys
 * alias provenance because its typed source has not been authenticated. */
struct A6WriterAdapter { uint32_t pc, opcode; int8_t operand_a, operand_b; bool admitted; };
const A6WriterAdapter kA6Writers[] = {
	{0x68060b08u,0x3ad60001u,22,-1,false},{0x68060b18u,0x3ad60001u,22,-1,false},
	{0x68060b28u,0x3ad60002u,22,-1,false},{0x68060b38u,0x3ad60002u,22,-1,false},
	{0x68060b48u,0x3ad60004u,22,-1,false},{0x68060b58u,0x3ad60004u,22,-1,false},
	{0x68060b68u,0x7ed62214u,22,4,false},{0x68061390u,0xb496fffeu,22,4,false},
	{0x680613b4u,0x9496fffcu,22,4,false},{0x68061658u,0x3ad60004u,22,-1,false},
	{0x68061944u,0x3ad60002u,22,-1,false},{0x68061eb8u,0x9c96ffffu,22,4,false},
	{0x68061ef8u,0x3ad60001u,22,-1,false},{0x6806338cu,0x7c962378u,4,-1,false},
	{0x680633acu,0x7c761b78u,3,-1,false},{0x680649d4u,0x7ec4b214u,4,22,false},
	{0x68064ad4u,0x7ec4b050u,4,22,false},{0x680657e8u,0x7cf63b78u,7,-1,false},
	{0x68065cccu,0x3ad60002u,22,-1,false},{0x68065d28u,0x84d6fffcu,22,-1,false},
	{0x68065d88u,0x84d6fffcu,22,-1,false},{0x68065decu,0x3ad60004u,22,-1,false},
	{0x680661ccu,0x7c360b78u,22,1,true},{0x680661f0u,0x7c761b78u,22,3,true},
	{0x68066218u,0x7c360b78u,1,-1,false},{0x68068680u,0x7ec33a14u,3,7,false},
	{0x6806886cu,0x7c761b78u,22,3,true},{0x680688d8u,0x7c761b78u,3,-1,false},
	{0x68068bc8u,0x86c30004u,3,-1,false},{0x68068df4u,0xaec30002u,3,-1,false},
	{0x6806ba78u,0x7c360b78u,1,-1,false},{0x6806bdc8u,0x8cd6ffffu,22,-1,false},
	{0x6806be28u,0x8cd6ffffu,22,-1,false},{0x6806be8cu,0x3ad60001u,22,-1,false},
	{0x6806bee8u,0xa4d6fffeu,22,-1,false},{0x6806bf48u,0xa4d6fffeu,22,-1,false},
	{0x6806c1e0u,0x7c761b78u,3,-1,false},{0x6806e1e8u,0x82c50038u,5,-1,false},
	{0x6806e9acu,0x3ac00000u,-1,-1,false},
};
const unsigned kA6WriterCount = sizeof(kA6Writers) / sizeof(kA6Writers[0]);

/* A5/r21 is a shorter-lived decoded-handler stack cursor. This fixed-v02.27
 * mirror is exhaustive only for the reviewed ROM arena, not RAM or generated
 * recompiler code. The three special writes participate in the exact compound;
 * every other row destroys the temporary typed receipt. */
struct A5WriterAdapter { uint32_t pc, opcode; int8_t operand_a, operand_b; bool admitted; };
const A5WriterAdapter kA5Writers[] = {
	{0x68060a88u,0x3ab50001u,21,-1,false},{0x68060a98u,0x3ab50001u,21,-1,false},
	{0x68060aa8u,0x3ab50002u,21,-1,false},{0x68060ab8u,0x3ab50002u,21,-1,false},
	{0x68060ac8u,0x3ab50004u,21,-1,false},{0x68060ad8u,0x3ab50004u,21,-1,false},
	{0x68060ae8u,0x7eb52214u,21,4,false},{0x68061350u,0xb495fffeu,21,4,false},
	{0x68061374u,0x9495fffcu,21,4,false},{0x680615f8u,0x3ab50004u,21,-1,false},
	{0x680618e4u,0x3ab50002u,21,-1,false},{0x68061df8u,0x9c95ffffu,21,4,false},
	{0x68061e38u,0x3ab50001u,21,-1,false},{0x6806334cu,0x7c952378u,4,-1,false},
	{0x6806336cu,0x7c751b78u,21,3,true},{0x680649b4u,0x7ea4aa14u,4,21,false},
	{0x68064ab4u,0x7ea4a850u,4,21,false},{0x680657d8u,0x7cf53b78u,7,-1,false},
	{0x68065960u,0x7c350b78u,21,1,true},{0x68065968u,0x7c350b78u,21,1,true},
	{0x68065cc0u,0x3ab50002u,21,-1,false},{0x68065d1cu,0x84d5fffcu,21,-1,false},
	{0x68065d7cu,0x84d5fffcu,21,-1,false},{0x68065de0u,0x3ab50004u,21,-1,false},
	{0x6806866cu,0x7ea33a14u,3,7,false},{0x68068bc0u,0x86a30004u,3,-1,false},
	{0x68068decu,0xaea30002u,3,-1,false},{0x68068fc0u,0x3ab5fffcu,21,-1,false},
	{0x68068fccu,0x95d50004u,21,14,false},{0x68068fe8u,0x3ab50004u,21,-1,false},
	{0x68069008u,0x3ab5fffcu,21,-1,false},{0x6806900cu,0x84950004u,21,-1,false},
	{0x68069034u,0x3ab50004u,21,-1,false},{0x680692e0u,0x3ab50004u,21,-1,false},
	{0x68069314u,0x94950004u,21,4,false},{0x68069338u,0x3ab50002u,21,-1,false},
	{0x68069598u,0x3ab50001u,21,-1,false},{0x6806ba68u,0x7ed5b378u,22,-1,false},
	{0x6806ba70u,0x7c350b78u,1,-1,false},{0x6806bdbcu,0x8cd5ffffu,21,-1,false},
	{0x6806be1cu,0x8cd5ffffu,21,-1,false},{0x6806be80u,0x3ab50001u,21,-1,false},
	{0x6806bedcu,0xa4d5fffeu,21,-1,false},{0x6806bf3cu,0xa4d5fffeu,21,-1,false},
	{0x6806c1ccu,0x7c751b78u,3,-1,false},{0x6806e1e4u,0x82a50034u,5,-1,false},
	{0x6806e9a8u,0x3aa00000u,-1,-1,false},
};
const unsigned kA5WriterCount = sizeof(kA5Writers) / sizeof(kA5Writers[0]);
struct A5Temp {
	bool active;
	uint8_t route, step, engine;
	uint32_t cursor;
	StackRef ref;
	OwnerId owner;
	uint64_t generation;
	uint32_t last_pc, last_opcode;
};
struct A5Census {
	uint64_t producer_started[2], producer_completed[2], return_started;
	uint64_t return_committed, tail_completed, retries, wrong_order;
	uint64_t wrong_opcode, wrong_value, engine_mismatch, failed_branch;
	uint64_t pending_shutdown, foreign_writes, foreign_pending;
	uint64_t writer_opcode_mismatch, engine[2][2];
	uint32_t first_foreign_pending_pc, first_foreign_pending_opcode;
	bool mismatch_recorded;
	uint8_t mismatch_route, mismatch_step, mismatch_expected_engine, mismatch_actual_engine;
	uint32_t mismatch_expected_pc, mismatch_expected_opcode;
	uint32_t mismatch_actual_pc, mismatch_actual_opcode;
	uint32_t mismatch_last_pc, mismatch_last_opcode;
};
static A5Temp g_a5 = {};
static A5Census g_a5_census = {};

enum { kExceptionEpochCapacity = 8 };
struct ExceptionEpochEntry {
	FrameId frame;
	ReturnRef return_ref;
	StackRef authority_stack;
	uint32_t frame_r1, saved_pc, handler_pc;
	uint32_t aline_continuation_cell, aline_continuation;
	uint64_t aline_receipt_version;
	uint64_t epoch, authority_generation, context_incarnation;
	OwnerId authority_owner;
	uint8_t authority_bank;
	uint32_t context_key;
};
struct ExceptionBoundaryPending {
	bool active;
	bool banked;
	TxnId txn;
	FrameId frame;
	ReturnRef return_ref;
	StackRef stack;
	OwnerId authority_owner;
	uint64_t epoch, authority_generation, context_incarnation;
	uint64_t boundary_generation;
	FrameId boundary_top;
	uint8_t engine, step;
	uint8_t authority_bank;
	uint32_t boundary_depth, context_key;
	uint32_t pre_r1, frame_r1, saved_pc, handler_pc;
	uint32_t last_pc, last_opcode, last_a, last_b, last_c;
};
struct ExceptionBoundaryCensus {
	uint64_t staged, committed, banked, inherited, unbanked, unknown_bank, overlap;
	uint64_t wrong_order, wrong_opcode, wrong_value, engine_mismatch;
	uint64_t stage_failed, validate_failed, mark_failed, commit_failed;
	uint64_t epoch_loss, pending_shutdown, retries, overflow;
	uint64_t engine[2][2];
	ExceptionEpochEntry entries[kExceptionEpochCapacity];
	unsigned count;
};
static ExceptionBoundaryPending g_exception_pending = {};
static ExceptionBoundaryCensus g_exception_census = {};
static bool g_exception_bank_receipt = false;

/* Evidence-only lifetime census. Unlike the eight-entry authority-retention
 * table above, this shadow LIFO measures the whole exact exception population.
 * Numeric frame cells classify a measured consumer but never authorize a
 * BoundaryState mutation; saturation is loud and stops classification. */
#ifndef NS_DR_EXCEPTION_SHADOW_CAPACITY
#define NS_DR_EXCEPTION_SHADOW_CAPACITY 256
#endif
static_assert(NS_DR_EXCEPTION_SHADOW_CAPACITY > 0,
	"exception shadow capacity must be positive");
enum { kExceptionShadowCapacity = NS_DR_EXCEPTION_SHADOW_CAPACITY,
	kExceptionRetireWindowCapacity = 16,
	kExceptionVectorCapacity = 32 };
struct ExceptionShadowFrame {
	uint32_t frame_r1, saved_pc, vector, handler_pc, context_key;
	uint64_t context_incarnation, identity_sequence;
	StackRef authority_stack;
	OwnerId authority_owner;
	uint64_t authority_generation;
	uint8_t authority_bank;
	uint32_t aline_continuation_cell, aline_continuation;
	uint64_t aline_receipt_sequence;
	uint32_t aline_rtd_handler_cell, aline_rtd_handler;
	uint64_t aline_rtd_receipt_sequence;
};
struct ExceptionShadowPending {
	bool active;
	uint8_t engine, step;
	uint32_t pre_r1, frame_r1, saved_pc, vector, handler_pc;
	uint32_t context_key, last_pc, last_opcode, last_a, last_b, last_c;
	uint64_t context_incarnation;
	StackRef authority_stack;
	OwnerId authority_owner;
	uint64_t authority_generation;
	uint8_t authority_bank;
};
enum ExceptionRetireRoute { EXC_RETIRE_GUEST = 0, EXC_RETIRE_FE01 = 1 };
enum ExceptionRetireClass { EXC_RETIRE_ABSENT = 0, EXC_RETIRE_TOP = 1,
	EXC_RETIRE_DEEPER = 2 };
struct ExceptionRetireWindow {
	bool active, format0, physical_top;
	uint8_t route, classification, engine, step;
	unsigned frame_index;
	uint32_t frame_r1, saved_pc, fetch_pc, context_key, authority_context_key;
	uint64_t context_incarnation, context_receipt_version, sequence;
	StackRef authority_stack;
	OwnerId authority_owner;
	uint64_t authority_generation;
	uint8_t authority_bank;
	uint32_t last_pc, last_opcode, last_a;
};
struct RteFormatPrelude {
	bool active, complete;
	uint8_t engine, step;
	uint32_t frame_r1, format_word, context_key;
	uint64_t context_incarnation;
	uint32_t last_pc, last_opcode, last_a, last_b;
};
struct RteBoundaryPending {
	bool active; uint8_t engine; bool format0; TxnId txn; FrameId frame;
	ReturnRef return_ref; StackRef stack; OwnerId owner;
	uint64_t authority_generation, context_incarnation, context_receipt_version;
	uint64_t epoch_serial, boundary_generation, window_sequence;
	uint8_t authority_bank, epoch_state; unsigned retained_index;
	uint32_t context_key, boundary_depth, frame_r1, saved_pc, target;
	uint32_t last_pc, last_opcode, last_a;
};
struct ExceptionVectorCount { uint32_t vector; uint64_t hits; };
struct AlineSlotPending {
	bool active;
	uint8_t kind, engine, step;
	uint32_t cursor, frame_r1, saved_pc, source, base, displacement;
	uint64_t frame_sequence;
	ExceptionRetireWindow authority;
};
struct AlineRtsPending {
	bool active;
	uint8_t engine, step;
	uint32_t frame_r1, continuation;
	uint64_t frame_sequence;
	ExceptionRetireWindow authority;
};
struct AlineRtdPending {
	bool active; uint8_t engine, step;
	uint32_t frame_r1, handler;
	uint64_t frame_sequence;
	ExceptionRetireWindow authority;
};
struct AlineBoundarySlotPending {
	bool active; uint8_t kind, step; FrameId frame;
	uint32_t source, base, displacement;
};
struct AlineBoundaryReturnPending {
	bool active, staged; uint8_t step; FrameId frame; TxnId txn;
	uint32_t frame_r1, continuation, last_pc, last_opcode;
	uint32_t last_a, last_b, last_c;
};
enum AlineMismatchCause { ALINE_MISMATCH_NONE, ALINE_MISMATCH_HANDLER,
	ALINE_MISMATCH_SOURCE, ALINE_MISMATCH_BASE, ALINE_MISMATCH_DISPLACEMENT,
	ALINE_MISMATCH_RTS_TARGET, ALINE_MISMATCH_RTS_CURSOR,
	ALINE_MISMATCH_RTS_FETCH, ALINE_MISMATCH_RTS_SP,
	ALINE_MISMATCH_SLOT_CONTEXT, ALINE_MISMATCH_RTS_CONTEXT };
struct AlineFirstMismatch {
	bool valid; uint8_t cause, engine, kind, step; unsigned depth;
	uint64_t ordinal;
	uint32_t pc, opcode, actual_a, actual_b, actual_c;
	uint32_t expected_a, expected_b, expected_c, cursor;
	uint32_t top_frame_r1, top_saved_pc, top_handler_pc, top_context_key;
	uint64_t top_context_incarnation, top_receipt_sequence;
};
struct ExceptionFirstOverflow {
	bool valid; uint8_t engine; unsigned depth; uint64_t ordinal;
	uint32_t frame_r1, saved_pc, vector, handler_pc, context_key;
	uint64_t context_incarnation;
	ExceptionShadowFrame top;
};
struct ExceptionLifetimeCensus {
	ExceptionShadowFrame frames[kExceptionShadowCapacity];
	ExceptionRetireWindow windows[kExceptionRetireWindowCapacity];
	ExceptionVectorCount vectors[kExceptionVectorCapacity];
	ExceptionShadowPending pending;
	unsigned depth, max_depth, vector_count;
	uint64_t entered, overflow, pending_overlap, wrong_order, wrong_opcode;
	uint64_t wrong_value, engine_mismatch, pending_shutdown, retries;
	uint64_t armed[2][3], completed[2], consumed[2], target_mismatch[2];
	uint64_t context_mismatch[2], retire_overflow, retire_orphan;
	uint64_t retire_wrong_order[2], fe01_armed, fe01_abandoned, sequence;
	uint64_t physical_top[2], context_top[2], absent_no_context[2];
	uint64_t absent_foreign_r1[2];
	RteFormatPrelude rte_format[2];
	uint64_t format0_started, format0_completed, format0_consumed;
	uint64_t format0_rejected, format0_retries, format0_pending_shutdown;
	RteBoundaryPending rte_boundary;
	uint64_t rte_boundary_staged, rte_boundary_committed, rte_boundary_rejected;
	uint64_t rte_boundary_retries, rte_boundary_engine[2][2];
	AlineSlotPending aline_slot;
	AlineRtsPending aline_rts;
	AlineRtdPending aline_rtd;
	AlineBoundarySlotPending aline_boundary_slot;
	AlineBoundaryReturnPending aline_boundary_return;
	uint64_t aline_slot_armed, aline_slot_committed, aline_slot_abandoned;
	uint64_t aline_rts_armed, aline_rts_completed, aline_rts_consumed;
	uint64_t aline_overlap, aline_wrong_order, aline_wrong_opcode;
	uint64_t aline_wrong_value, aline_invalid_engine, aline_context_mismatch;
	uint64_t aline_no_receipt, aline_receipt_sequence;
	uint64_t aline_rtd_slot_armed, aline_rtd_slot_committed;
	uint64_t aline_rtd_armed, aline_rtd_completed, aline_rtd_consumed, aline_rtd_no_receipt;
	uint64_t aline_rtd_wrong_order, aline_rtd_wrong_opcode;
	uint64_t aline_rtd_target_mismatch, aline_rtd_immediate_mismatch;
	uint64_t aline_rtd_context_mismatch, aline_rtd_pending_shutdown;
	uint64_t aline_rtd_receipt_sequence, frame_sequence;
	uint64_t aline_handler_mismatch, aline_source_mismatch, aline_base_mismatch;
	uint64_t aline_displacement_mismatch, aline_rts_target_mismatch;
	uint64_t aline_rts_cursor_mismatch, aline_rts_fetch_mismatch;
	uint64_t aline_rts_sp_mismatch, aline_slot_context_mismatch;
	uint64_t aline_rts_context_mismatch, diagnostic_ordinal;
	uint64_t aline_boundary_staged, aline_boundary_committed;
	uint64_t aline_boundary_rejected, aline_boundary_retries;
	uint64_t depth_milestone_ordinal[6];
	AlineFirstMismatch first_aline_mismatch;
	ExceptionFirstOverflow first_overflow;
};
static ExceptionLifetimeCensus g_exception_lifetime = {};

/* RTE is not a short load/fetch pair: its helper can execute nested DR work
 * before c3ec restores SR/bank state.  These bounded windows retain only
 * correlation evidence.  In particular, neither a matching numeric r1/PC nor
 * a completed bank-switch grammar authorizes a BoundaryState pop. */
enum { kRteWindowCapacity = 8, kRteSignatureCapacity = 32 };
enum RteRouteBit {
	RTE_ROUTE_BLRL = 1u << 0, RTE_ROUTE_ADD4 = 1u << 1,
	RTE_ROUTE_ADD8 = 1u << 2, RTE_ROUTE_SR_CALL = 1u << 3,
	RTE_ROUTE_C3EC = 1u << 4, RTE_ROUTE_C3F0 = 1u << 5,
	RTE_ROUTE_C3F4 = 1u << 6, RTE_ROUTE_GENERIC = 1u << 7,
	RTE_ROUTE_NO_CHANGE = 1u << 8, RTE_ROUTE_FETCH = 1u << 9,
	RTE_ROUTE_SUCCESSOR = 1u << 10, RTE_ROUTE_PRELUDE = 1u << 11
};
enum RteRetention { RTE_UNRETAINED = 0, RTE_RETAINED_TOP, RTE_RETAINED_NON_TOP };
struct RteWindow {
	bool active;
	uint8_t arm_engine, retention;
	uint16_t route;
	uint32_t frame_r1, saved_pc, fetch_pc, context_key, authority_context_key;
	uint64_t epoch, sequence, context_incarnation;
};
struct RteSignature { uint16_t route; uint8_t retention; uint64_t hits; };
struct RteCorrelationCensus {
	RteWindow windows[kRteWindowCapacity];
	RteSignature signatures[kRteSignatureCapacity];
	uint64_t preludes[2], opened[3], completed[3], engine[2][2];
	uint64_t opcode_mismatch, target_mismatch, successor_mismatch;
	uint64_t overlap, overflow, signature_overflow, orphan, prelude_mismatch;
	uint64_t epoch_loss, context_mismatch, pending_shutdown;
	uint64_t next_sequence;
	unsigned signature_count;
};
static RteCorrelationCensus g_rte = {};
static bool g_rte_prelude[2] = {};
struct BankTransferSnapshot {
	bool active;
	DrStackBank source;
	StackRef ref;
	uint64_t generation, epoch;
};
static BankTransferSnapshot g_bank_transfer = {};

enum OrdinaryBoundaryKind { ORDINARY_BOUNDARY_NONE = 0,
	ORDINARY_BOUNDARY_CALL, ORDINARY_BOUNDARY_RETURN };
struct OrdinaryBoundaryPending {
	bool active;
	OrdinaryBoundaryKind kind;
	TxnId txn;
	ReturnRef return_ref;
	uint64_t epoch;
	uint16_t entry_index;
	uint32_t pre_r1, saved_r24, successor_pc, successor_opcode;
	uint8_t engine;
};
struct OrdinaryBoundaryCensus {
	uint64_t call_staged, call_committed, return_staged, return_committed;
	uint64_t unknown_bank, overlap, aborted, stage_failed, validate_failed;
	uint64_t mark_failed, commit_failed, wrong_successor, wrong_continuation;
	uint64_t stale, epoch_loss, pending_shutdown;
	uint64_t retries;
	uint64_t engine[2][2];
};
static OrdinaryBoundaryPending g_boundary_pending = {};
static OrdinaryBoundaryCensus g_boundary_census = {};
static uint32_t g_boundary_frame_serial = 1;

/* The shared JSR handler names neither its 68k producer nor its continuation.
 * This bounded grammar earns both from e0c's exact addi effect, then carries
 * only the r3 object named by the two target-word loads. Numeric values remain
 * correlation evidence; the instruction family supplies their Effective realm. */
struct OrdinaryJsrProducerPending {
	bool active;
	uint8_t expected, engine, route;
	uint32_t producer, target_base, expected_target, continuation;
	FrameId parent_frame;
	uint64_t epoch;
	uint64_t armed, completed, wrong_order, wrong_opcode, wrong_value;
	uint64_t overlap, epoch_loss, pending_shutdown, engine_pair[2][2];
	uint64_t route_armed[3], route_completed[3];
};
static OrdinaryJsrProducerPending g_ordinary_jsr = {};
enum { ORDINARY_JSR_ROUTE_NONE = 0, ORDINARY_JSR_ROUTE_BASELINE,
	ORDINARY_JSR_ROUTE_INNER_ACTIVATION };

struct R1RelocationStep {
	uint32_t pc, pre_a, pre_b, post;
	uint8_t engine;
};
struct R1RelocationWindow {
	R1RelocationStep steps[kR1RelocationCapacity];
	bool active, pending;
	uint8_t expected, pending_step, arm_engine;
	uint16_t entry_index;
	uint64_t entry_epoch;
	uint64_t armed, completed, engine[2][2];
	uint64_t wrong_order, wrong_opcode, missing_successor, overlap;
	uint64_t pending_shutdown, overflow, epoch_loss, unexpected_writer;
	uint64_t stale_entry, alias_conflict, wrong_destination, wrong_returned;
};
static R1RelocationWindow g_r1_relocation = {};

struct R1BaseEvidence {
	uint32_t pc, a, b;
	uint8_t engine;
};
struct R1BaseSelectionWindow {
	R1BaseEvidence evidence[kR1BaseEvidenceCapacity];
	bool active, complete;
	uint8_t expected, evidence_count, arm_engine;
	uint32_t ram_size;
	uint64_t armed, completed, engine[2][2];
	uint64_t wrong_order, wrong_opcode, missing_successor, wrong_value, alternate_branch;
	uint64_t overlap, epoch_loss, pending_shutdown, overflow;
};
static R1BaseSelectionWindow g_r1_base = {};

void stack_epoch_invalidate();
void stack_cursor_correlations_cancel(TargetDisposition disposition);
ContextBankSnapshot context_bank_snapshot();
bool context_authority_restore(const ContextBankSnapshot &in);
void context_authority_suspend();
void a6_alias_invalidate();
bool stack_transition_pc_is_pinned(uint32_t pc);
bool ordinary_epoch_site(uint32_t pc);
bool ordinary_epoch_aline_site(uint32_t pc);
bool ordinary_jsr_site(uint32_t pc);

void authority_first_record(uint8_t kind, uint32_t pc, uint32_t opcode,
	int engine)
{
	AuthorityFirstEvent next = {};
	next.kind = kind;
	next.state = (uint8_t)g_stack_epoch.state;
	next.bank = (uint8_t)g_current_bank.current;
	next.engine = (uint8_t)engine;
	next.pc = pc;
	next.opcode = opcode;
	next.typed_key = g_nk_context_typed_key;
	next.active_key = g_nk_context_active_key;
	next.incarnation = g_nk_context_incarnation;
	next.detail_a = g_authority_current_a;
	next.detail_b = g_authority_current_b;
	next.repeats = 1;
	if (g_authority_first_count) {
		AuthorityFirstEvent &last = g_authority_first[g_authority_first_count - 1];
		if (last.kind == next.kind && last.state == next.state &&
		    last.bank == next.bank && last.engine == next.engine &&
		    last.pc == next.pc && last.opcode == next.opcode &&
		    last.typed_key == next.typed_key && last.active_key == next.active_key &&
		    last.detail_a == next.detail_a && last.detail_b == next.detail_b &&
		    last.incarnation == next.incarnation) {
			++last.repeats;
			return;
		}
	}
	/* Repeated global invalidators are themselves useful evidence, but must not
	 * consume the whole bounded ledger before the first direct/NK context event.
	 * Keep their first distinct sites in sequence and reserve the remainder for
	 * the authority chronology this diagnostic exists to expose. */
	if (kind == AUTH_FIRST_INVALIDATE &&
	    g_authority_first_invalidation_count >= 16) {
		++g_authority_first_invalidation_dropped;
		return;
	}
	if (kind == AUTH_FIRST_INVALIDATE)
		++g_authority_first_invalidation_count;
	if (g_authority_first_count < kAuthorityFirstCapacity)
		g_authority_first[g_authority_first_count++] = next;
}

StackTransitionAuthorityEffect stack_transition_authority_effect(uint32_t pc)
{
	/* Every rejected adapter is deliberately classified here. The vector
	 * load/store rows operate on emulated payload, not the architectural stack
	 * pointer; treating their high-volume census as an r1 writer used to erase
	 * an otherwise authenticated bank epoch. There is intentionally no
	 * permissive default: a newly generated reject fails closed until reviewed. */
	switch (pc) {
	case 0x68067bc4u:
	case 0x6806a9bcu: case 0x6806a9c0u:
	case 0x6806aa1cu: case 0x6806aa24u:
	case 0x6806aa64u: case 0x6806aa68u:
	case 0x6806aa84u: case 0x6806aa8cu:
	case 0x6806aad0u: case 0x6806aad4u:
	case 0x6806ab2cu: case 0x6806ab30u:
	case 0x6806ab70u: case 0x6806ab78u:
	case 0x6806abd4u: case 0x6806abd8u:
	case 0x6806abfcu: case 0x6806ac04u:
	case 0x68068a18u: case 0x68068c88u: case 0x68068ca4u:
	case 0x6806c78cu: case 0x6806c790u:
	case 0x6806c81cu: case 0x6806c820u:
	case 0x6806c82cu: case 0x6806c838u:
	case 0x6806ea04u:
	/* The reset grammar's dispatch tail is also entered independently after the
	 * cold reset. These words do not write r1 or select a saved stack bank; an
	 * orphan tail is census evidence, not contradictory authority evidence. */
	case 0x6806e9d8u: case 0x6806e9dcu:
	case 0x6806e9e0u: case 0x6806e9e4u:
		return STACK_EFFECT_CENSUS_ONLY;
	case 0x680633ecu: case 0x680657f8u:
	case 0x680658d0u: case 0x680658f0u: case 0x68065910u:
	case 0x68065930u: case 0x68065950u: case 0x68065970u:
	case 0x68068694u: case 0x68068788u:
	case 0x680687c4u: case 0x68068bd0u:
	case 0x68068e08u: case 0x680697e0u:
	case 0x680698b0u: case 0x6806c1f4u: case 0x6806c2f0u:
	case 0x6806c7e4u: case 0x6806c7f0u:
		return STACK_EFFECT_INVALIDATE_CURSOR_CORRELATIONS;
	case 0x6806e86cu: case 0x6806e898u:
	case 0x6806e9b0u: case 0x6806e9b4u:
	case 0x6806e9b8u: case 0x6806e9bcu: case 0x6806e9c0u:
	case 0x6806e9c4u: case 0x6806e9c8u: case 0x6806e9ccu:
	case 0x6806e9d0u: case 0x6806e9d4u:
	case 0x6806f900u: case 0x6806f904u:
	case 0x6806f908u:
	case 0x6806f90cu: case 0x6806f910u: case 0x6806fa00u:
	case 0x6806fa04u: case 0x6806fa08u: case 0x6806fa0cu: case 0x6806fa10u:
	case 0x6806fb00u: case 0x6806fb04u: case 0x6806fb0cu:
	case 0x6806fb08u: case 0x6806fb10u: case 0x6806fc00u: case 0x6806fc04u:
	case 0x6806fc08u: case 0x6806fc0cu: case 0x6806fc10u: case 0x6806fd00u:
	case 0x6806fd04u: case 0x6806fd08u: case 0x6806fd0cu: case 0x6806fd10u:
		return STACK_EFFECT_INVALIDATE_AUTHORITY;
	}
	return STACK_EFFECT_UNCLASSIFIED;
}

const char *target_disposition_name(uint8_t disposition)
{
	switch ((TargetDisposition)disposition) {
	case TARGET_OUTSTANDING:             return "OUTSTANDING";
	case TARGET_TOP_MATCH:               return "TOP_MATCH";
	case TARGET_TOP_MISMATCH:            return "TOP_MISMATCH";
	case TARGET_DEEPER:                  return "DEEPER";
	case TARGET_CENSORED_DEEPER:         return "CENSORED_DEEPER";
	case TARGET_CENSORED_INVALIDATION:   return "CENSORED_INVALIDATION";
	case TARGET_CENSORED_ROTATION:       return "CENSORED_ROTATION";
	}
	return "INVALID";
}

bool ordinary_top_compare(const OrdinaryEpochEntry &entry, int successor_engine,
	uint64_t consumer_event, uint32_t returned_r24)
{
	const bool equal = returned_r24 == entry.saved_r24;
	if (!equal) {
		if (g_ordinary_epoch.mismatch_count == kTargetMismatchCapacity) {
			++g_ordinary_epoch.mismatch_overflow;
			return false;
		}
		TargetMismatchReceipt &r =
			g_ordinary_epoch.mismatch[g_ordinary_epoch.mismatch_count++];
		r.push_event = entry.sequence;
		r.epoch = entry.epoch;
		r.consumer_event = consumer_event;
		r.cell = entry.cell;
		r.saved_r24 = entry.saved_r24;
		r.returned_r24 = returned_r24;
		r.push_engine = entry.push_engine;
		r.push_site = entry.push_site;
		r.successor_engine = (uint8_t)successor_engine;
	}
	if (entry.target_index != 0xffu) {
		TargetLifecycle &target = g_ordinary_epoch.target[entry.target_index];
		target.consumer_event = consumer_event;
		target.returned_r24 = returned_r24;
		target.successor_engine = (uint8_t)successor_engine;
		target.disposition = equal ? TARGET_TOP_MATCH : TARGET_TOP_MISMATCH;
	}
	return true;
}

int ordinary_engine_index(int engine)
{
	if (engine == NS_DR_STACK_ENGINE_JIT) return 0;
	if (engine == NS_DR_STACK_ENGINE_INTERP) return 1;
	return -1;
}

void ordinary_epoch_censor(uint64_t by_engine[2], TargetDisposition disposition)
{
	for (unsigned i = 0; i < g_ordinary_epoch.count; ++i) {
		OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[i];
		if (entry.state == 1 && entry.epoch == g_stack_epoch.serial) {
			entry.state = 2;
			++by_engine[entry.push_engine];
			if (entry.target_index != 0xffu)
				g_ordinary_epoch.target[entry.target_index].disposition = disposition;
		}
	}
}

void ordinary_return_abandon()
{
	if (!g_ordinary_return.active)
		return;
	++g_ordinary_epoch.successor_abandoned;
	g_ordinary_return.active = false;
}

void ordinary_boundary_abort()
{
	if (!g_boundary_pending.active) return;
	if (!boundary_ok(g_state.abort_pending(g_boundary_pending.txn)))
		++g_boundary_census.commit_failed;
	++g_boundary_census.aborted;
	g_boundary_pending = OrdinaryBoundaryPending();
}

void current_bank_invalidate()
{
	g_current_bank.current = DR_BANK_UNKNOWN;
}

int nk_context_site_index(uint32_t pc)
{
	switch (pc) {
	case 0x00f12b68u: return 0; case 0x00f12b6cu: return 1;
	case 0x00f12b70u: return 2; case 0x00f12c38u: return 3;
	case 0x00f12c40u: return 4; case 0x00f12c44u: return 5;
	default: return -1;
	}
}

uint32_t nk_context_opcode(unsigned site)
{
	static const uint32_t op[6] = {
		0x81010004u, 0x9106010cu, 0x90460114u,
		0x8106010cu, 0x91010004u, 0x839d0210u
	};
	return op[site];
}

bool context_boundary_stage(bool restore, TxnId *txn, uint64_t *staged,
	uint64_t *rejected)
{
	if (!g_state.initialized() || g_state.has_pending()) {
		++*rejected;
		return false;
	}
	const ContextFrame &top = g_state.top();
	const BoundaryStatus status = restore ?
		g_state.stage_context_switch_restore(top.id, top.kind, txn) :
		g_state.stage_context_switch_save(top.id, top.kind, txn);
	if (!boundary_ok(status) || !boundary_ok(g_state.validate(*txn))) {
		if (boundary_ok(status)) g_state.abort_pending(*txn);
		++*rejected;
		return false;
	}
	++*staged;
	return true;
}

bool context_boundary_commit(TxnId txn, uint64_t *committed, uint64_t *rejected)
{
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.mark_operated(txn)) ||
	    !boundary_ok(g_state.commit(txn, &receipt)) ||
	    receipt.family != TxnFamily::ContextSwitch ||
	    receipt.effect != TxnEffect::PreserveFrame) {
		if (g_state.has_pending() && g_state.pending().id == txn)
			g_state.abort_pending(txn);
		++*rejected;
		return false;
	}
	++*committed;
	return true;
}

void context_boundary_abort(bool staged, TxnId txn, uint64_t *rejected)
{
	if (!staged) return;
	if (!boundary_ok(g_state.abort_pending(txn))) ++*rejected;
}

int nk_context_receipt_find(uint32_t key)
{
	for (unsigned i = 0; i < g_nk_context_receipt_count; ++i)
		if (g_nk_context_receipts[i].valid &&
		    g_nk_context_receipts[i].key == key) return (int)i;
	return -1;
}

int nk_context_receipt_allocate()
{
	for (unsigned i = 0; i < g_nk_context_receipt_count; ++i)
		if (!g_nk_context_receipts[i].valid) return (int)i;
	if (g_nk_context_receipt_count == kNkContextReceiptCapacity) return -1;
	return (int)g_nk_context_receipt_count++;
}

unsigned nk_context_receipt_valid_count()
{
	unsigned count = 0;
	for (unsigned i = 0; i < g_nk_context_receipt_count; ++i)
		if (g_nk_context_receipts[i].valid) ++count;
	return count;
}

void context_receipts_poison()
{
	rac_child_abort_all();
	++g_nk_context_incarnation;
	if (g_nk_context_incarnation == 0) ++g_nk_context_incarnation;
	for (unsigned i = 0; i < g_nk_context_receipt_count; ++i) {
		if (g_nk_context_receipts[i].valid) ++g_nk_context_census.receipt_revoked;
		g_nk_context_receipts[i].valid = false;
	}
	for (unsigned i = 0; i < g_context_receipt_count; ++i)
		g_context_receipts[i].valid = false;
	++g_nk_context_census.poisons;
	g_nk_context_active_key = 0;
	++g_nk_evidence_incarnation;
	if (g_nk_evidence_incarnation == 0) ++g_nk_evidence_incarnation;
	g_nk_evidence_key = 0;
}

void nk_context_receipts_revoke_key(uint32_t key)
{
	for (unsigned i = 0; i < g_nk_context_receipt_count; ++i) {
		if (g_nk_context_receipts[i].valid && g_nk_context_receipts[i].key == key) {
			g_nk_context_receipts[i].valid = false;
			++g_nk_context_census.receipt_revoked;
		}
	}
}

void direct_context_receipts_revoke_key(uint32_t key)
{
	for (unsigned i = 0; i < g_context_receipt_count; ++i)
		if (g_context_receipts[i].valid && g_context_receipts[i].key == key)
			g_context_receipts[i].valid = false;
}

void nk_context_fail(uint64_t *counter)
{
	++*counter;
	if (g_nk_context_pending.kind)
		rac_child_abort_nk(g_nk_context_pending.engine,
			g_nk_context_pending.key);
	context_boundary_abort(g_nk_context_pending.boundary_staged,
		g_nk_context_pending.boundary_txn, &g_nk_context_census.boundary_reject);
	g_nk_context_pending = NkContextPending();
	/* These are exact supervisor memory operations. A malformed compound means
	 * the context switch escaped the authenticated grammar, so preserving any
	 * live owner would attach it to an unknown execution context. */
	context_receipts_poison();
	stack_epoch_invalidate();
}

bool nk_context_bind_initial_dr_frames(uint32_t key)
{
	++g_nk_context_census.bind_attempted;
	/* ExceptionEpochEntry is an authority record.  Before the first typed save,
	 * zero means the already-authenticated DR bank, and the completed save
	 * supplies its missing ContextBlock type.  Evidence-only shadow frames may
	 * belong to other restored execution contexts and never participate. */
	for (unsigned i = 0; i < g_exception_census.count; ++i) {
		const ExceptionEpochEntry &e = g_exception_census.entries[i];
		if (e.context_key != 0 ||
		    e.authority_generation != g_current_bank.generation ||
		    e.authority_owner != g_current_bank.owner ||
		    e.authority_bank != (uint8_t)g_current_bank.current ||
		    e.context_incarnation != g_nk_context_incarnation) {
			++g_nk_context_census.bind_foreign;
			return false;
		}
	}
	for (unsigned i = 0; i < g_exception_census.count; ++i) {
		ExceptionEpochEntry &e = g_exception_census.entries[i];
		if (e.context_key == 0) {
			e.context_key = key;
			++g_nk_context_census.bind_retention;
		}
	}
	return true;
}

void nk_evidence_observe_save()
{
	/* Save's key operand names the saved ContextBlock, not necessarily the DR
	 * context which executed the compound.  Only restore commit changes the
	 * ongoing execution-evidence identity. */
	++g_nk_context_census.evidence_save;
}

bool nk_context_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	const int site = nk_context_site_index(pc);
	if (site < 0) return false;
	authority_first_record(AUTH_FIRST_NK, pc, opcode, engine);
	const int ei = ordinary_engine_index(engine);
	++g_nk_context_census.raw[site];
	if (g_nk_context_census.first_count < kNkContextFirstCapacity) {
		const unsigned first = g_nk_context_census.first_count++;
		g_nk_context_census.first_pc[first] = pc;
		g_nk_context_census.first_a[first] = a;
		g_nk_context_census.first_b[first] = b;
	}
	if (opcode != nk_context_opcode((unsigned)site)) {
		nk_context_fail(&g_nk_context_census.wrong_opcode);
		return true;
	}
	if (ei < 0) {
		nk_context_fail(&g_nk_context_census.engine_mismatch);
		return true;
	}
	const uint8_t kind = site < 3 ? 1 : 2;
	const uint8_t step = (uint8_t)(site % 3);
	NkContextPending &p = g_nk_context_pending;
	if (step == 0) {
		if (p.kind) {
			/* Re-execution of the same load before it commits is a storage-fault
			 * retry. Any other start would overwrite evidence, so reject both. */
			if (p.kind == kind && p.step == 1 && p.engine == ei &&
			    ((kind == 1 && p.ewa == a) || (kind == 2 && p.key == a))) {
				++g_nk_context_census.retries;
				return true;
			}
			nk_context_fail(&g_nk_context_census.overlap);
			return true;
		}
		p.kind = kind; p.step = 1; p.engine = (uint8_t)ei;
		if (kind == 1) {
			p.ewa = a;
			if (!g_nk_context_ewa) g_nk_context_ewa = a;
			else if (g_nk_context_ewa != a) ++g_nk_context_census.ewa_mismatch;
		} else {
			p.key = a;
			const int slot = nk_context_receipt_find(a);
			const int child = slot < 0 ? rac_child_find(4,(uint8_t)ei,a) : -1;
			p.version = slot >= 0 ? g_nk_context_receipts[slot].version : 0;
			p.incarnation = slot >= 0 ? g_nk_context_receipts[slot].incarnation :
				g_nk_context_incarnation;
			p.typed = slot >= 0 || child >= 0;
			p.scoped_child = child >= 0;
			p.scoped_slot = child >= 0 ? (uint16_t)child : 0xffffu;
			if (child >= 0) {
				g_rac_child[child].nk_engine=(uint8_t)ei;
				p.version=g_rac_child[child].direct_version;
				p.incarnation=g_rac_child[child].incarnation;
			}
			if (p.typed) {
				if (!context_boundary_stage(true, &p.boundary_txn,
				    &g_nk_context_census.boundary_stage,
				    &g_nk_context_census.boundary_reject)) {
					nk_context_fail(&g_nk_context_census.boundary_mismatch);
					return true;
				}
				p.boundary_staged = true;
			}
		}
		++g_nk_context_census.started[kind - 1];
		return true;
	}
	if (step == 1 && p.kind == kind && p.step == 2 && p.engine == ei &&
	    ((kind == 1 && p.key == a && p.value == b) ||
	     (kind == 2 && p.ewa == a && p.value == b))) {
		++g_nk_context_census.retries;
		return true;
	}
	if (!p.kind || p.kind != kind || p.step != step || p.engine != ei) {
		if (p.kind && p.engine != ei)
			nk_context_fail(&g_nk_context_census.engine_mismatch);
		else
			nk_context_fail(&g_nk_context_census.wrong_order);
		return true;
	}
	if (step == 1) {
		if (kind == 1) {
			p.key = a; p.value = b;
			p.typed = g_stack_epoch.state == STACK_EPOCH_VALID &&
				g_state.initialized() &&
				g_current_bank.current != DR_BANK_UNKNOWN &&
				g_current_bank.ref[g_current_bank.current].is_known() &&
				g_current_bank.owner.valid() && g_current_bank.generation != 0;
			if (p.typed) {
				if (!context_boundary_stage(false, &p.boundary_txn,
				    &g_nk_context_census.boundary_stage,
				    &g_nk_context_census.boundary_reject)) {
					nk_context_fail(&g_nk_context_census.boundary_mismatch);
					return true;
				}
				p.boundary_staged = true;
			}
		} else {
			p.ewa = a; p.value = b;
			if (!g_nk_context_ewa) g_nk_context_ewa = a;
			else if (g_nk_context_ewa != a) ++g_nk_context_census.ewa_mismatch;
		}
		p.step = 2;
		return true;
	}
	/* b70 still names r6, so it proves the save store's base did not change.
	 * c44 is only an exact post-store successor; its opcode names no context
	 * operand, and therefore contributes ordering but no sampled residue. */
	if (kind == 1 && a != p.key) {
		nk_context_fail(&g_nk_context_census.wrong_value);
		return true;
	}
	if (kind == 1) {
		nk_evidence_observe_save();
		const bool typed = p.typed;
		if (typed) {
			const int scoped_candidate=rac_child_find(5,(uint8_t)ei,p.key);
			if (scoped_candidate>=0 && g_rac_scoped_active!=scoped_candidate) {
				rac_child_reject((unsigned)scoped_candidate);
				nk_context_fail(&g_nk_context_census.boundary_mismatch);
				return true;
			}
			if (!p.boundary_staged ||
			    !context_boundary_commit(p.boundary_txn,
				&g_nk_context_census.boundary_commit,
				&g_nk_context_census.boundary_reject)) {
				nk_context_fail(&g_nk_context_census.boundary_mismatch);
				return true;
			}
			const int scoped=scoped_candidate;
			if (scoped>=0) {
				RacChildLineage &l=g_rac_child[scoped];
				rac_rfi_censor((unsigned)scoped);
				rac_scheduler_save_clear((unsigned)scoped);
				l.new_value=p.value; l.child_snapshot=context_bank_snapshot(); l.step=6;
				rac_chronology_record(0x00f12b70u,(uint8_t)ei,p.key,6,scoped);
				const int parent=nk_context_receipt_find(l.parent_key);
				if (parent<0 || g_nk_context_receipts[parent].version!=l.parent_version ||
				    g_nk_context_receipts[parent].incarnation!=l.incarnation ||
				    g_nk_context_receipts[parent].snapshot.boundary_depth!=g_state.depth() ||
				    g_nk_context_receipts[parent].snapshot.boundary_top!=g_state.top().id) {
					++g_rac_child_census.rejected; l.active=false;
				} else {
					g_nk_context_receipts[parent].snapshot.boundary_generation=
						g_state.generation();
				}
				g_rac_scoped_active=-1;
				++g_rac_child_census.child_save;
				++g_nk_context_census.typed_save;
			} else {
			if (!g_nk_context_typed_key) {
				if (!nk_context_bind_initial_dr_frames(p.key)) {
					nk_context_fail(&g_nk_context_census.boundary_mismatch);
					return true;
				}
				g_nk_context_typed_key = p.key;
			}
			else if (g_nk_context_typed_key != p.key) {
				nk_context_fail(&g_nk_context_census.second_typed_key);
				return true;
			}
			if (g_nk_context_active_key && g_nk_context_active_key != p.key) {
				nk_context_fail(&g_nk_context_census.second_typed_key);
				return true;
			}
			int slot = nk_context_receipt_find(p.key);
			if (slot < 0) {
				slot = nk_context_receipt_allocate();
				if (slot < 0) {
					nk_context_fail(&g_nk_context_census.capacity);
					return true;
				}
			}
			NkContextReceipt &receipt = g_nk_context_receipts[slot];
			receipt.valid = true;
			receipt.key = p.key;
			receipt.value = p.value;
			receipt.version++;
			if (receipt.version == 0) ++receipt.version;
			receipt.incarnation = g_nk_context_incarnation;
			receipt.snapshot = context_bank_snapshot();
			const int opening=rac_child_find(3,(uint8_t)ei,p.key);
			if (opening>=0) {
				RacChildLineage &l=g_rac_child[opening];
				if (p.value!=l.old_value || l.parent_key!=0) {
					rac_child_reject((unsigned)opening);
				} else {
					l.nk_engine=(uint8_t)ei; l.parent_key=p.key;
					l.parent_version=receipt.version;
					l.incarnation=receipt.incarnation;
					/* The exact post-KCall typed save is the first commit shared
					 * by P and scoped K; rebasing only here prevents a stale direct
					 * receipt from acquiring authority by proximity alone. */
					l.child_snapshot=context_bank_snapshot();
					l.step=4;
					rac_chronology_record(0x00f12b70u,(uint8_t)ei,p.key,4,opening);
				}
			}
			++g_nk_context_census.typed_save;
			}
		} else {
			/* An outgoing native/unknown context supplies raw CB/value evidence
			 * only. In particular it cannot replace an older typed receipt for
			 * the same CB key with Unknown authority. */
			++g_nk_context_census.untyped_save;
			nk_context_receipts_revoke_key(p.key);
		}
		g_nk_context_active_key = 0;
		context_authority_suspend();
	} else {
		if (p.scoped_child) {
			RacChildLineage &l=g_rac_child[p.scoped_slot];
			bool exact=true;
			if (!l.active || l.step!=4 || l.child_key!=p.key) {
				++g_rac_child_census.state_mismatch; exact=false;
			}
			if (l.old_value!=p.value) {
				++g_rac_child_census.value_mismatch; exact=false;
			}
			if (l.incarnation!=g_nk_context_incarnation) {
				++g_rac_child_census.incarnation_mismatch; exact=false;
			}
			if (l.child_snapshot.boundary_depth!=g_state.depth())
				++g_rac_child_census.snapshot_depth;
			if (l.child_snapshot.boundary_generation!=g_state.generation())
				++g_rac_child_census.snapshot_generation;
			if (l.child_snapshot.boundary_top!=g_state.top().id)
				++g_rac_child_census.snapshot_top;
			if (!exact || !context_authority_restore(l.child_snapshot) ||
			    !p.boundary_staged || !context_boundary_commit(p.boundary_txn,
			      &g_nk_context_census.boundary_commit,
			      &g_nk_context_census.boundary_reject)) {
				++g_rac_child_census.rejected; l.active=false;
				nk_context_fail(&g_nk_context_census.boundary_mismatch); return true;
			}
			/* K is usable only by this bounded RAC transaction.  It never
			 * becomes the canonical NK owner seen by exception admission. */
			/* PreserveFrame commit is the authenticated K-restore generation
			 * change. Keep the typed bank/owner snapshot and rebase only this
			 * boundary scalar to the just-committed receipt. */
			l.child_snapshot.boundary_generation=g_state.generation();
			g_nk_context_active_key=0; g_rac_scoped_active=p.scoped_slot; l.step=5;
			rac_chronology_record(0x00f12c44u,(uint8_t)ei,p.key,5,p.scoped_slot);
			++g_rac_child_census.child_restore;
			++g_nk_context_census.typed_restore;
		} else {
		const int slot = nk_context_receipt_find(p.key);
		if (slot < 0) {
			++g_nk_context_census.missing;
			++g_nk_context_census.suspended_restore;
			context_authority_suspend();
		} else if (g_nk_context_receipts[slot].version != p.version ||
		           g_nk_context_receipts[slot].incarnation != p.incarnation ||
		           p.incarnation != g_nk_context_incarnation) {
			nk_context_fail(&g_nk_context_census.version_mismatch);
			return true;
		} else if (g_nk_context_receipts[slot].value != p.value) {
			++g_nk_context_census.value_changed;
			nk_context_fail(&g_nk_context_census.wrong_value);
			return true;
		} else {
			++g_nk_context_census.value_matched;
			g_nk_context_active_key = p.key;
			if (!context_authority_restore(g_nk_context_receipts[slot].snapshot)) {
				++g_nk_context_census.boundary_mismatch;
				nk_context_fail(&g_nk_context_census.version_mismatch);
				return true;
			}
			if (!p.boundary_staged ||
			    !context_boundary_commit(p.boundary_txn,
				&g_nk_context_census.boundary_commit,
				&g_nk_context_census.boundary_reject)) {
				nk_context_fail(&g_nk_context_census.boundary_mismatch);
				return true;
			}
			g_nk_context_receipts[slot].snapshot = context_bank_snapshot();
			const int child=rac_child_find(6,(uint8_t)ei,p.key);
			if (child>=0) {
				RacChildLineage &l=g_rac_child[child];
				if (l.parent_version!=p.version ||
				    l.incarnation!=g_nk_context_incarnation ||
				    l.direct_slot>=g_context_receipt_count ||
				    !g_context_receipts[l.direct_slot].valid ||
				    g_context_receipts[l.direct_slot].version!=l.direct_version ||
				    g_context_receipts[l.direct_slot].snapshot.boundary_depth!=g_state.depth() ||
				    g_context_receipts[l.direct_slot].snapshot.boundary_top!=g_state.top().id) {
					++g_rac_child_census.rejected; l.active=false;
				} else {
					ContextReceipt &d=g_context_receipts[l.direct_slot];
					d.saved_r1=l.new_value;
					d.snapshot.boundary_generation=g_state.generation();
					l.step=7; ++g_rac_child_census.parent_restore;
					rac_chronology_record(0x00f12c44u,(uint8_t)ei,p.key,7,child);
				}
			}
			++g_nk_context_census.typed_restore;
		}
		}
		g_nk_evidence_key = p.key;
		++g_nk_evidence_version;
		if (g_nk_evidence_version == 0) ++g_nk_evidence_version;
		++g_nk_context_census.evidence_restore;
	}
	++g_nk_context_census.completed[kind - 1];
	++g_nk_context_census.engine[kind - 1][p.engine][ei];
	p = NkContextPending();
	return true;
}

ContextBankSnapshot context_bank_snapshot()
{
	ContextBankSnapshot out = {};
	for (unsigned i = 0; i < 4; ++i) out.ref[i] = g_current_bank.ref[i];
	out.owner = g_current_bank.owner;
	out.generation = g_current_bank.generation;
	out.current = g_current_bank.current;
	out.boundary_depth = g_state.depth();
	out.boundary_generation = g_state.generation();
	out.boundary_top = g_state.top().id;
	return out;
}

void context_authority_suspend()
{
	/* RunAlternateContext has completed its outgoing CB store and is about to
	 * select another execution owner. Numeric correlations cannot cross it, but
	 * this is not contradictory evidence: preserve committed exception records
	 * and keyed typed snapshots so an authenticated return can rejoin them. */
	stack_cursor_correlations_cancel(TARGET_CENSORED_ROTATION);
	current_bank_invalidate();
	if (g_stack_epoch.state != STACK_EPOCH_SUSPENDED) {
		++g_stack_epoch.serial;
		if (g_stack_epoch.serial == 0) ++g_stack_epoch.serial;
		++g_stack_epoch.suspensions;
	}
	g_stack_epoch.state = STACK_EPOCH_SUSPENDED;
	authority_first_record(AUTH_FIRST_SUSPEND, g_authority_current_pc,
		g_authority_current_opcode, g_authority_current_engine);
}

bool context_authority_restore(const ContextBankSnapshot &in)
{
	if (g_state.depth() != in.boundary_depth ||
	    g_state.generation() != in.boundary_generation ||
	    g_state.top().id != in.boundary_top)
		return false;
	/* A ContextBlock restore changes the complete execution owner. Numeric
	 * cursor receipts from the outgoing context must not cross that boundary.
	 * Committed exception records remain available, but an earlier global loss
	 * has already zeroed their authority generation and this restore cannot
	 * revive it merely because owner/generation scalars happen to match. */
	stack_cursor_correlations_cancel(TARGET_CENSORED_ROTATION);
	if (g_stack_epoch.state == STACK_EPOCH_VALID)
		++g_stack_epoch.rotations;
	else
		++g_stack_epoch.opens;
	++g_stack_epoch.serial;
	if (g_stack_epoch.serial == 0) ++g_stack_epoch.serial;
	g_stack_epoch.state = STACK_EPOCH_VALID;
	for (unsigned i = 0; i < 4; ++i) g_current_bank.ref[i] = in.ref[i];
	g_current_bank.owner = in.owner;
	g_current_bank.generation = in.generation;
	g_current_bank.current = in.current;
	authority_first_record(AUTH_FIRST_RESTORE, g_authority_current_pc,
		g_authority_current_opcode, g_authority_current_engine);
	return true;
}

int context_receipt_find(uint32_t key)
{
	for (unsigned i = 0; i < g_context_receipt_count; ++i)
		if (g_context_receipts[i].valid && g_context_receipts[i].key == key)
			return (int)i;
	return -1;
}

int context_receipt_allocate()
{
	for (unsigned i = 0; i < g_context_receipt_count; ++i)
		if (!g_context_receipts[i].valid) return (int)i;
	if (g_context_receipt_count == kContextReceiptCapacity) return -1;
	return (int)g_context_receipt_count++;
}

void context_restore_fail(uint64_t *counter)
{
	++*counter;
	if (g_context_restore.active)
		rac_child_abort_direct(g_context_restore.engine, g_context_restore.key);
	context_boundary_abort(g_context_restore.boundary_staged,
		g_context_restore.boundary_txn, &g_context_census.boundary_reject);
	g_context_restore = ContextPending();
	/* e1a0 has already replaced architectural r1.  Without a matching typed
	 * receipt the previous live-bank claim is no longer about this context.
	 * This is whole-context authority loss, not merely a cursor change: cancel
	 * every dependent correlation and retire retained exception authority. */
	context_receipts_poison();
	stack_epoch_invalidate();
}

void context_save_fail(uint64_t *counter)
{
	++*counter;
	if (g_context_save.active)
		rac_child_abort_direct(g_context_save.engine, g_context_save.key);
	context_boundary_abort(g_context_save.boundary_staged,
		g_context_save.boundary_txn, &g_context_census.boundary_reject);
	g_context_save = ContextPending();
	context_receipts_poison();
	stack_epoch_invalidate();
}

bool context_receipt_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	const int ei = ordinary_engine_index(engine);
	const bool family = pc == 0x6806e190u || pc == 0x6806e194u ||
		pc == 0x6806e1a0u || pc == 0x6806e1a4u;
	if (family) authority_first_record(AUTH_FIRST_DIRECT, pc, opcode, engine);

	if (g_context_save.active) {
		if (pc == 0x6806e190u && opcode == 0x9023010cu &&
		    ei == g_context_save.engine && a == g_context_save.key &&
		    b == g_context_save.saved_r1) {
			++g_context_census.retries;
			return true;
		}
		if (pc == 0x6806e190u) {
			context_save_fail(&g_context_census.overlap);
			return true;
		}
		if (pc != 0x6806e194u) {
			context_save_fail(&g_context_census.wrong_order);
			return true;
		} else if (opcode != 0x98030000u) {
			context_save_fail(&g_context_census.wrong_opcode);
			return true;
		} else if (ei != g_context_save.engine) {
			context_save_fail(&g_context_census.engine_mismatch);
			return true;
		} else if (a != g_context_save.key) {
			context_save_fail(&g_context_census.wrong_value);
			return true;
		} else {
			if (!g_context_save.typed) {
				direct_context_receipts_revoke_key(g_context_save.key);
				++g_context_census.save_completed;
				++g_context_census.engine[0][ei];
				g_context_save = ContextPending();
				context_authority_suspend();
				return true;
			}
			if (!g_context_save.boundary_staged ||
			    !context_boundary_commit(g_context_save.boundary_txn,
				&g_context_census.boundary_commit,
				&g_context_census.boundary_reject)) {
				context_save_fail(&g_context_census.version_mismatch);
				return true;
			}
			/* The receipt must name the committed preserve generation. Keeping
			 * the pre-store image would make the matching restore look stale. */
			g_context_save.snapshot = context_bank_snapshot();
			int slot = context_receipt_find(g_context_save.key);
			if (slot < 0) {
				slot = context_receipt_allocate();
				if (slot < 0) {
					++g_context_census.capacity;
					g_context_save = ContextPending();
					context_receipts_poison();
					stack_epoch_invalidate();
					return true;
				}
			} else {
				++g_context_census.superseded;
			}
			ContextReceipt &receipt = g_context_receipts[slot];
			receipt.valid = true;
			receipt.key = g_context_save.key;
			receipt.saved_r1 = g_context_save.saved_r1;
			receipt.version = g_context_save.version;
			receipt.incarnation = g_context_save.incarnation;
			receipt.snapshot = g_context_save.snapshot;
			rac_child_direct_saved((uint8_t)ei, (unsigned)slot);
			++g_context_census.save_completed;
			++g_context_census.engine[0][ei];
			g_context_save = ContextPending();
			return true;
		}
	}
	if (g_context_restore.active) {
		if (pc == 0x6806e1a0u && opcode == 0x8023010cu &&
		    ei == g_context_restore.engine && a == g_context_restore.key) {
			++g_context_census.retries;
			return true;
		}
		if (pc == 0x6806e1a0u || pc == 0x6806e190u) {
			context_restore_fail(&g_context_census.overlap);
			return true;
		}
		if (pc != 0x6806e1a4u) {
			context_restore_fail(&g_context_census.wrong_order);
		} else if (opcode != 0x807f0710u) {
			context_restore_fail(&g_context_census.wrong_opcode);
			return true;
		} else if (ei != g_context_restore.engine) {
			context_restore_fail(&g_context_census.engine_mismatch);
			return true;
		} else if (b != g_context_restore.key) {
			context_restore_fail(&g_context_census.wrong_value);
			return true;
		} else {
			if (!g_context_restore.typed) {
				direct_context_receipts_revoke_key(g_context_restore.key);
				++g_context_census.restore_completed;
				++g_context_census.engine[1][ei];
				g_context_restore = ContextPending();
				context_authority_suspend();
				return true;
			}
			const int slot = context_receipt_find(g_context_restore.key);
			if (slot < 0 || g_context_receipts[slot].version !=
			    g_context_restore.version ||
			    g_context_receipts[slot].incarnation !=
			    g_context_restore.incarnation ||
			    g_context_restore.incarnation != g_nk_context_incarnation) {
				context_restore_fail(&g_context_census.version_mismatch);
				return true;
			}
			/* e1a0's key is a DR storage handle, not the RunAlternateContext CB
			 * identity. It may restore only while the one typed RAC context is active;
			 * comparing these unlike raw namespaces caused the first RAC save to be
			 * rejected as a fictitious second context. */
			RacChildLineage *one_way=0;
			if (g_context_restore.rac_one_way) {
				if (a==g_context_restore.saved_r1) ++g_rac_rfi_census.loaded_equal;
				else ++g_rac_rfi_census.loaded_different;
				if (!g_rac_rfi_census.first_loaded_r1) {
					g_rac_rfi_census.first_direct_r1=
						g_context_restore.direct_saved_r1;
					g_rac_rfi_census.first_loaded_r1=a;
				}
				const unsigned child=g_context_restore.rac_child_slot;
				uint32_t reason=0;
				if (child>=kRacChildCapacity) reason|=1u;
				RacChildLineage *candidate=child<kRacChildCapacity?
					&g_rac_child[child]:0;
				if (!candidate || g_rac_scoped_active!=(int)child ||
				    !candidate->active || candidate->step!=5 ||
				    candidate->rfi_disposition!=1) reason|=2u;
				if (candidate && candidate->engine!=(uint8_t)ei) reason|=4u;
				if (candidate && candidate->child_key!=g_context_restore.key) reason|=8u;
				if (candidate && candidate->direct_version!=g_context_restore.version) reason|=16u;
				if (candidate && candidate->incarnation!=g_context_restore.incarnation) reason|=32u;
				if (candidate && candidate->child_snapshot.boundary_depth!=
				    g_context_restore.snapshot.boundary_depth) reason|=64u;
				if (candidate && candidate->child_snapshot.boundary_generation!=
				    g_context_restore.snapshot.boundary_generation) reason|=128u;
				if (candidate && candidate->child_snapshot.boundary_top!=
				    g_context_restore.snapshot.boundary_top) reason|=256u;
				if (a!=g_context_restore.saved_r1) reason|=512u;
				if (reason) {
					if (!g_rac_one_way_first_failure.valid) {
						RacOneWayFirstFailure &f=g_rac_one_way_first_failure;
						f.valid=true; f.reason=reason; f.slot=(uint16_t)child;
						f.key=g_context_restore.key;
						f.expected_r1=g_context_restore.saved_r1; f.observed_r1=a;
						f.direct_version=g_context_restore.version;
						f.child_version=candidate?candidate->direct_version:0;
						f.incarnation=g_context_restore.incarnation;
						f.snapshot_depth=g_context_restore.snapshot.boundary_depth;
						f.current_depth=g_state.depth();
						f.snapshot_generation=g_context_restore.snapshot.boundary_generation;
						f.current_generation=g_state.generation();
						f.snapshot_top=g_context_restore.snapshot.boundary_top;
						f.current_top=g_state.top().id;
						f.rfi_target=g_rac_rfi_census.first_target;
						f.rfi_lr=g_rac_rfi_census.first_lr;
						f.rfi_r1=g_context_restore.rac_rfi_r1;
					}
					context_restore_fail(&g_context_census.version_mismatch);
					return true;
				}
				one_way=candidate;
			}
			if (!one_way && g_nk_context_typed_key &&
			    g_nk_context_active_key != g_nk_context_typed_key) {
				/* The direct key is only a DR storage handle.  While its RAC
				 * ContextBlock is not active, reject and forget this handle locally;
				 * it cannot revoke the independently authenticated RAC receipt. */
				++g_context_census.context_mismatch;
				rac_capture_first_context_mismatch((uint8_t)ei);
				direct_context_receipts_revoke_key(g_context_restore.key);
				context_boundary_abort(g_context_restore.boundary_staged,
					g_context_restore.boundary_txn,
					&g_context_census.boundary_reject);
				g_context_restore = ContextPending();
				context_authority_suspend();
				return true;
			}
			const int final_child=rac_child_find(7,(uint8_t)ei,
				g_context_restore.key);
			if (final_child>=0 && a != g_context_restore.saved_r1) {
				context_restore_fail(&g_context_census.wrong_value);
				return true;
			}
			if (!context_authority_restore(g_context_restore.snapshot)) {
				context_restore_fail(&g_context_census.version_mismatch);
				return true;
			}
			if (!g_context_restore.boundary_staged ||
			    !context_boundary_commit(g_context_restore.boundary_txn,
				&g_context_census.boundary_commit,
				&g_context_census.boundary_reject)) {
				context_restore_fail(&g_context_census.version_mismatch);
				return true;
			}
			/* A reusable ContextBlock now names the new preserve generation. */
			g_context_receipts[slot].snapshot = context_bank_snapshot();
			/* Notify evidence from the successful authoritative commit itself.
			 * Reading g_context_restore in the adjacent hook is order-dependent:
			 * production may deliver that hook after this pending record is clear. */
			mixed_context_evidence_restore_committed((uint8_t)ei,
				g_context_restore.key, g_context_restore.version);
			if (one_way) {
				one_way->active=false;
				g_rac_scoped_active=-1;
				g_nk_context_active_key=0;
				++g_rac_child_census.one_way;
			}
			const int child=final_child;
			if (child>=0) {
				RacChildLineage &l=g_rac_child[child];
				if (l.direct_version==g_context_restore.version &&
				    l.new_value==g_context_restore.saved_r1) {
					l.active=false; ++g_rac_child_census.consumed;
				} else { l.active=false; ++g_rac_child_census.rejected; }
			}
			++g_context_census.restore_completed;
			++g_context_census.engine[1][ei];
			g_context_restore = ContextPending();
			return true;
		}
	}
	if (!family) return false;
	if (ei < 0) {
		++g_context_census.engine_mismatch;
		if (pc == 0x6806e190u || pc == 0x6806e194u ||
		    pc == 0x6806e1a0u || pc == 0x6806e1a4u) {
			context_receipts_poison();
			stack_epoch_invalidate();
		}
		return true;
	}
	if ((pc == 0x6806e190u && opcode != 0x9023010cu) ||
	    (pc == 0x6806e194u && opcode != 0x98030000u) ||
	    (pc == 0x6806e1a0u && opcode != 0x8023010cu) ||
	    (pc == 0x6806e1a4u && opcode != 0x807f0710u)) {
		++g_context_census.wrong_opcode;
		if (family) {
			context_receipts_poison();
			stack_epoch_invalidate();
		}
		return true;
	}
	const int rac_one_way_slot = pc == 0x6806e1a0u ?
		rac_rfi_join_e1a0((uint8_t)ei,a,b) : -1;
	if (pc == 0x6806e190u) {
		if (g_context_restore.active) {
			++g_context_census.overlap;
			return true;
		}
		if (g_stack_epoch.state != STACK_EPOCH_VALID ||
		    g_current_bank.current == DR_BANK_UNKNOWN ||
		    !g_current_bank.ref[g_current_bank.current].is_known() ||
		    !g_current_bank.owner.valid() || g_current_bank.generation == 0) {
			++g_context_census.missing;
			direct_context_receipts_revoke_key(b);
			g_context_save.active = true;
			g_context_save.typed = false;
			g_context_save.engine = (uint8_t)ei;
			g_context_save.saved_r1 = b;
			g_context_save.key = a;
			++g_context_census.save_started;
			return true;
		}
		g_context_save.active = true;
		g_context_save.typed = true;
		g_context_save.engine = (uint8_t)ei;
		g_context_save.saved_r1 = b;
		g_context_save.key = a;
		g_context_save.version = ++g_context_version;
		if (g_context_version == 0) g_context_save.version = ++g_context_version;
		g_context_save.snapshot = context_bank_snapshot();
		g_context_save.incarnation = g_nk_context_incarnation;
		if (!context_boundary_stage(false, &g_context_save.boundary_txn,
		    &g_context_census.boundary_stage, &g_context_census.boundary_reject)) {
			g_context_save = ContextPending();
			context_receipts_poison();
			stack_epoch_invalidate();
			return true;
		}
		g_context_save.boundary_staged = true;
		++g_context_census.save_started;
		return true;
	}
	if (pc == 0x6806e1a0u) {
		const int slot = context_receipt_find(a);
		++g_context_census.restore_started;
		if (slot < 0) {
			++g_context_census.missing;
			g_context_restore.active = true;
			g_context_restore.typed = false;
			g_context_restore.engine = (uint8_t)ei;
			g_context_restore.key = a;
			return true;
		}
		const ContextReceipt &receipt = g_context_receipts[slot];
		g_context_restore.active = true;
		g_context_restore.typed = true;
		g_context_restore.engine = (uint8_t)ei;
		g_context_restore.key = receipt.key;
		g_context_restore.saved_r1 = receipt.saved_r1;
		g_context_restore.direct_saved_r1 = receipt.saved_r1;
		g_context_restore.version = receipt.version;
		g_context_restore.incarnation = receipt.incarnation;
		g_context_restore.snapshot = receipt.snapshot;
		if (rac_one_way_slot>=0) {
			const ContextBankSnapshot &scoped=
				g_rac_child[rac_one_way_slot].child_snapshot;
			if (g_context_restore.snapshot.boundary_depth!=scoped.boundary_depth ||
			    g_context_restore.snapshot.boundary_top!=scoped.boundary_top) {
				context_restore_fail(&g_context_census.version_mismatch);
				return true;
			}
			/* The authenticated NK K-restore is the sole allowed rebase: retain
			 * the direct receipt's typed banks/owner, but advance its boundary
			 * generation to the exact scoped post-restore snapshot. */
			g_context_restore.snapshot.boundary_generation=
				scoped.boundary_generation;
			/* The scheduler's exact load/store/successor compound owns the value
			 * restored by e1a4.  RFI authenticates the route, not this numeric r1. */
			g_context_restore.saved_r1=
				g_rac_child[rac_one_way_slot].scheduler_saved_r1;
			g_context_restore.rac_one_way=true;
			g_context_restore.rac_child_slot=(uint16_t)rac_one_way_slot;
			g_context_restore.rac_rfi_r1=g_rac_last_join_r1;
		}
		if (!context_boundary_stage(true, &g_context_restore.boundary_txn,
		    &g_context_census.boundary_stage, &g_context_census.boundary_reject)) {
			g_context_restore = ContextPending();
			context_receipts_poison();
			stack_epoch_invalidate();
			return true;
		}
		g_context_restore.boundary_staged = true;
		return true;
	}
	/* A successor without its exact predecessor cannot authenticate anything. */
	++g_context_census.wrong_order;
	if (pc == 0x6806e194u || pc == 0x6806e1a4u) {
		context_receipts_poison();
		stack_epoch_invalidate();
	}
	return true;
}

DrStackBank stack_bank_from_selector(uint8_t selector)
{
	if (selector == 0x48u) return DR_BANK_USP;
	if (selector == 0x4cu) return DR_BANK_ISP;
	if (selector == 0x50u) return DR_BANK_MSP;
	return DR_BANK_UNKNOWN;
}

bool current_bank_arm(DrStackBank source)
{
	if (g_bank_transfer.active || source == DR_BANK_UNKNOWN ||
	    g_stack_epoch.state != STACK_EPOCH_VALID ||
	    g_current_bank.current != source) {
		++g_current_bank.mismatch;
		stack_epoch_invalidate();
		return false;
	}
	g_bank_transfer.active = true;
	g_bank_transfer.source = source;
	g_bank_transfer.ref = g_current_bank.ref[source];
	g_bank_transfer.generation = g_current_bank.generation;
	g_bank_transfer.epoch = g_stack_epoch.serial;
	return true;
}

bool current_bank_transfer(DrStackBank old_bank, DrStackBank new_bank)
{
	if (old_bank == DR_BANK_UNKNOWN || new_bank == DR_BANK_UNKNOWN) {
		++g_current_bank.unclassified;
		stack_epoch_invalidate();
		return false;
	}
	/* The completed grammar selects architectural bank identities. Numeric r1
	 * and the loaded saved-SP operand are deliberately absent: neither can mint
	 * or upgrade a StackRef. A ledger/old-SR disagreement is stale provenance. */
	if (!g_bank_transfer.active || g_bank_transfer.source != old_bank ||
	    g_stack_epoch.state != STACK_EPOCH_VALID ||
	    g_stack_epoch.serial != g_bank_transfer.epoch ||
	    g_current_bank.generation != g_bank_transfer.generation ||
	    g_current_bank.current != old_bank) {
		++g_current_bank.mismatch;
		stack_epoch_invalidate();
		return false;
	}
	const bool old_known = g_current_bank.ref[old_bank].is_known();
	/* Saving the current bank transfers its already typed reference back to the
	 * architecturally selected slot. This is intentionally a typed copy, even
	 * though it is normally self-assignment; it documents that the store value
	 * is not consulted for authority. */
	g_current_bank.ref[old_bank] = g_bank_transfer.ref;
	const bool new_known = g_current_bank.ref[new_bank].is_known();
	if (old_known && new_known) ++g_current_bank.known_to_known;
	else if (old_known) ++g_current_bank.known_to_unknown;
	else if (new_known) ++g_current_bank.unknown_to_known;
	else ++g_current_bank.unknown_to_unknown;
	g_current_bank.current = new_bank;
	g_bank_transfer.active = false;
	++g_current_bank.transfers;
	return true;
}

FrameClaim exception_boundary_claim()
{
	FrameClaim claim;
	if (g_current_bank.current == DR_BANK_UNKNOWN ||
	    !g_current_bank.ref[g_current_bank.current].is_known() ||
	    !g_current_bank.owner.valid() || g_current_bank.generation == 0 ||
	    g_boundary_frame_serial == 0)
		return claim;
	const ProducerId target = ProducerId::from_producer(PRODUCER_EXCEPTION_TARGET);
	const ProducerId ret = ProducerId::from_producer(PRODUCER_EXCEPTION_RETURN);
	claim.id = FrameId::from_producer(0x68110000u + g_boundary_frame_serial++);
	claim.owner = g_current_bank.owner;
	claim.producer_generation = g_current_bank.generation;
	claim.current_stream = StreamRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.parent_stream = g_state.top().current_stream;
	claim.target = TargetRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.return_ref = ReturnRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, ret, claim.owner, claim.producer_generation);
	claim.stack = g_current_bank.ref[g_current_bank.current];
	return claim;
}

void exception_boundary_abort(bool epoch_loss)
{
	if (!g_exception_pending.active) return;
	if (!boundary_ok(g_state.abort_pending(g_exception_pending.txn)))
		++g_exception_census.commit_failed;
	if (epoch_loss) ++g_exception_census.epoch_loss;
	g_exception_pending = ExceptionBoundaryPending();
}

bool exception_authority_live(const ExceptionBoundaryPending &p)
{
	return g_stack_epoch.state == STACK_EPOCH_VALID &&
		g_stack_epoch.serial == p.epoch && g_state.initialized() &&
		g_state.depth() == p.boundary_depth &&
		g_state.generation() == p.boundary_generation &&
		g_state.top().id == p.boundary_top &&
		g_current_bank.current == (DrStackBank)p.authority_bank &&
		g_current_bank.owner == p.authority_owner &&
		g_current_bank.generation == p.authority_generation &&
		g_current_bank.ref[p.authority_bank].same_claim(p.stack) &&
		g_nk_context_incarnation == p.context_incarnation &&
		g_nk_context_active_key == p.context_key &&
		(p.banked || !g_nk_context_typed_key ||
		 g_nk_context_active_key == g_nk_context_typed_key);
}

bool exception_boundary_stage(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	if (g_exception_pending.active) {
		if (g_exception_pending.engine == (uint8_t)engine &&
		    g_exception_pending.last_pc == pc &&
		    g_exception_pending.last_opcode == opcode &&
		    g_exception_pending.last_a == a &&
		    g_exception_pending.last_b == b &&
		    g_exception_pending.last_c == c) {
			if (!exception_authority_live(g_exception_pending)) {
				++g_exception_census.epoch_loss;
				exception_boundary_abort(false);
				stack_epoch_invalidate();
				return false;
			}
			++g_exception_census.retries;
			return true;
		}
		++g_exception_census.overlap;
		exception_boundary_abort(false);
		stack_epoch_invalidate();
		return false;
	}
	const bool banked = g_exception_bank_receipt;
	g_exception_bank_receipt = false;
	/* Retention metadata is a bounded correlation resource. Refuse to stage a
	 * frame when it is full, but do not revoke the independently authenticated
	 * current-bank reference. */
	if (g_exception_census.count == kExceptionEpochCapacity) {
		++g_exception_census.overflow;
		return false;
	}
	if (g_stack_epoch.state != STACK_EPOCH_VALID || !g_state.initialized() ||
	    g_current_bank.current == DR_BANK_UNKNOWN ||
	    !g_current_bank.ref[g_current_bank.current].is_known() ||
	    !g_current_bank.owner.valid() || g_current_bank.generation == 0 ||
	    (!banked && g_nk_context_typed_key &&
	     g_nk_context_active_key != g_nk_context_typed_key)) {
		if (!banked) ++g_exception_census.unbanked;
		++g_exception_census.unknown_bank;
		stack_epoch_invalidate();
		return false;
	}
	const FrameClaim claim = exception_boundary_claim();
	TxnId txn;
	BoundaryStatus s = g_state.stage_exception(claim, &txn);
	if (!boundary_ok(s)) {
		++g_exception_census.stage_failed;
		stack_epoch_invalidate();
		return false;
	}
	if (!boundary_ok(g_state.validate(txn))) {
		++g_exception_census.validate_failed;
		g_state.abort_pending(txn);
		stack_epoch_invalidate();
		return false;
	}
	g_exception_pending.active = true;
	g_exception_pending.banked = banked;
	g_exception_pending.txn = txn;
	g_exception_pending.frame = claim.id;
	g_exception_pending.return_ref = claim.return_ref;
	g_exception_pending.stack = claim.stack;
	g_exception_pending.authority_owner = claim.owner;
	g_exception_pending.authority_generation = claim.producer_generation;
	g_exception_pending.authority_bank = (uint8_t)g_current_bank.current;
	g_exception_pending.epoch = g_stack_epoch.serial;
	g_exception_pending.context_key = g_nk_context_active_key;
	g_exception_pending.context_incarnation = g_nk_context_incarnation;
	g_exception_pending.boundary_depth = g_state.depth();
	g_exception_pending.boundary_generation = g_state.generation();
	g_exception_pending.boundary_top = g_state.top().id;
	g_exception_pending.engine = (uint8_t)engine;
	g_exception_pending.step = 0;
	g_exception_pending.pre_r1 = b;
	g_exception_pending.last_pc = pc;
	g_exception_pending.last_opcode = opcode;
	g_exception_pending.last_a = a;
	g_exception_pending.last_b = b;
	g_exception_pending.last_c = c;
	++g_exception_census.staged;
	if (banked) ++g_exception_census.banked;
	else ++g_exception_census.inherited;
	return true;
}

bool exception_entry_site(uint32_t pc)
{
	return pc == 0x6806d7d0u || pc == 0x6806d7d4u ||
		pc == 0x6806d7d8u || pc == 0x6806d7dcu ||
		pc == 0x6806d7e0u || pc == 0x6806d7e4u;
}

void exception_entry_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	if (!g_exception_pending.active) return;
	ExceptionBoundaryPending &p = g_exception_pending;
	if (!exception_authority_live(p)) {
		++g_exception_census.epoch_loss;
		exception_boundary_abort(false);
		stack_epoch_invalidate();
		return;
	}
	if (pc == p.last_pc && opcode == p.last_opcode &&
	    (uint8_t)engine == p.engine) {
		if (a == p.last_a && b == p.last_b && c == p.last_c) {
			++g_exception_census.retries;
			return;
		}
		++g_exception_census.wrong_value;
		exception_boundary_abort(false);
		stack_epoch_invalidate();
		return;
	}
	static const uint32_t pcs[] = { 0x6806d7d0u,0x6806d7d4u,0x6806d7d8u,
		0x6806d7dcu,0x6806d7e0u,0x6806d7e4u };
	static const uint32_t ops[] = { 0x93010002u,0x54c7053au,0x7f1c382eu,
		0xb0c10006u,0xab780000u,0x7f001120u };
	if ((uint8_t)engine != p.engine) ++g_exception_census.engine_mismatch;
	else if (pc != pcs[p.step]) ++g_exception_census.wrong_order;
	else if (opcode != ops[p.step]) ++g_exception_census.wrong_opcode;
	else if ((p.step == 0 && b != p.pre_r1 - 8u) ||
	         (p.step == 3 && b != p.frame_r1) ||
	         (p.step == 5 && a != p.handler_pc))
		++g_exception_census.wrong_value;
	else {
		if (p.step == 0) { p.frame_r1 = b; p.saved_pc = a; }
		if (p.step == 4) p.handler_pc = a;
		p.last_pc = pc; p.last_opcode = opcode;
		p.last_a = a; p.last_b = b; p.last_c = c;
		if (++p.step != sizeof(pcs) / sizeof(pcs[0])) return;
		if (!boundary_ok(g_state.mark_operated(p.txn))) {
			++g_exception_census.mark_failed;
			exception_boundary_abort(false);
			stack_epoch_invalidate();
			return;
		}
		BoundaryReceipt receipt;
		if (!boundary_ok(g_state.commit(p.txn, &receipt))) {
			++g_exception_census.commit_failed;
			exception_boundary_abort(false);
			stack_epoch_invalidate();
			return;
		}
		ExceptionEpochEntry &entry =
			g_exception_census.entries[g_exception_census.count++];
		entry.frame = p.frame; entry.return_ref = p.return_ref;
		entry.authority_stack = p.stack;
		entry.frame_r1 = p.frame_r1;
		entry.saved_pc = p.saved_pc; entry.handler_pc = p.handler_pc;
		entry.epoch = p.epoch;
		entry.authority_generation = p.authority_generation;
		entry.authority_owner = p.authority_owner;
		entry.authority_bank = p.authority_bank;
		entry.context_key = p.context_key;
		entry.context_incarnation = p.context_incarnation;
		const int ei = ordinary_engine_index(p.engine);
		const int ci = ordinary_engine_index(engine);
		if (ei >= 0 && ci >= 0) ++g_exception_census.engine[ei][ci];
		++g_exception_census.committed;
		g_exception_pending = ExceptionBoundaryPending();
		return;
	}
	exception_boundary_abort(false);
	stack_epoch_invalidate();
}

void exception_shadow_abort()
{
	g_exception_lifetime.pending = ExceptionShadowPending();
}

void exception_shadow_stage(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c, bool banked)
{
	ExceptionShadowPending &p = g_exception_lifetime.pending;
	if (p.active) {
		if (p.engine == (uint8_t)engine && p.last_pc == pc &&
		    p.last_opcode == opcode && p.last_a == a && p.last_b == b &&
		    p.last_c == c) { ++g_exception_lifetime.retries; return; }
		++g_exception_lifetime.pending_overlap;
		exception_shadow_abort();
		return;
	}
	const bool typed = g_stack_epoch.state == STACK_EPOCH_VALID &&
		g_state.initialized() && g_current_bank.current != DR_BANK_UNKNOWN &&
		g_current_bank.ref[g_current_bank.current].is_known() &&
		g_current_bank.owner.valid() && g_current_bank.generation != 0 &&
		(banked || !g_nk_context_typed_key ||
		 g_nk_context_active_key == g_nk_context_typed_key);
	if (!typed) return;
	p.active = true; p.engine = (uint8_t)engine; p.pre_r1 = b;
	p.context_key = g_nk_evidence_key;
	p.context_incarnation = g_nk_evidence_incarnation;
	p.authority_stack = g_current_bank.ref[g_current_bank.current];
	p.authority_owner = g_current_bank.owner;
	p.authority_generation = g_current_bank.generation;
	p.authority_bank = (uint8_t)g_current_bank.current;
	p.last_pc = pc; p.last_opcode = opcode; p.last_a = a; p.last_b = b;
	p.last_c = c;
}

void exception_shadow_entry_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	ExceptionShadowPending &p = g_exception_lifetime.pending;
	if (!p.active) return;
	if (p.engine == (uint8_t)engine && p.last_pc == pc &&
	    p.last_opcode == opcode && p.last_a == a && p.last_b == b &&
	    p.last_c == c) { ++g_exception_lifetime.retries; return; }
	static const uint32_t pcs[] = { 0x6806d7d0u,0x6806d7d4u,0x6806d7d8u,
		0x6806d7dcu,0x6806d7e0u,0x6806d7e4u };
	static const uint32_t ops[] = { 0x93010002u,0x54c7053au,0x7f1c382eu,
		0xb0c10006u,0xab780000u,0x7f001120u };
	if ((uint8_t)engine != p.engine) ++g_exception_lifetime.engine_mismatch;
	else if (pc != pcs[p.step]) ++g_exception_lifetime.wrong_order;
	else if (opcode != ops[p.step]) ++g_exception_lifetime.wrong_opcode;
	else if ((p.step == 0 && b != p.pre_r1 - 8u) ||
	         (p.step == 3 && b != p.frame_r1) ||
	         (p.step == 5 && a != p.handler_pc))
		++g_exception_lifetime.wrong_value;
	else {
		if (p.step == 0) { p.saved_pc = a; p.frame_r1 = b; }
		if (p.step == 1) p.vector = a;
		if (p.step == 4) p.handler_pc = a;
		p.last_pc = pc; p.last_opcode = opcode; p.last_a = a; p.last_b = b;
		p.last_c = c;
		if (++p.step != sizeof(pcs) / sizeof(pcs[0])) return;
		const uint64_t ordinal = ++g_exception_lifetime.diagnostic_ordinal;
		if (g_exception_lifetime.depth == kExceptionShadowCapacity) {
			ExceptionFirstOverflow &o = g_exception_lifetime.first_overflow;
			if (!o.valid) {
				o.valid = true; o.engine = p.engine;
				o.depth = g_exception_lifetime.depth; o.ordinal = ordinal;
				o.frame_r1 = p.frame_r1; o.saved_pc = p.saved_pc;
				o.vector = p.vector; o.handler_pc = p.handler_pc;
				o.context_key = p.context_key;
				o.context_incarnation = p.context_incarnation;
				o.top = g_exception_lifetime.frames[g_exception_lifetime.depth - 1];
			}
			++g_exception_lifetime.overflow;
			exception_shadow_abort();
			return;
		}
		ExceptionShadowFrame &f =
			g_exception_lifetime.frames[g_exception_lifetime.depth++];
		f = ExceptionShadowFrame();
		f.frame_r1 = p.frame_r1; f.saved_pc = p.saved_pc; f.vector = p.vector;
		f.handler_pc = p.handler_pc; f.context_key = p.context_key;
		f.context_incarnation = p.context_incarnation;
		f.identity_sequence = ++g_exception_lifetime.frame_sequence;
		if (f.identity_sequence == 0)
			f.identity_sequence = ++g_exception_lifetime.frame_sequence;
		f.authority_stack = p.authority_stack;
		f.authority_owner = p.authority_owner;
		f.authority_generation = p.authority_generation;
		f.authority_bank = p.authority_bank;
		if (g_exception_lifetime.depth > g_exception_lifetime.max_depth)
			g_exception_lifetime.max_depth = g_exception_lifetime.depth;
		++g_exception_lifetime.entered;
		static const unsigned milestones[] = { 1, 64, 128, 192, 255 };
		for (unsigned mi = 0; mi < 5; ++mi)
			if (g_exception_lifetime.depth == milestones[mi])
				g_exception_lifetime.depth_milestone_ordinal[mi] = ordinal;
		if (g_exception_lifetime.depth == kExceptionShadowCapacity)
			g_exception_lifetime.depth_milestone_ordinal[5] = ordinal;
		unsigned vi = 0;
		for (; vi < g_exception_lifetime.vector_count; ++vi)
			if (g_exception_lifetime.vectors[vi].vector == f.vector) break;
		if (vi == g_exception_lifetime.vector_count &&
		    vi < kExceptionVectorCapacity) {
			g_exception_lifetime.vectors[vi].vector = f.vector;
			++g_exception_lifetime.vector_count;
		}
		if (vi < kExceptionVectorCapacity)
			++g_exception_lifetime.vectors[vi].hits;
		exception_shadow_abort();
		return;
	}
	exception_shadow_abort();
}

bool exception_shadow_matches_window(const ExceptionShadowFrame &f,
	const ExceptionRetireWindow &w)
{
	if (f.context_incarnation != w.context_incarnation ||
	    f.authority_bank != w.authority_bank ||
	    f.authority_owner != w.authority_owner ||
	    f.authority_generation != w.authority_generation ||
	    !f.authority_stack.same_claim(w.authority_stack))
		return false;
	/* A nonzero key is an authenticated ContextBlock identity and must match.
	 * Zero is only "not yet named": the captured exact bank tuple, never a
	 * numeric stack value, relates it to the typed receipt-backed window. */
	return f.context_key == 0 || f.context_key == w.context_key;
}

bool nk_context_receipt_matches_bank(const NkContextReceipt &receipt,
	uint64_t incarnation, uint8_t bank, const OwnerId &owner,
	uint64_t generation, const StackRef &stack)
{
	return receipt.valid && receipt.incarnation == incarnation &&
		bank > DR_BANK_UNKNOWN && bank <= DR_BANK_MSP &&
		receipt.snapshot.owner == owner &&
		receipt.snapshot.generation == generation &&
		receipt.snapshot.ref[bank].same_claim(stack);
}

uint64_t exception_retire_resolve_context(ExceptionRetireWindow &w)
{
	if (!g_nk_context_typed_key) return 0;
	const int slot = nk_context_receipt_find(g_nk_context_typed_key);
	if (slot < 0) return 0;
	const NkContextReceipt &receipt = g_nk_context_receipts[slot];
	if (!nk_context_receipt_matches_bank(receipt, w.context_incarnation,
	    w.authority_bank, w.authority_owner, w.authority_generation,
	    w.authority_stack))
		return 0;
	if (w.authority_context_key == 0)
		w.authority_context_key = g_nk_context_typed_key;
	else if (w.authority_context_key != g_nk_context_typed_key)
		return 0;
	return receipt.version;
}

bool exception_retire_initialize_authority(ExceptionRetireWindow &w)
{
	if (g_stack_epoch.state == STACK_EPOCH_VALID &&
	    g_current_bank.current != DR_BANK_UNKNOWN &&
	    g_current_bank.ref[g_current_bank.current].is_known() &&
	    g_current_bank.owner.valid() && g_current_bank.generation != 0) {
		w.authority_stack = g_current_bank.ref[g_current_bank.current];
		w.authority_owner = g_current_bank.owner;
		w.authority_generation = g_current_bank.generation;
		w.authority_bank = (uint8_t)g_current_bank.current;
		w.context_receipt_version = exception_retire_resolve_context(w);
		return true;
	}
	if (g_stack_epoch.state != STACK_EPOCH_SUSPENDED ||
	    !g_nk_context_typed_key)
		return false;
	const int slot = nk_context_receipt_find(g_nk_context_typed_key);
	if (slot < 0) return false;
	const NkContextReceipt &receipt = g_nk_context_receipts[slot];
	const uint8_t bank = (uint8_t)receipt.snapshot.current;
	if (!receipt.valid || receipt.incarnation != w.context_incarnation ||
	    bank <= DR_BANK_UNKNOWN || bank > DR_BANK_MSP ||
	    !receipt.snapshot.owner.valid() || receipt.snapshot.generation == 0 ||
	    !receipt.snapshot.ref[bank].is_known())
		return false;
	w.authority_context_key = g_nk_context_typed_key;
	w.context_receipt_version = receipt.version;
	w.authority_stack = receipt.snapshot.ref[bank];
	w.authority_owner = receipt.snapshot.owner;
	w.authority_generation = receipt.snapshot.generation;
	w.authority_bank = bank;
	return w.context_receipt_version != 0;
}

bool exception_retire_bank_is_live(const ExceptionRetireWindow &w)
{
	const bool exact_claim = w.context_incarnation == g_nk_evidence_incarnation &&
		w.authority_bank > DR_BANK_UNKNOWN && w.authority_bank <= DR_BANK_MSP &&
		w.authority_owner == g_current_bank.owner &&
		w.authority_generation == g_current_bank.generation &&
		g_current_bank.ref[w.authority_bank].same_claim(w.authority_stack);
	if (exact_claim &&
		g_stack_epoch.state == STACK_EPOCH_VALID &&
		(w.context_key == 0 || w.context_key == g_nk_evidence_key))
		return true;
	if (g_stack_epoch.state != STACK_EPOCH_SUSPENDED ||
	    w.authority_context_key == 0 || w.context_receipt_version == 0)
		return false;
	const int slot = nk_context_receipt_find(w.authority_context_key);
	if (slot < 0) return false;
	const NkContextReceipt &receipt = g_nk_context_receipts[slot];
	/* A wrapped/replaced version cannot be ordered after the arm receipt.
	 * Exact bank provenance remains mandatory even when the version advances. */
	return receipt.version >= w.context_receipt_version &&
		nk_context_receipt_matches_bank(receipt, w.context_incarnation,
			w.authority_bank, w.authority_owner, w.authority_generation,
			w.authority_stack);
}

ExceptionRetireWindow *exception_retire_new(uint8_t route, uint8_t engine,
	uint32_t frame_r1)
{
	ExceptionRetireWindow *w = NULL;
	for (unsigned i = 0; i < kExceptionRetireWindowCapacity; ++i)
		if (!g_exception_lifetime.windows[i].active) { w = &g_exception_lifetime.windows[i]; break; }
	if (!w) { ++g_exception_lifetime.retire_overflow; return NULL; }
	*w = ExceptionRetireWindow(); w->active = true; w->route = route;
	w->engine = engine; w->frame_r1 = frame_r1;
	w->context_key = g_nk_evidence_key;
	w->authority_context_key = g_nk_context_active_key;
	w->context_incarnation = g_nk_evidence_incarnation;
	exception_retire_initialize_authority(*w);
	/* A suspended typed receipt may recover the frame partition only together
	 * with its exact bank tuple; the numeric key alone never names authority. */
	if (w->context_key == 0 && w->authority_context_key != 0)
		w->context_key = w->authority_context_key;
	w->sequence = ++g_exception_lifetime.sequence;
	w->classification = EXC_RETIRE_ABSENT;
	int context_top = -1, matching = -1;
	bool foreign_r1 = false;
	for (unsigned i = g_exception_lifetime.depth; i > 0; --i) {
		const ExceptionShadowFrame &f = g_exception_lifetime.frames[i - 1];
		const bool same_context = exception_shadow_matches_window(f, *w);
		if (!same_context && f.frame_r1 == frame_r1) foreign_r1 = true;
		if (!same_context) continue;
		if (context_top < 0) context_top = (int)(i - 1);
		if (f.frame_r1 == frame_r1 && matching < 0) matching = (int)(i - 1);
	}
	if (matching >= 0) {
		w->frame_index = (unsigned)matching;
		w->saved_pc = g_exception_lifetime.frames[matching].saved_pc;
		if (matching == context_top) {
			w->classification = EXC_RETIRE_TOP;
			w->physical_top = (unsigned)matching + 1 == g_exception_lifetime.depth;
			++(w->physical_top ? g_exception_lifetime.physical_top[route] :
				g_exception_lifetime.context_top[route]);
		} else {
			w->classification = EXC_RETIRE_DEEPER;
		}
	} else if (foreign_r1) {
		++g_exception_lifetime.absent_foreign_r1[route];
	} else {
		++g_exception_lifetime.absent_no_context[route];
	}
	++g_exception_lifetime.armed[route][w->classification];
	return w;
}

ExceptionRetireWindow *exception_retire_newest()
{
	ExceptionRetireWindow *w = NULL;
	for (unsigned i = 0; i < kExceptionRetireWindowCapacity; ++i)
		if (g_exception_lifetime.windows[i].active &&
		    (!w || g_exception_lifetime.windows[i].sequence > w->sequence))
			w = &g_exception_lifetime.windows[i];
	return w;
}

void rte_format0_prelude_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) return;
	RteFormatPrelude &p = g_exception_lifetime.rte_format[ei];
	static const uint32_t pcs[] = { 0x6806c68cu,0x6806c690u,0x6806c694u,
		0x6806c698u,0x6806c69cu,0x6806c6a0u };
	static const uint32_t ops[] = { 0xa0810006u,0x7fe5fb78u,0x5085b6bau,
		0x80a50830u,0xa0810000u,0x7ca803a6u };
	int site = -1;
	for (unsigned i = 0; i < sizeof(pcs) / sizeof(pcs[0]); ++i)
		if (pc == pcs[i]) { site = (int)i; break; }
	if (site < 0) return;
	if (p.active && p.last_pc == pc && p.last_opcode == opcode &&
	    p.last_a == a && p.last_b == b) {
		++g_exception_lifetime.format0_retries;
		return;
	}
	if (site == 0) {
		if (p.active || p.complete) ++g_exception_lifetime.format0_rejected;
		p = RteFormatPrelude(); p.active = true; p.engine = (uint8_t)engine;
		p.frame_r1 = a; p.context_key = g_nk_evidence_key;
		p.context_incarnation = g_nk_evidence_incarnation;
	} else if (!p.active || p.step != (uint8_t)site || opcode != ops[site] ||
	           p.engine != (uint8_t)engine ||
	           p.context_key != g_nk_evidence_key ||
	           p.context_incarnation != g_nk_evidence_incarnation ||
	           ((site == 4) && a != p.frame_r1)) {
		if (p.active || p.complete) ++g_exception_lifetime.format0_rejected;
		p = RteFormatPrelude();
		return;
	}
	if (opcode != ops[site]) {
		++g_exception_lifetime.format0_rejected; p = RteFormatPrelude(); return;
	}
	if (site == 2) {
		p.format_word = a;
		if ((a & 0xf000u) != 0) { p = RteFormatPrelude(); return; }
	}
	p.last_pc = pc; p.last_opcode = opcode; p.last_a = a; p.last_b = b;
	p.step = (uint8_t)(site + 1);
	if (site == 5) { p.active = false; p.complete = true; }
}

void aline_latch_first_mismatch(AlineMismatchCause cause, int engine,
	uint32_t pc, uint32_t opcode, uint32_t a, uint32_t b, uint32_t c,
	uint32_t expected_a, uint32_t expected_b, uint32_t expected_c)
{
	ExceptionLifetimeCensus &l = g_exception_lifetime;
	/* After saturation, the retained top is knowingly stale. Do not preserve a
	 * plausible-looking mismatch whose premise is already unmeasured. */
	if (l.first_aline_mismatch.valid || l.overflow) return;
	AlineFirstMismatch &m = l.first_aline_mismatch;
	m.valid = true; m.cause = (uint8_t)cause; m.engine = (uint8_t)engine;
	m.kind = l.aline_slot.active ? l.aline_slot.kind : 0;
	m.step = l.aline_rts.active ? l.aline_rts.step : l.aline_slot.step;
	m.depth = l.depth; m.ordinal = ++l.diagnostic_ordinal;
	m.pc = pc; m.opcode = opcode; m.actual_a = a; m.actual_b = b; m.actual_c = c;
	m.expected_a = expected_a; m.expected_b = expected_b; m.expected_c = expected_c;
	m.cursor = l.aline_slot.cursor;
	if (l.depth) {
		const ExceptionShadowFrame &f = l.frames[l.depth - 1];
		m.top_frame_r1 = f.frame_r1; m.top_saved_pc = f.saved_pc;
		m.top_handler_pc = f.handler_pc; m.top_context_key = f.context_key;
		m.top_context_incarnation = f.context_incarnation;
		m.top_receipt_sequence = f.aline_receipt_sequence;
	}
}

const char *aline_mismatch_name(uint8_t cause)
{
	switch ((AlineMismatchCause)cause) {
	case ALINE_MISMATCH_HANDLER: return "handler";
	case ALINE_MISMATCH_SOURCE: return "source";
	case ALINE_MISMATCH_BASE: return "base";
	case ALINE_MISMATCH_DISPLACEMENT: return "displacement";
	case ALINE_MISMATCH_RTS_TARGET: return "rts-target";
	case ALINE_MISMATCH_RTS_CURSOR: return "rts-cursor";
	case ALINE_MISMATCH_RTS_FETCH: return "rts-fetch";
	case ALINE_MISMATCH_RTS_SP: return "rts-sp";
	case ALINE_MISMATCH_SLOT_CONTEXT: return "slot-context";
	case ALINE_MISMATCH_RTS_CONTEXT: return "rts-context";
	default: return "none";
	}
}

void aline_authority_from_frame(const ExceptionShadowFrame &f,
	ExceptionRetireWindow &authority)
{
	authority = ExceptionRetireWindow();
	authority.context_key = f.context_key;
	authority.context_incarnation = f.context_incarnation;
	authority.authority_stack = f.authority_stack;
	authority.authority_owner = f.authority_owner;
	authority.authority_generation = f.authority_generation;
	authority.authority_bank = f.authority_bank;
	authority.context_receipt_version = exception_retire_resolve_context(authority);
}

int aline_logical_top(const ExceptionRetireWindow &authority)
{
	for (unsigned i = g_exception_lifetime.depth; i > 0; --i)
		if (exception_shadow_matches_window(
		    g_exception_lifetime.frames[i - 1], authority))
			return (int)(i - 1);
	return -1;
}

int aline_frame_find(uint64_t sequence)
{
	for (unsigned i = 0; i < g_exception_lifetime.depth; ++i)
		if (g_exception_lifetime.frames[i].identity_sequence == sequence)
			return (int)i;
	return -1;
}

void aline_frame_remove(unsigned index)
{
	for (unsigned i = index + 1; i < g_exception_lifetime.depth; ++i)
		g_exception_lifetime.frames[i - 1] = g_exception_lifetime.frames[i];
	--g_exception_lifetime.depth;
	g_exception_lifetime.frames[g_exception_lifetime.depth] =
		ExceptionShadowFrame();
}

int exception_epoch_find_frame(FrameId frame)
{
	for (unsigned i = 0; i < g_exception_census.count; ++i)
		if (g_exception_census.entries[i].frame == frame) return (int)i;
	return -1;
}

bool exception_epoch_authority_live(const ExceptionEpochEntry &e)
{
	const uint8_t bank = e.authority_bank;
	if (g_stack_epoch.state == STACK_EPOCH_VALID &&
	    bank > DR_BANK_UNKNOWN && bank <= DR_BANK_MSP &&
	    e.authority_owner == g_current_bank.owner &&
	    e.authority_generation == g_current_bank.generation &&
	    g_current_bank.ref[bank].same_claim(e.authority_stack) &&
	    (!e.context_key || e.context_key == g_nk_context_active_key))
		return true;
	if (g_stack_epoch.state != STACK_EPOCH_SUSPENDED || !e.context_key)
		return false;
	const int slot = nk_context_receipt_find(e.context_key);
	return slot >= 0 && nk_context_receipt_matches_bank(
		g_nk_context_receipts[slot], e.context_incarnation, bank,
		e.authority_owner, e.authority_generation, e.authority_stack);
}

bool exception_epoch_continuation_live(const ExceptionEpochEntry &e)
{
	if (!exception_epoch_authority_live(e)) return false;
	if (e.context_key && g_nk_evidence_key &&
	    e.context_key != g_nk_evidence_key) return false;
	if (!e.context_key) return e.aline_receipt_version == 0;
	const int slot = nk_context_receipt_find(e.context_key);
	return slot >= 0 && e.aline_receipt_version != 0 &&
		g_nk_context_receipts[slot].version >= e.aline_receipt_version &&
		nk_context_receipt_matches_bank(g_nk_context_receipts[slot],
			e.context_incarnation, e.authority_bank, e.authority_owner,
			e.authority_generation, e.authority_stack);
}

void aline_boundary_fail()
{
	AlineBoundaryReturnPending &p = g_exception_lifetime.aline_boundary_return;
	if (p.staged) g_state.abort_pending(p.txn);
	p = AlineBoundaryReturnPending();
	g_exception_lifetime.aline_boundary_slot = AlineBoundarySlotPending();
	++g_exception_lifetime.aline_boundary_rejected;
	/* A failed continuation proves only that this retained exception cannot be
	 * popped by the observed A-line route.  It does not contradict the bank or
	 * ContextBlock that authenticated the frame, so keep those independent
	 * authorities while leaving the frame in place.  Global revocation here
	 * made ordinary non-matching A-line returns erase the first typed RAC save. */
}

void aline_boundary_remove_entry(unsigned index)
{
	for (unsigned i = index + 1; i < g_exception_census.count; ++i)
		g_exception_census.entries[i - 1] = g_exception_census.entries[i];
	--g_exception_census.count;
}

void rte_boundary_fail()
{
	RteBoundaryPending &p = g_exception_lifetime.rte_boundary;
	if (p.active) g_state.abort_pending(p.txn);
	p = RteBoundaryPending();
	++g_exception_lifetime.rte_boundary_rejected;
	context_receipts_poison();
	stack_epoch_invalidate();
}

bool rte_boundary_entry_matches(const ExceptionEpochEntry &e,
	const ExceptionRetireWindow &w)
{
	return e.frame_r1 == w.frame_r1 && e.saved_pc == w.saved_pc &&
		e.context_incarnation == w.context_incarnation &&
		(e.context_key == 0 || e.context_key == w.authority_context_key) &&
		e.authority_bank == w.authority_bank &&
		e.authority_owner == w.authority_owner &&
		e.authority_generation == w.authority_generation &&
		e.authority_stack.same_claim(w.authority_stack);
}

bool rte_boundary_stage(const ExceptionRetireWindow &w, int engine, uint32_t target)
{
	RteBoundaryPending &p = g_exception_lifetime.rte_boundary;
	if (p.active) {
		if (p.engine == (uint8_t)engine && p.last_pc == 0x6806c6b8u &&
		    p.last_opcode == 0xab630000u && p.last_a == target) {
			++g_exception_lifetime.rte_boundary_retries;
			return true;
		}
		rte_boundary_fail(); return false;
	}
	int found = -1;
	for (unsigned i = 0; i < g_exception_census.count; ++i) {
		const ExceptionEpochEntry &e = g_exception_census.entries[i];
		if (e.frame_r1 != w.frame_r1) continue;
		if (found >= 0) { rte_boundary_fail(); return false; }
		found = (int)i;
	}
	/* No retained producer means this remains raw census evidence. */
	if (found < 0) return false;
	const ExceptionEpochEntry &e = g_exception_census.entries[found];
	const ContextFrame &top = g_state.top();
	StackRef frame_stack;
	if (w.engine != (uint8_t)engine ||
	    (unsigned)found + 1 != g_exception_census.count ||
	    !rte_boundary_entry_matches(e, w) || target != e.saved_pc ||
	    !exception_epoch_authority_live(e) || !exception_retire_bank_is_live(w) ||
	    !g_state.initialized() || !g_state.depth() || g_state.has_pending() ||
	    top.id != e.frame || top.kind != FrameKind::Exception68k ||
	    top.owner != e.authority_owner ||
	    top.producer_generation != e.authority_generation ||
	    !top.stack.same_claim(e.authority_stack) ||
	    !top.return_ref.same_claim(e.return_ref) ||
	    !boundary_ok(g_state.stack_authority(e.frame, &frame_stack)) ||
	    !frame_stack.same_claim(e.authority_stack) ||
	    (g_nk_context_typed_key &&
	     g_nk_context_active_key != g_nk_context_typed_key)) {
		rte_boundary_fail(); return false;
	}
	TxnId txn;
	if (!boundary_ok(g_state.stage_return(e.frame, FrameKind::Exception68k,
	    e.return_ref, &txn)) || !boundary_ok(g_state.validate(txn))) {
		rte_boundary_fail(); return false;
	}
	p = RteBoundaryPending(); p.active = true; p.engine = (uint8_t)engine;
	p.format0 = w.format0; p.txn = txn; p.frame = e.frame;
	p.return_ref = e.return_ref; p.stack = e.authority_stack; p.owner = e.authority_owner;
	p.authority_generation = e.authority_generation; p.authority_bank = e.authority_bank;
	p.context_key = e.context_key; p.context_incarnation = e.context_incarnation;
	p.context_receipt_version = w.context_receipt_version;
	p.epoch_state = (uint8_t)g_stack_epoch.state; p.epoch_serial = g_stack_epoch.serial;
	p.boundary_generation = g_state.generation(); p.boundary_depth = g_state.depth();
	p.window_sequence = w.sequence; p.retained_index = (unsigned)found;
	p.frame_r1 = e.frame_r1; p.saved_pc = e.saved_pc; p.target = target;
	p.last_pc = 0x6806c6b8u; p.last_opcode = 0xab630000u; p.last_a = target;
	++g_exception_lifetime.rte_boundary_staged;
	return true;
}

bool rte_boundary_commit(const ExceptionRetireWindow &w, int engine, uint32_t target)
{
	RteBoundaryPending &p = g_exception_lifetime.rte_boundary;
	if (!p.active) return false;
	if (p.engine != (uint8_t)engine || p.window_sequence != w.sequence ||
	    target != p.target || target != p.saved_pc ||
	    p.retained_index >= g_exception_census.count ||
	    p.retained_index + 1 != g_exception_census.count) {
		rte_boundary_fail(); return false;
	}
	const ExceptionEpochEntry &e = g_exception_census.entries[p.retained_index];
	const ContextFrame &top = g_state.top();
	StackRef frame_stack;
	bool exact_context_receipt = p.context_receipt_version == 0;
	if (!exact_context_receipt && p.context_key) {
		const int slot = nk_context_receipt_find(p.context_key);
		exact_context_receipt = slot >= 0 &&
			g_nk_context_receipts[slot].version == p.context_receipt_version;
	}
	if (e.frame != p.frame || e.frame_r1 != p.frame_r1 || e.saved_pc != p.saved_pc ||
	    !e.return_ref.same_claim(p.return_ref) ||
	    !e.authority_stack.same_claim(p.stack) || e.authority_owner != p.owner ||
	    e.authority_generation != p.authority_generation ||
	    e.authority_bank != p.authority_bank || e.context_key != p.context_key ||
	    e.context_incarnation != p.context_incarnation ||
	    g_stack_epoch.state != (StackEpochState)p.epoch_state ||
	    g_stack_epoch.serial != p.epoch_serial ||
	    g_state.depth() != p.boundary_depth ||
	    g_state.generation() != p.boundary_generation ||
	    top.id != p.frame || top.kind != FrameKind::Exception68k ||
	    !boundary_ok(g_state.stack_authority(p.frame, &frame_stack)) ||
	    !frame_stack.same_claim(p.stack) || !exact_context_receipt ||
	    !exception_epoch_authority_live(e) || !exception_retire_bank_is_live(w)) {
		rte_boundary_fail(); return false;
	}
	if (!boundary_ok(g_state.mark_operated(p.txn))) { rte_boundary_fail(); return false; }
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.commit(p.txn, &receipt)) ||
	    receipt.txn != p.txn || receipt.family != TxnFamily::Return ||
	    receipt.phase != TxnPhase::Committed ||
	    receipt.direction != TxnDirection::Exit ||
	    receipt.effect != TxnEffect::PopFrame || receipt.frame != p.frame ||
	    receipt.frame_kind != FrameKind::Exception68k ||
	    receipt.depth_after + 1 != p.boundary_depth ||
	    receipt.generation_after != p.boundary_generation + 1) {
		rte_boundary_fail(); return false;
	}
	const int ai = ordinary_engine_index(p.engine), ci = ordinary_engine_index(engine);
	if (ai >= 0 && ci >= 0) ++g_exception_lifetime.rte_boundary_engine[ai][ci];
	aline_boundary_remove_entry(p.retained_index);
	p = RteBoundaryPending(); ++g_exception_lifetime.rte_boundary_committed;
	return true;
}

void aline_boundary_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	ExceptionLifetimeCensus &l = g_exception_lifetime;
	AlineBoundarySlotPending &slot = l.aline_boundary_slot;
	AlineBoundaryReturnPending &ret = l.aline_boundary_return;
	const bool slot_site = pc == 0x680616ccu || pc == 0x680616d0u ||
		pc == 0x680616d4u;
	const bool rts_site = pc == 0x680a73a8u || pc == 0x680a73acu ||
		(pc >= 0x68067da0u && pc <= 0x68067dbcu && ((pc & 3u) == 0));
	/* Engine-neutral means a valid JIT/interpreter boundary may occur between
	 * words, not that an unrecognised caller can authenticate a word. Reject the
	 * authoritative partial before the evidence observer reports the malformed
	 * stream; otherwise a later valid suffix could complete stale authority. */
	if (ordinary_engine_index(engine) < 0 && (slot_site || rts_site)) {
		if (slot.active || ret.active ||
		    (pc == 0x680616ccu && opcode == 0xacd80002u &&
		     (a == 0x5000dfc0u || a == 0x5000dfe0u)))
			aline_boundary_fail();
		return;
	}
	if (ret.active && pc == 0x680616ccu) {
		aline_boundary_fail();
		return;
	}
	if (slot.active && pc == 0x680616ccu) {
		const uint8_t kind = a == 0x5000dfc0u ? 1u :
			(a == 0x5000dfe0u ? 2u : 0u);
		if (opcode == 0xacd80002u && kind == slot.kind && slot.step == 0) {
			++l.aline_boundary_retries;
			return;
		}
		aline_boundary_fail();
		return;
	}
	if (pc == 0x680616ccu && opcode == 0xacd80002u &&
	    (a == 0x5000dfc0u || a == 0x5000dfe0u)) {
		slot = AlineBoundarySlotPending(); slot.active = true;
		slot.kind = a == 0x5000dfc0u ? 1u : 2u; return;
	}
	if (slot.active && pc == 0x680616d0u) {
		if (opcode == 0x7c81d92eu && slot.step == 1 &&
		    slot.source == a && slot.base == b && slot.displacement == c) {
			++l.aline_boundary_retries;
			return;
		}
		if (opcode != 0x7c81d92eu || slot.step != 0) {
			aline_boundary_fail(); return;
		}
		int found = -1;
		for (unsigned i = 0; i < g_exception_census.count; ++i) {
			const ExceptionEpochEntry &e = g_exception_census.entries[i];
			if (e.handler_pc != 0x5000dfa0u || a != e.saved_pc + 2u ||
			    b != e.frame_r1 - (slot.kind == 2u ? 16u : 8u) ||
			    c != (slot.kind == 1u ? 0x0cu : 0x14u) ||
			    !exception_epoch_authority_live(e)) continue;
			if (found >= 0) { aline_boundary_fail(); return; }
			found = (int)i;
		}
		/* An unretained A-line frame remains census-only; absence is not a
		 * contradiction of any retained authority. Clear this attempt so a later
		 * suffix cannot repair it, without turning capacity loss into rejection. */
		if (found < 0) { slot = AlineBoundarySlotPending(); return; }
		slot.frame = g_exception_census.entries[found].frame;
		slot.source = a; slot.base = b; slot.displacement = c; slot.step = 1;
		return;
	}
	if (slot.active && pc == 0x680616d4u) {
		if (opcode != 0x50dd1b78u || slot.step != 1) {
			aline_boundary_fail(); return;
		}
		const int index = slot.step == 1 ? exception_epoch_find_frame(slot.frame) : -1;
		if (index < 0 || !exception_epoch_authority_live(
		    g_exception_census.entries[index])) { aline_boundary_fail(); return; }
		ExceptionEpochEntry &e = g_exception_census.entries[index];
		e.aline_continuation_cell = e.frame_r1 + 4u;
		e.aline_continuation = e.saved_pc + 2u;
		const int receipt = e.context_key ? nk_context_receipt_find(e.context_key) : -1;
		e.aline_receipt_version = receipt >= 0 ?
			g_nk_context_receipts[receipt].version : 0;
		slot = AlineBoundarySlotPending(); return;
	}
	/* cc/d0/d4 are one straight-line producer compound. A different pinned
	 * A-line member before its expected successor cannot be skipped and later
	 * repaired without manufacturing a receipt from a malformed prefix. */
	if (slot.active && (slot_site || rts_site)) {
		aline_boundary_fail(); return;
	}
	if (pc == 0x680a73a8u && opcode == 0x83010000u) {
		int found = -1;
		for (unsigned i = 0; i < g_exception_census.count; ++i) {
			const ExceptionEpochEntry &e = g_exception_census.entries[i];
			if (!e.aline_continuation_cell || a != e.aline_continuation_cell ||
			    !g_state.depth() || g_state.top().id != e.frame ||
			    g_state.top().kind != FrameKind::Exception68k) continue;
			if (found >= 0) { aline_boundary_fail(); return; }
			found = (int)i;
		}
		if (found < 0) return;
		const ExceptionEpochEntry &e = g_exception_census.entries[found];
		ret = AlineBoundaryReturnPending(); ret.active = true;
		ret.frame = e.frame; ret.frame_r1 = e.frame_r1;
		ret.continuation = e.aline_continuation; return;
	}
	if (!ret.active) return;
	static const uint32_t pcs[] = { 0x680a73acu,0x68067da0u,0x68067da4u,
		0x68067da8u,0x68067dacu,0x68067db0u,0x68067db4u,
		0x68067db8u,0x68067dbcu };
	static const uint32_t ops[] = { 0x4bfc09f4u,0xab780000u,0x531da2d6u,
		0x7ee903a6u,0x537d1b78u,0x7fa803a6u,0xaf780002u,
		0x38210004u,0x4d850420u };
	if (pc == ret.last_pc && opcode == ret.last_opcode && a == ret.last_a &&
	    b == ret.last_b && c == ret.last_c) { ++l.aline_boundary_retries; return; }
	if (ret.step >= sizeof(pcs) / sizeof(pcs[0]) || pc != pcs[ret.step] ||
	    opcode != ops[ret.step]) { aline_boundary_fail(); return; }
	const int index = exception_epoch_find_frame(ret.frame);
	if (index < 0) { aline_boundary_fail(); return; }
	ExceptionEpochEntry &e = g_exception_census.entries[index];
	if (!exception_epoch_continuation_live(e) || !g_state.depth() ||
	    g_state.top().id != e.frame ||
	    g_state.top().kind != FrameKind::Exception68k) {
		aline_boundary_fail(); return;
	}
	if ((ret.step == 0 && (a != ret.continuation || b != ret.frame_r1 + 4u)) ||
	    (ret.step == 1 && a != ret.continuation) ||
	    (ret.step == 2 && a != ret.continuation) ||
	    (ret.step == 7 && a != ret.frame_r1 + 4u)) {
		aline_boundary_fail(); return;
	}
	if (ret.step == 0) {
		if (g_state.has_pending() || !boundary_ok(g_state.stage_return(e.frame,
		    FrameKind::Exception68k, e.return_ref, &ret.txn)) ||
		    !boundary_ok(g_state.validate(ret.txn))) {
			aline_boundary_fail(); return;
		}
		ret.staged = true; ++l.aline_boundary_staged;
	}
	ret.last_pc = pc; ret.last_opcode = opcode;
	ret.last_a = a; ret.last_b = b; ret.last_c = c;
	if (++ret.step != sizeof(pcs) / sizeof(pcs[0])) return;
	if (!boundary_ok(g_state.mark_operated(ret.txn))) { aline_boundary_fail(); return; }
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.commit(ret.txn, &receipt)) ||
	    receipt.effect != TxnEffect::PopFrame || receipt.frame != e.frame) {
		aline_boundary_fail(); return;
	}
	aline_boundary_remove_entry((unsigned)index);
	ret = AlineBoundaryReturnPending(); ++l.aline_boundary_committed;
}

/* The A-line dispatcher does not RTE for its ordinary Toolbox/OS paths. It
 * rewrites the format-0 frame into a handler slot plus a saved-PC+2
 * continuation, then eventually reaches the ordinary RTS machinery. This is
 * an evidence-only join: the exact DR micro-ops authenticate the store and
 * resumed fetch, while the numeric cells merely correlate that evidence with
 * the already typed shadow frame. No value here becomes StackRef authority. */
bool aline_exception_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	aline_boundary_observe(engine, pc, opcode, a, b, c);
	ExceptionLifetimeCensus &l = g_exception_lifetime;
	const int ei = ordinary_engine_index(engine);
	const bool slot_site = pc == 0x680616ccu || pc == 0x680616d0u ||
		pc == 0x680616d4u;
	const bool rts_site = pc == 0x680a73a8u || pc == 0x680a73acu ||
		(pc >= 0x68067da0u && pc <= 0x68067dbcu && ((pc & 3u) == 0));

	if (pc == 0x680616ccu && opcode == 0xacd80002u &&
	    (a == 0x5000dfc0u || a == 0x5000dfceu || a == 0x5000dfe0u)) {
		if (ei < 0) { ++l.aline_invalid_engine; return true; }
		if (l.aline_slot.active) {
			if (l.aline_slot.step == 0 && l.aline_slot.cursor == a) {
				++l.retries;
				return true;
			}
			++l.aline_overlap;
			++l.aline_slot_abandoned;
			l.aline_slot = AlineSlotPending();
		}
		l.aline_slot.active = true;
		l.aline_slot.kind = a == 0x5000dfc0u ? 1u : (a == 0x5000dfceu ? 3u : 2u);
		l.aline_slot.engine = (uint8_t)engine;
		l.aline_slot.cursor = a;
		++l.aline_slot_armed;
		if (l.aline_slot.kind == 3u) ++l.aline_rtd_slot_armed;
		return true;
	}
	if (l.aline_slot.active) {
		AlineSlotPending &p = l.aline_slot;
		if (pc == 0x680616d0u && opcode == 0x7c81d92eu) {
			if (p.step == 1 && p.source == a && p.base == b &&
			    p.displacement == c) { ++l.retries; return true; }
			if (p.step != 0) {
				++l.aline_wrong_order;
			} else {
				int candidate = -1;
				for (unsigned i = 0; i < l.depth; ++i) {
					ExceptionShadowFrame &f = l.frames[i];
					const uint32_t expected_base = f.frame_r1 -
						(p.kind == 2u ? 16u : 8u);
					const uint32_t expected_disp = p.kind == 1u ? 0x0cu :
						(p.kind == 2u ? 0x14u : 0x08u);
					if (f.handler_pc != 0x5000dfa0u ||
					    (p.kind != 3u && a != f.saved_pc + 2u) ||
					    b != expected_base || c != expected_disp)
						continue;
					ExceptionRetireWindow authority;
					aline_authority_from_frame(f, authority);
					if (aline_logical_top(authority) != (int)i) continue;
					if (candidate >= 0) { candidate = -2; break; }
					candidate = (int)i; p.authority = authority;
				}
				if (candidate >= 0) {
					ExceptionShadowFrame &f = l.frames[candidate];
					p.frame_r1 = f.frame_r1; p.saved_pc = f.saved_pc;
					p.frame_sequence = f.identity_sequence;
					p.source = a; p.base = b; p.displacement = c; p.step = 1;
					return true;
				}
				if (candidate == -2) ++l.aline_overlap;
				else if (l.depth) {
					const ExceptionShadowFrame &f = l.frames[l.depth - 1];
					AlineMismatchCause cause;
					if (f.handler_pc != 0x5000dfa0u) {
						cause = ALINE_MISMATCH_HANDLER; ++l.aline_handler_mismatch;
					} else if (p.kind != 3u && a != f.saved_pc + 2u) {
						cause = ALINE_MISMATCH_SOURCE; ++l.aline_source_mismatch;
					} else if (b != f.frame_r1 - (p.kind == 2u ? 16u : 8u)) {
						cause = ALINE_MISMATCH_BASE; ++l.aline_base_mismatch;
					} else {
						cause = ALINE_MISMATCH_DISPLACEMENT;
						++l.aline_displacement_mismatch;
					}
					aline_latch_first_mismatch(cause, engine, pc, opcode,
						a, b, c, p.kind == 3u ? a : f.saved_pc + 2u,
						f.frame_r1 - (p.kind == 2u ? 16u : 8u),
						p.kind == 1u ? 0x0cu : (p.kind == 2u ? 0x14u : 0x08u));
				}
				++l.aline_wrong_value;
			}
			++l.aline_slot_abandoned;
			l.aline_slot = AlineSlotPending();
			return true;
		}
		if (pc == 0x680616d4u && opcode == 0x50dd1b78u && p.step == 1) {
			const int index = aline_frame_find(p.frame_sequence);
			if (index < 0 || aline_logical_top(p.authority) != index) {
				++l.aline_wrong_order;
			} else {
				ExceptionShadowFrame &f = l.frames[index];
				if (f.frame_r1 != p.frame_r1 || f.saved_pc != p.saved_pc ||
				    !exception_shadow_matches_window(f, p.authority)) {
					++l.aline_context_mismatch;
					++l.aline_slot_context_mismatch;
					aline_latch_first_mismatch(ALINE_MISMATCH_SLOT_CONTEXT,
						engine, pc, opcode, a, b, c, p.frame_r1, p.saved_pc, 0);
				} else {
					if (p.kind == 3u) {
						f.aline_rtd_handler_cell = f.frame_r1;
						f.aline_rtd_handler = p.source;
						f.aline_rtd_receipt_sequence = ++l.aline_rtd_receipt_sequence;
						++l.aline_rtd_slot_committed;
					} else {
						f.aline_continuation_cell = f.frame_r1 + 4u;
						f.aline_continuation = f.saved_pc + 2u;
						f.aline_receipt_sequence = ++l.aline_receipt_sequence;
					}
					++l.aline_slot_committed;
					l.aline_slot = AlineSlotPending();
					return true;
				}
			}
			++l.aline_slot_abandoned;
			l.aline_slot = AlineSlotPending();
			return true;
		}
		if (slot_site) {
			++(opcode == (pc == 0x680616d0u ? 0x7c81d92eu : 0x50dd1b78u) ?
				l.aline_wrong_order : l.aline_wrong_opcode);
			++l.aline_slot_abandoned;
			l.aline_slot = AlineSlotPending();
			return true;
		}
	}

	/* RTD #4 dispatch is a distinct, evidence-only lifetime. The dfc8 MOVE
	 * receipt types the handler value; this exact tail merely proves that the
	 * DR consumed that receipt and advanced F to F+8. It removes only the
	 * receipt-bearing logical shadow frame; BoundaryState remains untouched. */
	const bool rtd_site = pc == 0x680a73a0u || pc == 0x680a73a4u ||
		(pc >= 0x68067de0u && pc <= 0x68067e00u && ((pc & 3u) == 0));
	if (pc == 0x680a73a0u && opcode == 0x83010000u && l.depth) {
		int candidate = -1; bool semantic_top = false; ExceptionRetireWindow authority;
		for (unsigned i = 0; i < l.depth; ++i) {
			ExceptionShadowFrame &f = l.frames[i];
			if (a != f.frame_r1 || f.handler_pc != 0x5000dfa0u)
				continue;
			ExceptionRetireWindow frame_authority;
			aline_authority_from_frame(f, frame_authority);
			if (aline_logical_top(frame_authority) != (int)i) continue;
			semantic_top = true;
			if (!f.aline_rtd_receipt_sequence || f.aline_rtd_handler_cell != a)
				continue;
			if (candidate >= 0) { candidate = -2; break; }
			candidate = (int)i; authority = frame_authority;
		}
		if (candidate < 0) {
			if (candidate == -2) ++l.aline_overlap;
			else if (semantic_top) ++l.aline_rtd_no_receipt;
			return false;
		}
		ExceptionShadowFrame &f = l.frames[candidate];
		if (ei < 0) { ++l.aline_invalid_engine; return true; }
		if (l.aline_rtd.active) { ++l.aline_overlap; l.aline_rtd = AlineRtdPending(); }
		l.aline_rtd.active = true; l.aline_rtd.engine = (uint8_t)engine;
		l.aline_rtd.frame_r1 = f.frame_r1; l.aline_rtd.handler = f.aline_rtd_handler;
		l.aline_rtd.frame_sequence = f.identity_sequence;
		l.aline_rtd.authority = authority;
		++l.aline_rtd_armed; return true;
	}
	if (l.aline_rtd.active) {
		AlineRtdPending &p = l.aline_rtd;
		static const uint32_t pcs[] = { 0x680a73a4u,0x68067de0u,0x68067de4u,
			0x68067de8u,0x68067decu,0x68067df0u,0x68067df4u,
			0x68067df8u,0x68067dfcu,0x68067e00u };
		static const uint32_t ops[] = { 0x4bfc0a3cu,0xa8d80000u,0x531da2d6u,
			0x7ee903a6u,0x50dd1b78u,0x7fa803a6u,0x7c21da14u,
			0xaf780002u,0x38210004u,0x4d850420u };
		if (p.step >= sizeof(pcs) / sizeof(pcs[0]) || pc != pcs[p.step])
			++l.aline_rtd_wrong_order;
		else if (opcode != ops[p.step]) ++l.aline_rtd_wrong_opcode;
		else if ((p.step == 0 && (a != p.handler || b != p.frame_r1)) ||
		         ((p.step == 1 || p.step == 2 || p.step == 7) && a != p.handler))
			++l.aline_rtd_target_mismatch;
		else if (p.step == 6 && (a != p.frame_r1 || b != 4u))
			++l.aline_rtd_immediate_mismatch;
		else if (p.step == 8 && a != p.frame_r1 + 4u)
			++l.aline_rtd_immediate_mismatch;
		else {
			if (++p.step != sizeof(pcs) / sizeof(pcs[0])) return true;
			const int index = aline_frame_find(p.frame_sequence);
			if (index < 0 || aline_logical_top(p.authority) != index ||
			    l.frames[index].frame_r1 != p.frame_r1)
				++l.aline_rtd_wrong_order;
			else if (!exception_retire_bank_is_live(p.authority))
				++l.aline_rtd_context_mismatch;
			else {
				aline_frame_remove((unsigned)index);
				++l.aline_rtd_completed;
				++l.aline_rtd_consumed;
				l.aline_rtd = AlineRtdPending(); return true;
			}
		}
		l.aline_rtd = AlineRtdPending(); return rtd_site;
	}

	if (pc == 0x680a73a8u && opcode == 0x83010000u && l.depth) {
		int candidate = -1; bool semantic_top = false; ExceptionRetireWindow authority;
		for (unsigned i = 0; i < l.depth; ++i) {
			ExceptionShadowFrame &f = l.frames[i];
			if (f.handler_pc != 0x5000dfa0u || a != f.frame_r1 + 4u)
				continue;
			ExceptionRetireWindow frame_authority;
			aline_authority_from_frame(f, frame_authority);
			if (aline_logical_top(frame_authority) != (int)i) continue;
			semantic_top = true;
			if (!f.aline_receipt_sequence || f.aline_continuation_cell != a)
				continue;
			if (candidate >= 0) { candidate = -2; break; }
			candidate = (int)i; authority = frame_authority;
		}
		if (candidate < 0) {
			if (candidate == -2) ++l.aline_overlap;
			else if (semantic_top) ++l.aline_no_receipt;
			return false; /* dfc6, an inner RTS, or ambiguous typed evidence */
		}
		ExceptionShadowFrame &f = l.frames[candidate];
		if (ei < 0) { ++l.aline_invalid_engine; return true; }
		if (l.aline_rts.active) {
			if (l.aline_rts.step == 0 && l.aline_rts.frame_r1 == f.frame_r1 &&
			    l.aline_rts.continuation == f.aline_continuation) {
				++l.retries;
				return true;
			}
			++l.aline_overlap;
			l.aline_rts = AlineRtsPending();
		}
		l.aline_rts.active = true; l.aline_rts.engine = (uint8_t)engine;
		l.aline_rts.frame_r1 = f.frame_r1;
		l.aline_rts.continuation = f.aline_continuation;
		l.aline_rts.frame_sequence = f.identity_sequence;
		l.aline_rts.authority = authority;
		++l.aline_rts_armed;
		return true;
	}
	if (l.aline_rts.active) {
		AlineRtsPending &p = l.aline_rts;
		static const uint32_t pcs[] = { 0x680a73acu,0x68067da0u,0x68067da4u,
			0x68067da8u,0x68067dacu,0x68067db0u,0x68067db4u,
			0x68067db8u,0x68067dbcu };
		static const uint32_t ops[] = { 0x4bfc09f4u,0xab780000u,0x531da2d6u,
			0x7ee903a6u,0x537d1b78u,0x7fa803a6u,0xaf780002u,
			0x38210004u,0x4d850420u };
		if (p.step >= sizeof(pcs) / sizeof(pcs[0]) || pc != pcs[p.step])
			++l.aline_wrong_order;
		else if (opcode != ops[p.step])
			++l.aline_wrong_opcode;
		else if ((p.step == 0 && (a != p.continuation || b != p.frame_r1 + 4u)) ||
		         (p.step == 1 && a != p.continuation) ||
		         (p.step == 2 && a != p.continuation) ||
		         (p.step == 7 && a != p.frame_r1 + 4u)) {
			AlineMismatchCause cause = p.step == 0 ? ALINE_MISMATCH_RTS_TARGET :
				(p.step == 1 ? ALINE_MISMATCH_RTS_CURSOR :
				 (p.step == 2 ? ALINE_MISMATCH_RTS_FETCH : ALINE_MISMATCH_RTS_SP));
			if (cause == ALINE_MISMATCH_RTS_TARGET) ++l.aline_rts_target_mismatch;
			else if (cause == ALINE_MISMATCH_RTS_CURSOR) ++l.aline_rts_cursor_mismatch;
			else if (cause == ALINE_MISMATCH_RTS_FETCH) ++l.aline_rts_fetch_mismatch;
			else ++l.aline_rts_sp_mismatch;
			++l.aline_wrong_value;
			aline_latch_first_mismatch(cause, engine, pc, opcode, a, b, c,
				p.continuation, p.frame_r1 + 4u, 0);
		}
		else {
			if (++p.step != sizeof(pcs) / sizeof(pcs[0])) return true;
			const int index = aline_frame_find(p.frame_sequence);
			if (index < 0 || aline_logical_top(p.authority) != index ||
			    l.frames[index].frame_r1 != p.frame_r1) {
				++l.aline_wrong_order;
			} else if (!exception_retire_bank_is_live(p.authority)) {
				++l.aline_context_mismatch;
				++l.aline_rts_context_mismatch;
				aline_latch_first_mismatch(ALINE_MISMATCH_RTS_CONTEXT,
					engine, pc, opcode, a, b, c, p.authority.context_key, 0, 0);
			} else {
				aline_frame_remove((unsigned)index);
				++l.aline_rts_completed;
				++l.aline_rts_consumed;
				l.aline_rts = AlineRtsPending();
				return true;
			}
		}
		l.aline_rts = AlineRtsPending();
		return rts_site;
	}
	return false;
}

void exception_retire_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, bool generic_completed)
{
	static bool fe01_pending[2] = {};
	static uint32_t fe01_r1[2] = {};
	const int ei = ordinary_engine_index(engine);
	if (pc == 0x6806e6ccu && opcode == 0x38210008u && ei >= 0) {
		fe01_pending[ei] = true; fe01_r1[ei] = a; ++g_exception_lifetime.fe01_armed;
		return;
	}
	if (pc == 0x6806e6d0u && opcode == 0x48000040u && ei >= 0 && fe01_pending[ei]) {
		fe01_pending[ei] = false;
		ExceptionRetireWindow *w = exception_retire_new(EXC_RETIRE_FE01,
			(uint8_t)engine, fe01_r1[ei]);
		if (w) w->step = 2; /* next exact shared-tail member is c6b0 */
		return;
	}
	for (unsigned i = 0; i < 2; ++i) if (fe01_pending[i]) {
		++g_exception_lifetime.fe01_abandoned; fe01_pending[i] = false;
	}
	if (pc == 0x6806c6a4u && opcode == 0x80610002u && ei >= 0) {
		ExceptionRetireWindow *w = exception_retire_new(EXC_RETIRE_GUEST,
			(uint8_t)engine, a);
		if (w) {
			w->step = 0;
			RteFormatPrelude &p = g_exception_lifetime.rte_format[ei];
			w->format0 = p.complete && p.frame_r1 == a &&
				p.context_key == g_nk_evidence_key &&
				p.context_incarnation == g_nk_evidence_incarnation;
			if (w->format0) ++g_exception_lifetime.format0_started;
			p = RteFormatPrelude();
		}
		return;
	}
	const bool tail_site = pc == 0x6806c6a8u || pc == 0x6806c6acu ||
		pc == 0x6806c6b0u || pc == 0x6806c6b4u || pc == 0x6806c3ecu ||
		pc == 0x6806c3f0u || pc == 0x6806c3f4u || pc == 0x6806c490u ||
		pc == 0x6806c6b8u || pc == 0x6806c6bcu;
	/* The helper deliberately executes nested DR work. Only exact members of
	 * the admitted tail can advance or contradict this evidence window. */
	if (!tail_site && !generic_completed) return;
	ExceptionRetireWindow *w = exception_retire_newest();
	if (!w) { if (pc == 0x6806c6bcu) ++g_exception_lifetime.retire_orphan; return; }
	static const uint32_t guest_pc[] = { 0x6806c6a8u,0x6806c6acu,0x6806c6b0u,
		0x6806c6b4u,0x6806c3ecu,0x6806c3f0u,0x6806c3f4u,0x6806c490u,
		0x6806c6b8u,0x6806c6bcu };
	static const uint32_t guest_op[] = { 0x4e800021u,0x38210004u,0x38210008u,
		0x4bfffd39u,0x80ff0818u,0x5486d884u,0x7ce903a6u,0x4d9e0020u,
		0xab630000u,0x7c781b78u };
	const unsigned base = w->route == EXC_RETIRE_GUEST ? 0u : 2u;
	unsigned expected = w->step;
	if (w->last_pc == pc && w->last_opcode == opcode && w->last_a == a) {
		if (pc == 0x6806c6b8u && w->route == EXC_RETIRE_GUEST)
			rte_boundary_stage(*w, engine, a);
		if (w->format0) ++g_exception_lifetime.format0_retries;
		return;
	}
	/* A format-0 helper returns directly to c6b0.  It is a distinct exact
	 * eight-byte frame grammar, not permission to make c6ac optional. */
	if (w->format0 && expected == 1 && pc == 0x6806c6b0u &&
	    opcode == 0x38210008u && a == w->frame_r1)
		expected = ++w->step;
	if (generic_completed && expected == 7) { w->step = 8; return; }
	if (expected >= 10 || pc != guest_pc[expected] || opcode != guest_op[expected] ||
	    expected < base) {
		if (g_exception_lifetime.rte_boundary.active &&
		    g_exception_lifetime.rte_boundary.window_sequence == w->sequence)
			rte_boundary_fail();
		if (w->format0) ++g_exception_lifetime.format0_rejected;
		++g_exception_lifetime.retire_wrong_order[w->route]; w->active = false; return;
	}
	w->last_pc = pc; w->last_opcode = opcode; w->last_a = a;
	if (expected == 8) {
		w->fetch_pc = a;
		/* The helper span remains transaction-free. Only the exact first-fetch
		 * seam may stage the short authoritative return transaction. */
		if (w->route == EXC_RETIRE_GUEST)
			rte_boundary_stage(*w, engine, a);
		if (w->classification != EXC_RETIRE_ABSENT && a != w->saved_pc)
			++g_exception_lifetime.target_mismatch[w->route];
	}
	if (expected == 9) {
		if (w->route == EXC_RETIRE_GUEST &&
		    g_exception_lifetime.rte_boundary.active &&
		    !rte_boundary_commit(*w, engine, a)) {
			w->active = false; return;
		}
		if (a != w->fetch_pc || !exception_retire_bank_is_live(*w)) {
			if (a == w->fetch_pc) ++g_exception_lifetime.context_mismatch[w->route];
			else ++g_exception_lifetime.target_mismatch[w->route];
			w->active = false; return;
		}
		++g_exception_lifetime.completed[w->route];
		if (w->classification == EXC_RETIRE_TOP && w->fetch_pc == w->saved_pc &&
		    w->frame_index < g_exception_lifetime.depth) {
			/* Suspended contexts interleave in the physical trace. Removing the
			 * logical top must preserve every foreign-context frame above it. */
			for (unsigned i = w->frame_index + 1;
			     i < g_exception_lifetime.depth; ++i)
				g_exception_lifetime.frames[i - 1] = g_exception_lifetime.frames[i];
			--g_exception_lifetime.depth;
			g_exception_lifetime.frames[g_exception_lifetime.depth] =
				ExceptionShadowFrame();
			++g_exception_lifetime.consumed[w->route];
			if (w->format0) ++g_exception_lifetime.format0_consumed;
		}
		if (w->format0) ++g_exception_lifetime.format0_completed;
		w->active = false; return;
	}
	++w->step;
}

int rte_site_index(uint32_t pc)
{
	static const uint32_t pcs[] = { 0x6806c6a0u,0x6806c6a4u,0x6806c6a8u,
		0x6806c6acu,0x6806c6b0u,0x6806c6b4u,0x6806c3ecu,
		0x6806c3f0u,0x6806c3f4u,0x6806c490u,0x6806c6b8u,0x6806c6bcu };
	for (unsigned i = 0; i < sizeof(pcs) / sizeof(pcs[0]); ++i)
		if (pc == pcs[i]) return (int)i;
	return -1;
}

uint32_t rte_opcode(unsigned site)
{
	static const uint32_t ops[] = { 0x7ca803a6u,0x80610002u,0x4e800021u,
		0x38210004u,0x38210008u,0x4bfffd39u,0x80ff0818u,
		0x5486d884u,0x7ce903a6u,0x4d9e0020u,0xab630000u,0x7c781b78u };
	return ops[site];
}

void rte_signature_add(const RteWindow &w)
{
	for (unsigned i = 0; i < g_rte.signature_count; ++i) {
		if (g_rte.signatures[i].route == w.route &&
		    g_rte.signatures[i].retention == w.retention) {
			++g_rte.signatures[i].hits;
			return;
		}
	}
	if (g_rte.signature_count == kRteSignatureCapacity) {
		++g_rte.signature_overflow;
		return;
	}
	RteSignature &s = g_rte.signatures[g_rte.signature_count++];
	s.route = w.route; s.retention = w.retention; s.hits = 1;
}

/* Correlate the long RTE route without granting return authority.  Windows are
 * keyed by their exact exception-frame r1 when available; helper-route events
 * are broadcast because nested work can interleave and there is no honest
 * numeric discriminator until the resumed r3 fetch appears. */
void rte_correlation_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c, bool generic_consumed)
{
	(void)b; (void)c;
	const int ei = ordinary_engine_index(engine);
	const int site = rte_site_index(pc);
	/* c6a0's mtlr is optional provenance only when this engine's very next
	 * observed site is c6a4. Carrying it across other work would falsely enrich
	 * a direct-entry route. A repeated c6a0 abandons then rearms. */
	if (ei >= 0 && g_rte_prelude[ei] && site != 1) {
		++g_rte.prelude_mismatch;
		g_rte_prelude[ei] = false;
	}
	if (site < 0) {
		/* A completed generic receipt belongs only to the newest open route and
		 * remains deliberately insufficient to pop it. */
		if (generic_consumed && pc == 0x6806c4c4u && opcode == 0x4c9a0020u) {
			RteWindow *newest = NULL;
			for (unsigned i = 0; i < kRteWindowCapacity; ++i)
				if (g_rte.windows[i].active &&
				    (!newest || g_rte.windows[i].sequence > newest->sequence))
					newest = &g_rte.windows[i];
			if (newest) newest->route |= RTE_ROUTE_GENERIC;
		}
		return;
	}
	if (opcode != rte_opcode((unsigned)site)) {
		if (site == 1 && ei >= 0 && g_rte_prelude[ei]) {
			++g_rte.prelude_mismatch;
			g_rte_prelude[ei] = false;
		}
		++g_rte.opcode_mismatch;
		return;
	}
	if (site == 0) {
		if (ei >= 0) { g_rte_prelude[ei] = true; ++g_rte.preludes[ei]; }
		return;
	}
	if (site == 1) {
		/* Live execution may enter directly at c6a4.  c6a0 therefore enriches
		 * this evidence window only when adjacent; it is not entry authority. */
		const bool has_prelude = ei >= 0 && g_rte_prelude[ei];
		if (ei < 0) { ++g_rte.orphan; return; }
		g_rte_prelude[ei] = false;
		for (unsigned i = 0; i < kRteWindowCapacity; ++i) {
			if (g_rte.windows[i].active && g_rte.windows[i].frame_r1 == a &&
			    g_rte.windows[i].epoch == g_stack_epoch.serial) {
				++g_rte.overlap;
				return;
			}
		}
		RteWindow *w = NULL;
		for (unsigned i = 0; i < kRteWindowCapacity; ++i)
			if (!g_rte.windows[i].active) { w = &g_rte.windows[i]; break; }
		if (!w) { ++g_rte.overflow; return; }
		*w = RteWindow(); w->active = true; w->arm_engine = (uint8_t)engine;
		w->frame_r1 = a; w->epoch = g_stack_epoch.serial;
		w->sequence = ++g_rte.next_sequence;
		w->context_key = g_nk_evidence_key;
		w->authority_context_key = g_nk_context_active_key;
		w->context_incarnation = g_nk_evidence_incarnation;
		if (has_prelude) w->route |= RTE_ROUTE_PRELUDE;
		w->retention = RTE_UNRETAINED;
		const bool context_live = !g_nk_context_typed_key ||
			g_nk_context_active_key == g_nk_context_typed_key;
		for (unsigned i = 0; context_live && i < g_exception_census.count; ++i) {
			const ExceptionEpochEntry &e = g_exception_census.entries[i];
			if (e.frame_r1 != a ||
			    (e.context_key && e.context_key != w->authority_context_key) ||
			    e.context_incarnation != g_nk_context_incarnation ||
			    e.authority_generation != g_current_bank.generation ||
			    e.authority_owner != g_current_bank.owner ||
			    e.authority_bank != (uint8_t)g_current_bank.current ||
			    g_current_bank.current == DR_BANK_UNKNOWN)
				continue;
			w->saved_pc = e.saved_pc;
			w->retention = (g_state.depth() && g_state.top().id == e.frame) ?
				RTE_RETAINED_TOP : RTE_RETAINED_NON_TOP;
			break;
		}
		++g_rte.opened[w->retention];
		return;
	}
	uint16_t bit = 0;
	switch (site) {
	case 2: bit = RTE_ROUTE_BLRL; break; case 3: bit = RTE_ROUTE_ADD4; break;
	case 4: bit = RTE_ROUTE_ADD8; break; case 5: bit = RTE_ROUTE_SR_CALL; break;
	case 6: bit = RTE_ROUTE_C3EC; break; case 7: bit = RTE_ROUTE_C3F0; break;
	case 8: bit = RTE_ROUTE_C3F4; break; case 9: bit = RTE_ROUTE_NO_CHANGE; break;
	case 10: bit = RTE_ROUTE_FETCH; break; case 11: bit = RTE_ROUTE_SUCCESSOR; break;
	}
	RteWindow *closing = NULL;
	if (site >= 2) {
		for (unsigned i = 0; i < kRteWindowCapacity; ++i) {
			RteWindow &candidate = g_rte.windows[i];
			if (!candidate.active || (site == 11 && !(candidate.route & RTE_ROUTE_FETCH)))
				continue;
			if (!closing || candidate.sequence > closing->sequence) closing = &candidate;
		}
		if (!closing) { ++g_rte.orphan; return; }
	}
	for (unsigned i = 0; i < kRteWindowCapacity; ++i) {
		RteWindow &w = g_rte.windows[i];
		if (!w.active) continue;
		if (&w != closing) continue;
		if (site == 10) {
			w.fetch_pc = a;
			if (w.retention != RTE_UNRETAINED && a != w.saved_pc)
				++g_rte.target_mismatch;
		} else if (site == 11) {
			if (!(w.route & RTE_ROUTE_FETCH) || a != w.fetch_pc) {
				++g_rte.successor_mismatch;
				continue;
			}
		}
		w.route |= bit;
		if (site != 11) continue;
		if (w.retention != RTE_UNRETAINED &&
		    (w.context_incarnation != g_nk_evidence_incarnation ||
		     (w.context_key && w.context_key != g_nk_evidence_key))) {
			++g_rte.context_mismatch;
			w.retention = RTE_UNRETAINED;
		}
		++g_rte.completed[w.retention];
		const int ai = ordinary_engine_index(w.arm_engine);
		if (ai >= 0 && ei >= 0) ++g_rte.engine[ai][ei];
		rte_signature_add(w);
		w.active = false;
	}
}

FrameClaim ordinary_bsr_claim()
{
	FrameClaim claim;
	if (g_current_bank.current == DR_BANK_UNKNOWN ||
	    !g_current_bank.ref[g_current_bank.current].is_known() ||
	    !g_current_bank.owner.valid() || g_current_bank.generation == 0)
		return claim;
	if (g_boundary_frame_serial == 0) return claim;
	const ProducerId target = ProducerId::from_producer(PRODUCER_BSR_TARGET);
	const ProducerId ret = ProducerId::from_producer(PRODUCER_BSR_RETURN);
	claim.id = FrameId::from_producer(0x68110000u + g_boundary_frame_serial++);
	claim.owner = g_current_bank.owner;
	claim.producer_generation = g_current_bank.generation;
	claim.current_stream = StreamRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.parent_stream = g_state.top().current_stream;
	claim.target = TargetRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.return_ref = ReturnRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, ret, claim.owner, claim.producer_generation);
	claim.stack = g_current_bank.ref[g_current_bank.current];
	return claim;
}

FrameClaim pc_relative_jsr_claim(uint32_t cursor)
{
	FrameClaim claim = ordinary_bsr_claim();
	if (!claim.stack.is_known()) return claim;
	const ProducerId target =
		ProducerId::from_producer(PRODUCER_PC_RELATIVE_JSR_TARGET);
	const ProducerId ret = ProducerId::from_producer(cursor == 0x5004219eu ?
		PRODUCER_PC_RELATIVE_JSR_RETURN_A : PRODUCER_PC_RELATIVE_JSR_RETURN_B);
	claim.current_stream = StreamRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.target = TargetRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.return_ref = ReturnRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, ret, claim.owner, claim.producer_generation);
	return claim;
}

FrameClaim ordinary_jsr_claim()
{
	FrameClaim claim;
	if (!g_ordinary_jsr.active || g_ordinary_jsr.expected != 7 ||
	    g_ordinary_jsr.target_base == 0 ||
	    g_current_bank.current == DR_BANK_UNKNOWN ||
	    !g_current_bank.ref[g_current_bank.current].is_known() ||
	    !g_current_bank.owner.valid() || g_current_bank.generation == 0 ||
	    g_boundary_frame_serial == 0)
		return claim;
	const ProducerId target = ProducerId::from_producer(PRODUCER_ORDINARY_JSR_TARGET);
	const ProducerId ret = ProducerId::from_producer(PRODUCER_ORDINARY_JSR_RETURN);
	claim.id = FrameId::from_producer(0x68110000u + g_boundary_frame_serial++);
	claim.owner = g_current_bank.owner;
	claim.producer_generation = g_current_bank.generation;
	claim.current_stream = StreamRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.parent_stream = g_state.top().current_stream;
	claim.target = TargetRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, target, claim.owner, claim.producer_generation);
	claim.return_ref = ReturnRef::known(StreamRealm::Effective,
		RefEncoding::RealmNative, ret, claim.owner, claim.producer_generation);
	claim.stack = g_current_bank.ref[g_current_bank.current];
	return claim;
}

const char *stack_epoch_state_name()
{
	switch (g_stack_epoch.state) {
	case STACK_EPOCH_UNESTABLISHED: return "UNESTABLISHED";
	case STACK_EPOCH_VALID:         return "VALID";
	case STACK_EPOCH_SUSPENDED:     return "SUSPENDED";
	case STACK_EPOCH_INVALID:       return "INVALID";
	}
	return "INVALID";
}

void stack_cursor_correlations_cancel(TargetDisposition disposition)
{
	g_exception_bank_receipt = false;
	if (g_exception_pending.active)
		exception_boundary_abort(true);
	g_bank_transfer.active = false;
	g_generic_sr_valid = false;
	/* A numeric cursor replacement breaks LINK/A5 and ordinary cell correlation,
	 * even though it does not change the selected bank's typed owner. */
	a6_alias_invalidate();
	g_a6_link_count = 0;
	g_activation = ActivationPending();
	g_activation_restore = ActivationRestorePending();
	if (g_a6_pending.kind != 0) {
		++g_a6_census.wrong_order;
		g_a6_pending = A6Pending();
	}
	if (g_a5.active) {
		++g_a5_census.foreign_pending;
		g_a5 = A5Temp();
	}
	if (g_ordinary_jsr.active) {
		g_ordinary_jsr.active = false;
		++g_ordinary_jsr.epoch_loss;
	}
	if (g_boundary_pending.active) {
		ordinary_boundary_abort();
		++g_boundary_census.epoch_loss;
	}
	for (unsigned i = 0; i < kRteWindowCapacity; ++i) {
		if (g_rte.windows[i].active &&
		    g_rte.windows[i].retention != RTE_UNRETAINED) {
			++g_rte.epoch_loss;
			g_rte.windows[i].active = false;
		}
	}
	if (g_r1_base.active) {
		g_r1_base.active = false;
		++g_r1_base.epoch_loss;
	}
	if (g_r1_relocation.active) {
		g_r1_relocation.active = false;
		g_r1_relocation.pending = false;
		++g_r1_relocation.epoch_loss;
	}
	ordinary_return_abandon();
	if (g_stack_epoch.state == STACK_EPOCH_VALID)
		ordinary_epoch_censor(
			disposition == TARGET_CENSORED_ROTATION ?
				g_ordinary_epoch.censored_rotation :
				g_ordinary_epoch.censored_invalidation,
			disposition);
}

void stack_cursor_correlations_invalidate()
{
	/* r1 is a cursor within the selected architectural bank. Rotate every
	 * receipt which names its numeric lifetime, but preserve the independently
	 * authenticated bank/owner ledger so handler-local cursor work cannot make
	 * a later RTE structurally unreachable. */
	stack_cursor_correlations_cancel(TARGET_CENSORED_ROTATION);
	if (g_stack_epoch.state == STACK_EPOCH_VALID) {
		++g_stack_epoch.serial;
		++g_stack_epoch.rotations;
	}
}

void stack_epoch_invalidate()
{
	authority_first_record(AUTH_FIRST_INVALIDATE, g_authority_current_pc,
		g_authority_current_opcode, g_authority_current_engine);
	/* Bank/owner loss shares the cursor-correlation cancellation, then revokes
	 * the typed ledger. Raw UNRETAINED RTE route evidence remains diagnostic. */
	stack_cursor_correlations_cancel(TARGET_CENSORED_INVALIDATION);
	current_bank_invalidate();
	/* Authority loss is not a successful guest return. Abort every short
	 * transaction we own, then atomically censor committed BoundaryState
	 * children and their correlation ledgers. Leaving generation-zero rows in
	 * place permanently filled the eight-frame LIFO and prevented a later
	 * authenticated context restore from repopulating it. */
	if (g_exception_pending.active) exception_boundary_abort(true);
	if (g_boundary_pending.active) ordinary_boundary_abort();
	if (g_exception_lifetime.rte_boundary.active) {
		g_state.abort_pending(g_exception_lifetime.rte_boundary.txn);
		g_exception_lifetime.rte_boundary = RteBoundaryPending();
		++g_exception_lifetime.rte_boundary_rejected;
	}
	if (g_exception_lifetime.aline_boundary_return.staged) {
		g_state.abort_pending(g_exception_lifetime.aline_boundary_return.txn);
		++g_exception_lifetime.aline_boundary_rejected;
	}
	g_exception_lifetime.aline_boundary_return = AlineBoundaryReturnPending();
	g_exception_lifetime.aline_boundary_slot = AlineBoundarySlotPending();
	BoundaryCensorReceipt censor;
	/* Repeated loss while the authoritative LIFO is already empty must not
	 * rotate its generation or inflate the censorship count. External evidence
	 * is still cleared below on every authenticated invalidation. */
	if (g_state.initialized() && g_state.depth() > 0) {
		if (boundary_ok(g_state.censor_committed(&censor))) {
			++g_stack_epoch.boundary_censors;
			g_stack_epoch.boundary_censored_frames += censor.depth_before;
		} else {
			++g_stack_epoch.boundary_censor_failures;
		}
	}
	g_exception_census.count = 0;
	for (unsigned i = 0; i < g_exception_lifetime.depth; ++i)
		g_exception_lifetime.frames[i] = ExceptionShadowFrame();
	g_exception_lifetime.depth = 0;
	for (unsigned i = 0; i < kExceptionRetireWindowCapacity; ++i) {
		if (g_exception_lifetime.windows[i].active)
			++g_exception_lifetime.retire_orphan;
		g_exception_lifetime.windows[i] = ExceptionRetireWindow();
	}
	if (g_stack_epoch.state == STACK_EPOCH_INVALID)
		++g_stack_epoch.repeated_invalidations;
	else
		++g_stack_epoch.invalidations;
	g_stack_epoch.state = STACK_EPOCH_INVALID;
}

static const uint32_t kR1RelocationPc[] = {
	0x680972f8u, 0x680633ccu, 0x680efeb0u, 0x680649f4u, 0x680613f4u
};
static const uint32_t kR1RelocationOpcode[] = {
	0x80210000u, 0x7c812378u, 0x80960000u, 0x7c240a14u, 0x9481fffcu
};
static const uint32_t kR1RelocationSuccessor[] = {
	0x680972fcu, 0x680633d0u, 0x680efeb4u, 0x680649f8u, 0x680613f8u
};
static const uint32_t kR1RelocationSuccessorOpcode[] = {
	0x4bfced88u, 0x4ca80020u, 0x4bf74b34u, 0x4ca80020u, 0x4ca80020u
};

/* Exact v02.27 grammar from the admitted post-plan image. This is deliberately
 * a path receipt, not a decoder: every instruction which carries the base
 * choice must arrive in order before the later stack relocation may inherit
 * the raw values. That prevents an alternate <2 MiB arm, or a coincidental D7
 * value, from being described as the normal BootGlobs-base path. */
static const uint32_t kR1BasePc[] = {
	0x68097170u, 0x68097174u,
	0x68060fc0u, 0x68060fc4u, 0x68060fc8u,
	0x68086438u, 0x6808643cu,
	0x68066440u, 0x68066444u, 0x68066448u, 0x6806644cu,
	0x68066450u, 0x68066454u, 0x68066458u, 0x6806645cu,
	0x680b2060u, 0x680b2064u, 0x680971e0u,
	0x68060fa4u, 0x68060fb4u, 0x68060fb8u
};
static const uint32_t kR1BaseOpcode[] = {
	0x7c96d82eu, 0x4bfc9e4cu,
	0xaf780002u, 0x7de40415u, 0x537d1b78u,
	0x7de47b78u, 0x4bfe0004u,
	0xaf780004u, 0x80d8fffcu, 0x537d1b78u, 0x7fa803a6u,
	0x7c862411u, 0xaf780002u, 0x7c862014u, 0x4ca80020u,
	0x3878000cu, 0x4bfb5e80u, 0xaf780004u,
	0x8098fffcu, 0x7de40415u, 0x4ca80020u
};
enum { kR1BaseSiteCount = sizeof(kR1BasePc) / sizeof(kR1BasePc[0]) };

bool r1_base_site(uint32_t pc)
{
	for (unsigned i = 0; i < kR1BaseSiteCount; ++i)
		if (pc == kR1BasePc[i]) return true;
	return false;
}

void r1_base_fail(uint64_t &counter)
{
	++counter;
	g_r1_base.active = false;
	stack_epoch_invalidate();
}

void r1_base_record(uint32_t pc, uint32_t a, uint32_t b, int engine)
{
	if (g_r1_base.evidence_count == kR1BaseEvidenceCapacity) {
		r1_base_fail(g_r1_base.overflow);
		return;
	}
	R1BaseEvidence &e = g_r1_base.evidence[g_r1_base.evidence_count++];
	e.pc = pc; e.a = a; e.b = b; e.engine = (uint8_t)engine;
}

void r1_base_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	if (!g_r1_base.active || !r1_base_site(pc)) return;
	const int ei = ordinary_engine_index(engine);
	if (ei < 0 || g_r1_base.expected >= kR1BaseSiteCount ||
	    pc != kR1BasePc[g_r1_base.expected]) {
		if (g_r1_base.expected == 17)
			r1_base_fail(g_r1_base.alternate_branch);
		else if (g_r1_base.expected == 1 || g_r1_base.expected == 4 ||
		         g_r1_base.expected == 6 || g_r1_base.expected == 16 ||
		         g_r1_base.expected == 20)
			r1_base_fail(g_r1_base.missing_successor);
		else
			r1_base_fail(g_r1_base.wrong_order);
		return;
	}
	if (opcode != kR1BaseOpcode[g_r1_base.expected]) {
		r1_base_fail(g_r1_base.wrong_opcode);
		return;
	}
	bool value_ok = true;
	switch (g_r1_base.expected) {
	case 0:  value_ok = opb == 4u; break;
	case 1:  value_ok = opa >= 0x00200000u; break;
	case 3:  value_ok = opa == g_r1_base.ram_size; break;
	case 4:  value_ok = opa == g_r1_base.ram_size; break;
	case 5:  value_ok = opb == g_r1_base.ram_size; break;
	case 6:  value_ok = opa == g_r1_base.ram_size; break;
	case 11: value_ok = opa == 0x00200000u; break;
	case 16: value_ok = opa == 0x5000063eu; break;
	case 19: value_ok = opa == 0x00180000u; break;
	case 20: value_ok = opa == 0x00180000u; break;
	default: break;
	}
	if (!value_ok) {
		r1_base_fail(g_r1_base.wrong_value);
		return;
	}
	if (g_r1_base.expected == 1)
		g_r1_base.ram_size = opa;
	if (g_r1_base.expected == 0 || g_r1_base.expected == 4 ||
	    g_r1_base.expected == 6 || g_r1_base.expected == 11 ||
	    g_r1_base.expected == 16 || g_r1_base.expected == 17 ||
	    g_r1_base.expected == 18 ||
	    g_r1_base.expected == 20)
		r1_base_record(pc, opa, opb, ei);
	if (!g_r1_base.active) return;
	++g_r1_base.expected;
	if (g_r1_base.expected == kR1BaseSiteCount) {
		g_r1_base.complete = true;
		++g_r1_base.completed;
		++g_r1_base.engine[g_r1_base.arm_engine][ei];
		g_r1_base.active = false;
	}
}

bool r1_relocation_site(uint32_t pc)
{
	if (r1_base_site(pc)) return true;
	for (unsigned i = 0; i < 5; ++i)
		if (pc == kR1RelocationPc[i] || pc == kR1RelocationSuccessor[i])
			return true;
	return false;
}

void r1_relocation_fail(uint64_t &counter)
{
	++counter;
	g_r1_relocation.active = false;
	g_r1_relocation.pending = false;
	stack_epoch_invalidate();
}

/* This is an exact v02.27 path receipt, not a general r1 data-flow model. Each
 * instruction is paired with its unique successor so pre/post values cannot be
 * confused, and the provenance load retains raw r22 beside its loaded r4. */
void r1_relocation_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	if (!g_r1_relocation.active)
		return;
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) {
		r1_relocation_fail(g_r1_relocation.wrong_order);
		return;
	}
	if (g_r1_relocation.pending) {
		const unsigned i = g_r1_relocation.pending_step;
		if (pc != kR1RelocationSuccessor[i]) {
			r1_relocation_fail(g_r1_relocation.missing_successor);
			return;
		}
		if (opcode != kR1RelocationSuccessorOpcode[i]) {
			r1_relocation_fail(g_r1_relocation.wrong_opcode);
			return;
		}
		g_r1_relocation.steps[i].post = opa;
		g_r1_relocation.pending = false;
		++g_r1_relocation.expected;
		if (i == 4) {
			/* stwu's unique successor observes the new r1. Require the
			 * architectural destination before attaching that raw value to the
			 * one entry which armed this exact compound. */
			if (opa != g_r1_relocation.steps[i].pre_b - 4u) {
				r1_relocation_fail(g_r1_relocation.wrong_destination);
				return;
			}
			if (g_r1_relocation.entry_index >= g_ordinary_epoch.count) {
				r1_relocation_fail(g_r1_relocation.stale_entry);
				return;
			}
			OrdinaryEpochEntry &entry =
				g_ordinary_epoch.entries[g_r1_relocation.entry_index];
			if (entry.state != 1 || entry.epoch != g_r1_relocation.entry_epoch ||
			    entry.epoch != g_stack_epoch.serial ||
			    entry.saved_r24 != 0x5000011eu) {
				r1_relocation_fail(g_r1_relocation.stale_entry);
				return;
			}
			for (unsigned j = 0; j < g_ordinary_epoch.count; ++j) {
				const OrdinaryEpochEntry &other = g_ordinary_epoch.entries[j];
				if (j != g_r1_relocation.entry_index && other.state == 1 &&
				    other.epoch == entry.epoch &&
				    (other.cell == opa ||
				     (other.relocated_valid && other.relocated_cell == opa))) {
					r1_relocation_fail(g_r1_relocation.alias_conflict);
					return;
				}
			}
			if (entry.relocated_valid && entry.relocated_cell != opa) {
				r1_relocation_fail(g_r1_relocation.alias_conflict);
				return;
			}
			entry.relocated_cell = opa;
			entry.relocated_valid = 1;
		}
		return;
	}
	if (g_r1_relocation.expected >= 5)
		return;
	const unsigned i = g_r1_relocation.expected;
	if (pc != kR1RelocationPc[i]) {
		bool reset_site = false;
		for (unsigned j = 0; j < kStackTransitionAdapterCount; ++j)
			if (kStackTransitionAdapters[j].pc == pc &&
			    kStackTransitionAdapters[j].policy == 3)
				reset_site = true;
		if (!reset_site && stack_transition_pc_is_pinned(pc) &&
		    pc != 0x680a73a8u && pc != 0x680a73acu &&
		    !ordinary_epoch_site(pc) && !ordinary_epoch_aline_site(pc))
			r1_relocation_fail(g_r1_relocation.unexpected_writer);
		return;
	}
	if (i == 1 && !g_r1_base.complete) {
		r1_relocation_fail(g_r1_relocation.wrong_order);
		return;
	}
	if (opcode != kR1RelocationOpcode[i]) {
		r1_relocation_fail(g_r1_relocation.wrong_opcode);
		return;
	}
	if (i >= kR1RelocationCapacity) {
		r1_relocation_fail(g_r1_relocation.overflow);
		return;
	}
	R1RelocationStep &step = g_r1_relocation.steps[i];
	step.pc = pc;
	step.pre_a = opa;
	step.pre_b = opb;
	step.engine = (uint8_t)ei;
	g_r1_relocation.pending = true;
	g_r1_relocation.pending_step = (uint8_t)i;
}

void stack_epoch_open_from_reset()
{
	/* c414 can execute before the cold-reset grammar completes. Its retained SR
	 * is scoped to the old epoch; carrying it across reset makes the next real
	 * c414 look contradictory and destroys the freshly established authority. */
	g_generic_sr_valid = false;
	g_generic_step = 0;
	if (g_ordinary_jsr.active) {
		g_ordinary_jsr.active = false;
		++g_ordinary_jsr.epoch_loss;
	}
	if (g_boundary_pending.active) {
		ordinary_boundary_abort();
		++g_boundary_census.epoch_loss;
	}
	current_bank_invalidate();
	/* A reset compound starts a different private observation epoch. An armed
	 * relocation cannot cross it, even if every later numeric value happens to
	 * match; retire the correlation before rotating the epoch. */
	if (g_r1_relocation.active) {
		g_r1_relocation.active = false;
		g_r1_relocation.pending = false;
		++g_r1_relocation.epoch_loss;
	}
	if (g_r1_base.active) {
		g_r1_base.active = false;
		++g_r1_base.epoch_loss;
	}
	if (g_stack_epoch.state == STACK_EPOCH_VALID) {
		ordinary_epoch_censor(g_ordinary_epoch.censored_rotation,
			TARGET_CENSORED_ROTATION);
		++g_stack_epoch.rotations;
	} else
		++g_stack_epoch.opens;
	++g_stack_epoch.serial;
	g_stack_epoch.state = STACK_EPOCH_VALID;
	authority_first_record(AUTH_FIRST_RESET, g_authority_current_pc,
		g_authority_current_opcode, g_authority_current_engine);
}

bool ordinary_epoch_site(uint32_t pc)
{
	return pc == 0x68067d24u || pc == 0x68067d74u || pc == 0x68067d78u ||
		pc == 0x68067e28u || pc == 0x68067e54u ||
		pc == 0x68067e88u || pc == 0x680684a8u ||
		pc == 0x680a73a8u || pc == 0x680a73acu;
}

int ordinary_epoch_push_site(uint32_t pc)
{
	static const uint32_t pcs[kOrdinaryPushSiteCount] = {
		0x68067d24u, 0x68067d74u, 0x68067e28u,
		0x68067e54u, 0x68067e88u, 0x680684a8u
	};
	for (unsigned i = 0; i < kOrdinaryPushSiteCount; ++i)
		if (pc == pcs[i]) return (int)i;
	return -1;
}

bool ordinary_epoch_aline_site(uint32_t pc)
{
	return pc == 0x68069758u || pc == 0x68069560u ||
		pc == 0x68069634u || pc == 0x680696b8u;
}

bool ordinary_jsr_site(uint32_t pc)
{
	return pc >= 0x68067e0cu && pc <= 0x68067e2cu &&
		((pc - 0x68067e0cu) & 3u) == 0;
}

bool ordinary_epoch_aline_opcode(uint32_t pc, uint32_t opcode)
{
	if (pc == 0x68069758u || pc == 0x68069560u)
		return opcode == 0x9481fffcu;
	if (pc == 0x68069634u)
		return opcode == 0x90810018u;
	return pc == 0x680696b8u && opcode == 0x9081001cu;
}

bool ordinary_epoch_opcode(uint32_t pc, uint32_t opcode)
{
	if (pc == 0x68067d78u)
		return opcode == 0x7f78daeeu;
	if (pc == 0x680a73acu)
		return opcode == 0x4bfc09f4u;
	return (pc == 0x680a73a8u) ? opcode == 0x83010000u :
		ordinary_epoch_site(pc) && opcode == 0x9701fffcu;
}

bool ordinary_boundary_stage_call(OrdinaryEpochEntry &entry, int engine,
	uint32_t pre_r1, bool ordinary_jsr = false, const FrameClaim *provided = NULL)
{
	if (g_boundary_pending.active || g_state.has_pending()) {
		++g_boundary_census.overlap;
		ordinary_boundary_abort();
		return false;
	}
	FrameClaim claim = provided ? *provided :
		(ordinary_jsr ? ordinary_jsr_claim() : ordinary_bsr_claim());
	if (!claim.stack.is_known()) {
		++g_boundary_census.unknown_bank;
		return false;
	}
	TxnId id;
	BoundaryStatus s = g_state.stage_control_transfer(claim, &id);
	if (!boundary_ok(s)) { ++g_boundary_census.stage_failed; return false; }
	if (!boundary_ok(g_state.validate(id))) {
		++g_boundary_census.validate_failed;
		g_state.abort_pending(id);
		return false;
	}
	g_boundary_pending.active = true;
	g_boundary_pending.kind = ORDINARY_BOUNDARY_CALL;
	g_boundary_pending.txn = id;
	g_boundary_pending.return_ref = claim.return_ref;
	g_boundary_pending.epoch = entry.epoch;
	g_boundary_pending.entry_index = (uint16_t)(&entry - g_ordinary_epoch.entries);
	g_boundary_pending.pre_r1 = pre_r1;
	g_boundary_pending.saved_r24 = entry.saved_r24;
	g_boundary_pending.successor_pc = ordinary_jsr ? 0x68067e2cu : 0x68067d78u;
	g_boundary_pending.successor_opcode = ordinary_jsr ? 0x3b030002u : 0x7f78daeeu;
	g_boundary_pending.engine = (uint8_t)engine;
	++g_boundary_census.call_staged;
	return true;
}

void ordinary_boundary_finish_call(uint32_t pc, uint32_t opcode, int engine)
{
	if (!g_boundary_pending.active ||
	    g_boundary_pending.kind != ORDINARY_BOUNDARY_CALL) return;
	if (pc != g_boundary_pending.successor_pc ||
	    opcode != g_boundary_pending.successor_opcode ||
	    g_boundary_pending.epoch != g_stack_epoch.serial ||
	    g_boundary_pending.entry_index >= g_ordinary_epoch.count) {
		++g_boundary_census.wrong_successor;
		ordinary_boundary_abort();
		stack_epoch_invalidate();
		return;
	}
	OrdinaryEpochEntry &entry =
		g_ordinary_epoch.entries[g_boundary_pending.entry_index];
	if (entry.state != 1 || entry.saved_r24 != g_boundary_pending.saved_r24) {
		++g_boundary_census.stale;
		ordinary_boundary_abort();
		stack_epoch_invalidate();
		return;
	}
	if (!boundary_ok(g_state.mark_operated(g_boundary_pending.txn))) {
		++g_boundary_census.mark_failed; ordinary_boundary_abort(); return;
	}
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.commit(g_boundary_pending.txn, &receipt)) ||
	    receipt.effect != TxnEffect::PushFrame ||
	    receipt.frame_kind != FrameKind::Call68k) {
		++g_boundary_census.commit_failed; ordinary_boundary_abort(); return;
	}
	entry.boundary_frame = receipt.frame;
	entry.boundary_return = g_boundary_pending.return_ref;
	entry.boundary_committed = 1;
	if (pc == 0x68067d78u && entry.activation_candidate &&
	    entry.evidence_route == 2)
		++g_activation_owner.admitted_committed;
	if (pc == 0x68067e2cu) {
		const int ei = ordinary_engine_index(engine);
		if (ei >= 0) ++g_ordinary_jsr.engine_pair[g_ordinary_jsr.engine][ei];
		++g_ordinary_jsr.completed;
		++g_ordinary_jsr.route_completed[g_ordinary_jsr.route];
		g_ordinary_jsr.active = false;
	}
	g_boundary_pending = OrdinaryBoundaryPending();
	++g_boundary_census.call_committed;
}

bool ordinary_boundary_stage_return(OrdinaryEpochEntry &entry, int engine,
	uint32_t r1)
{
	if (!entry.boundary_committed) return true;
	if (g_boundary_pending.active || g_state.has_pending() ||
	    g_state.top().id != entry.boundary_frame ||
	    g_state.top().kind != FrameKind::Call68k) {
		++g_boundary_census.overlap;
		ordinary_boundary_abort();
		return false;
	}
	TxnId id;
	BoundaryStatus s = g_state.stage_return(entry.boundary_frame,
		FrameKind::Call68k, entry.boundary_return, &id);
	if (!boundary_ok(s)) { ++g_boundary_census.stage_failed; return false; }
	if (!boundary_ok(g_state.validate(id))) {
		++g_boundary_census.validate_failed; g_state.abort_pending(id); return false;
	}
	g_boundary_pending.active = true;
	g_boundary_pending.kind = ORDINARY_BOUNDARY_RETURN;
	g_boundary_pending.txn = id;
	g_boundary_pending.epoch = entry.epoch;
	g_boundary_pending.entry_index = (uint16_t)(&entry - g_ordinary_epoch.entries);
	g_boundary_pending.pre_r1 = r1;
	g_boundary_pending.saved_r24 = entry.saved_r24;
	g_boundary_pending.engine = (uint8_t)engine;
	++g_boundary_census.return_staged;
	return true;
}

bool ordinary_boundary_finish_return(int match, int successor_engine,
	uint32_t returned_r24, uint32_t r1)
{
	if (match < 0 || !g_ordinary_epoch.entries[match].boundary_committed)
		return true;
	if (!g_boundary_pending.active ||
	    g_boundary_pending.kind != ORDINARY_BOUNDARY_RETURN ||
	    g_boundary_pending.entry_index != (uint16_t)match ||
	    g_boundary_pending.epoch != g_stack_epoch.serial ||
	    g_boundary_pending.pre_r1 != r1) {
		++g_boundary_census.wrong_successor;
		ordinary_boundary_abort();
		return false;
	}
	if (returned_r24 != g_boundary_pending.saved_r24) {
		++g_boundary_census.wrong_continuation;
		ordinary_boundary_abort();
		return false;
	}
	if (g_state.top().id != g_ordinary_epoch.entries[match].boundary_frame) {
		++g_boundary_census.stale; ordinary_boundary_abort(); return false;
	}
	if (!boundary_ok(g_state.mark_operated(g_boundary_pending.txn))) {
		++g_boundary_census.mark_failed; ordinary_boundary_abort(); return false;
	}
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.commit(g_boundary_pending.txn, &receipt)) ||
	    receipt.effect != TxnEffect::PopFrame ||
	    receipt.frame != g_ordinary_epoch.entries[match].boundary_frame) {
		++g_boundary_census.commit_failed; ordinary_boundary_abort(); return false;
	}
	g_boundary_pending = OrdinaryBoundaryPending();
	++g_boundary_census.return_committed;
	++g_boundary_census.engine[g_ordinary_epoch.entries[match].push_engine]
		[successor_engine];
	return true;
}

OrdinaryReceipt *ordinary_epoch_receipt(OrdinaryReceiptKind kind, int return_engine,
	uint32_t cell, uint64_t event_sequence)
{
	/* Exceptional receipts are deliberately process-bounded: silently dropping
	 * the 33rd anomaly makes the report inconclusive. Capacity is diagnostic loss,
	 * however, and is not evidence that the independently typed bank went stale. */
	if (g_ordinary_epoch.receipt_count == kOrdinaryReceiptCapacity) {
		++g_ordinary_epoch.receipt_overflow;
		return NULL;
	}
	OrdinaryReceipt &receipt =
		g_ordinary_epoch.receipts[g_ordinary_epoch.receipt_count++];
	memset(&receipt, 0, sizeof(receipt));
	receipt.epoch = g_stack_epoch.serial;
	receipt.event_sequence = event_sequence;
	receipt.cell = cell;
	receipt.kind = (uint8_t)kind;
	receipt.return_engine = (uint8_t)return_engine;
	receipt.successor_engine = 0xffu;
	receipt.match_site = 0xffu;
	receipt.match_engine = 0xffu;
	for (unsigned i = 0; i < g_ordinary_epoch.count; ++i) {
		const OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[i];
		if (entry.state == 1 && entry.epoch == g_stack_epoch.serial)
			++receipt.active[entry.push_site][entry.push_engine];
	}
	return &receipt;
}

void generic_jsr_evidence_reject()
{
	if (g_activation_owner.jsr.active) ++g_activation_owner.jsr_rejected;
	g_activation_owner.jsr = GenericJsrEvidencePending();
}

/* This mirrors the exact shared-JSR instruction grammar for every producer.
 * It is intentionally a parallel, authority-free observer: malformed or
 * incomplete evidence is dropped locally and can never invalidate the stack
 * epoch or alter the authoritative retained-producer path below. */
void generic_jsr_evidence_observe(int ei, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	static const uint32_t pcs[] = { 0x68067e0cu, 0x68067e10u,
		0x68067e14u, 0x68067e18u, 0x68067e1cu, 0x68067e20u,
		0x68067e24u, 0x68067e28u, 0x68067e2cu };
	static const uint32_t ops[] = { 0x3b180002u, 0xab630000u,
		0x507da2d6u, 0x537d1b78u, 0x7ee903a6u, 0x7fa803a6u,
		0xab630002u, 0x9701fffcu, 0x3b030002u };
	if (pc == pcs[0]) {
		if (opcode != ops[0]) { generic_jsr_evidence_reject(); return; }
		if (g_activation_owner.jsr.active) {
			if (g_activation_owner.jsr.expected == 1 &&
			    g_activation_owner.jsr.producer == opa &&
			    g_activation_owner.jsr.epoch == g_stack_epoch.serial)
				return;
			generic_jsr_evidence_reject();
		}
		g_activation_owner.jsr = GenericJsrEvidencePending();
		GenericJsrEvidencePending &p = g_activation_owner.jsr;
		p.active = true; p.expected = 1; p.engine = (uint8_t)ei;
		p.entry_index = 0xffffu; p.producer = opa;
		p.epoch = g_stack_epoch.serial;
		p.context_key = g_nk_context_active_key;
		p.context_incarnation = g_nk_context_incarnation;
		p.parent_present = g_state.depth() != 0;
		p.parent_kind = p.parent_present ? (uint8_t)g_state.top().kind : 0xffu;
		++g_activation_owner.jsr_started;
		return;
	}
	GenericJsrEvidencePending &p = g_activation_owner.jsr;
	if (!p.active) return;
	unsigned i = p.expected;
	if (i >= 9 || pc != pcs[i] || opcode != ops[i] ||
	    (i < 8 && p.engine != (uint8_t)ei) ||
	    p.epoch != g_stack_epoch.serial) {
		generic_jsr_evidence_reject();
		return;
	}
	if ((i == 1 && opa == 0) || (i == 2 && opa != p.target_base) ||
	    (i == 6 && opa != p.target_base)) {
		generic_jsr_evidence_reject();
		return;
	}
	if (i == 1) p.target_base = opa;
	if (i == 7) {
		p.continuation = opa;
		p.cell = opb - 4u;
	}
	++p.expected;
	if (i == 8) {
		if (p.entry_index < g_ordinary_epoch.count) {
			OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[p.entry_index];
			if (entry.sequence == p.entry_sequence && entry.cell == p.cell &&
			    entry.saved_r24 == p.continuation) {
				entry.evidence_jsr_complete = 1;
				entry.evidence_jsr_commit_engine = (uint8_t)ei;
				++g_activation_owner.jsr_completed;
			} else ++g_activation_owner.jsr_rejected;
		} else ++g_activation_owner.jsr_rejected;
		p = GenericJsrEvidencePending();
	}
}

void generic_jsr_evidence_bind(OrdinaryEpochEntry &entry)
{
	GenericJsrEvidencePending &p = g_activation_owner.jsr;
	if (!p.active || p.expected != 8 || p.epoch != entry.epoch ||
	    p.cell != entry.cell || p.continuation != entry.saved_r24)
		return;
	p.entry_index = (uint16_t)(&entry - g_ordinary_epoch.entries);
	p.entry_sequence = entry.sequence;
	entry.evidence_jsr_producer = p.producer;
	entry.evidence_jsr_target_base = p.target_base;
	entry.evidence_context_key = p.context_key;
	entry.evidence_jsr_sequence = entry.sequence;
	entry.evidence_context_incarnation = p.context_incarnation;
	entry.evidence_parent_kind = p.parent_kind;
	entry.evidence_parent_present = p.parent_present;
	entry.evidence_jsr_engine = p.engine;
	entry.evidence_route = 1;
}

bool pc_relative_jsr_evidence_site(uint32_t pc)
{
	/* v02.27 DR disassembly pins d70 as 3b180002 (addi r24,r24,2).
	 * It is exported explicitly below rather than added to the generated r1
	 * writer table: this instruction writes r24 and must not be misclassified
	 * as stack-bank mutation merely to make the evidence hook live. */
	return pc == 0x68067d70u || pc == 0x68067d74u || pc == 0x68067d78u;
}

void pc_relative_jsr_evidence_reject()
{
	if (g_activation_owner.pc_relative_jsr.active)
		++g_activation_owner.pc_relative_jsr_rejected;
	g_activation_owner.pc_relative_jsr = PcRelativeJsrEvidencePending();
}

bool pc_relative_jsr_variant(uint32_t producer)
{
	/* These are DR prefetch cursors, not the 68k instruction leaders. */
	return producer == 0x5004219eu || producer == 0x50042a2cu;
}

/* d70 observes r24 before addi produces the PC-relative JSR continuation. The exact
 * push and successor complete an evidence receipt for every producer; unlike
 * the retained StartInit route, this census never stages BoundaryState. */
void pc_relative_jsr_evidence_observe(int ei, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	PcRelativeJsrEvidencePending &p = g_activation_owner.pc_relative_jsr;
	if (pc == 0x68067d70u) {
		if (opcode != 0x3b180002u) {
			if (p.active) pc_relative_jsr_evidence_reject();
			else ++g_activation_owner.pc_relative_jsr_rejected;
			return;
		}
		if (p.active) {
			if (p.expected == 1 && p.producer == opa &&
			    p.epoch == g_stack_epoch.serial) return;
			if (p.expected == 1) {
				++g_activation_owner.pc_relative_jsr_alternate;
				p = PcRelativeJsrEvidencePending();
			} else pc_relative_jsr_evidence_reject();
		}
		p = PcRelativeJsrEvidencePending();
		p.active = true; p.expected = 1; p.engine = (uint8_t)ei;
		p.entry_index = 0xffffu; p.producer = opa;
		p.continuation = opa + 2u; p.epoch = g_stack_epoch.serial;
		p.context_key = g_nk_context_active_key;
		p.context_incarnation = g_nk_context_incarnation;
		p.parent_present = g_state.depth() != 0;
		p.parent_kind = p.parent_present ? (uint8_t)g_state.top().kind : 0xffu;
		if (p.parent_present) p.parent_frame = g_state.top().id;
		p.bank = (uint8_t)g_current_bank.current;
		p.owner = g_current_bank.owner;
		p.bank_generation = g_current_bank.generation;
		if (g_current_bank.current != DR_BANK_UNKNOWN)
			p.stack = g_current_bank.ref[g_current_bank.current];
		if (pc_relative_jsr_variant(opa)) {
			p.admission_eligible = p.parent_present &&
				g_stack_epoch.state == STACK_EPOCH_VALID &&
				g_state.top().kind == FrameKind::Exception68k &&
				g_current_bank.current == DR_BANK_ISP && p.stack.is_known() &&
				p.owner.valid() && p.bank_generation != 0;
		}
		++g_activation_owner.pc_relative_jsr_started;
		return;
	}
	if (!p.active) return;
	if (p.expected == 1 &&
	    (pc != 0x68067d74u || opcode != 0x9701fffcu ||
	     p.engine != (uint8_t)ei || p.epoch != g_stack_epoch.serial ||
	     opa != p.continuation)) {
		++g_activation_owner.pc_relative_jsr_alternate;
		p = PcRelativeJsrEvidencePending();
		return;
	}
	if (pc == 0x68067d74u) {
		if (p.admission_eligible &&
		    (g_stack_epoch.state != STACK_EPOCH_VALID ||
		     g_state.has_pending() || g_state.top().id != p.parent_frame ||
		     g_state.top().kind != FrameKind::Exception68k ||
		     g_nk_context_active_key != p.context_key ||
		     g_nk_context_incarnation != p.context_incarnation ||
		     g_current_bank.current != (DrStackBank)p.bank ||
		     g_current_bank.owner != p.owner ||
		     g_current_bank.generation != p.bank_generation ||
		     !g_current_bank.ref[g_current_bank.current].same_claim(p.stack))) {
			p.admission_eligible = false;
		}
		p.cell = opb - 4u;
		p.expected = 2;
		return;
	}
	if (pc != 0x68067d78u || p.expected != 2 ||
	    p.engine != (uint8_t)ei ||
	    p.epoch != g_stack_epoch.serial || opcode != 0x7f78daeeu ||
	    (p.authority_staged &&
	     (g_state.top().id != p.parent_frame ||
	      g_state.top().kind != FrameKind::Exception68k ||
	      g_nk_context_active_key != p.context_key ||
	      g_nk_context_incarnation != p.context_incarnation ||
	      g_current_bank.current != (DrStackBank)p.bank ||
	      g_current_bank.owner != p.owner ||
	      g_current_bank.generation != p.bank_generation ||
	      !g_current_bank.ref[g_current_bank.current].same_claim(p.stack)))) {
		if (p.authority_staged) {
			ordinary_boundary_abort();
			++g_activation_owner.admitted_rejected;
		}
		pc_relative_jsr_evidence_reject();
		return;
	}
	if (p.entry_index < g_ordinary_epoch.count) {
		OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[p.entry_index];
		if (entry.sequence == p.entry_sequence && entry.cell == p.cell &&
		    entry.saved_r24 == p.continuation) {
			entry.evidence_jsr_complete = 1;
			entry.evidence_jsr_commit_engine = (uint8_t)ei;
			++g_activation_owner.pc_relative_jsr_completed;
		} else {
			if (p.authority_staged) {
				ordinary_boundary_abort();
				entry.activation_candidate = 0;
				++g_activation_owner.admitted_rejected;
				++g_activation_owner.pc_relative_jsr_rejected;
			} else {
				++g_activation_owner.pc_relative_jsr_untracked;
			}
		}
	} else {
		if (p.authority_staged) {
			ordinary_boundary_abort();
			++g_activation_owner.admitted_rejected;
			++g_activation_owner.pc_relative_jsr_rejected;
		} else {
			++g_activation_owner.pc_relative_jsr_untracked;
		}
	}
	p = PcRelativeJsrEvidencePending();
}

void pc_relative_jsr_evidence_bind(OrdinaryEpochEntry &entry)
{
	PcRelativeJsrEvidencePending &p = g_activation_owner.pc_relative_jsr;
	if (!p.active || p.expected != 2 || p.epoch != entry.epoch ||
	    p.cell != entry.cell || p.continuation != entry.saved_r24)
		return;
	p.entry_index = (uint16_t)(&entry - g_ordinary_epoch.entries);
	p.entry_sequence = entry.sequence;
	entry.evidence_jsr_producer = p.producer;
	entry.evidence_jsr_target_base = 0;
	entry.evidence_context_key = p.context_key;
	entry.evidence_jsr_sequence = entry.sequence;
	entry.evidence_context_incarnation = p.context_incarnation;
	entry.evidence_parent_kind = p.parent_kind;
	entry.evidence_parent_present = p.parent_present;
	entry.evidence_jsr_engine = p.engine;
	entry.evidence_route = 2;
	if (p.admission_eligible) {
		entry.activation_candidate = 1;
		FrameClaim claim = pc_relative_jsr_claim(p.producer);
		if (!ordinary_boundary_stage_call(entry, entry.push_engine,
		    entry.cell + 4u, false, &claim)) {
			entry.activation_candidate = 0;
			p.admission_eligible = false;
		} else {
			p.authority_staged = true;
			++g_activation_owner.admitted_started;
		}
	}
}

/* The cell is an opcode-named comparison token only. Epoch plus cell equality
 * measures one observed lifetime; it never turns the numeric address into
 * stack identity, ownership, realm, returnability, or access authority. */
void ordinary_epoch_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	const bool jsr_site = ordinary_jsr_site(pc);
	const bool pc_relative_jsr_site = pc_relative_jsr_evidence_site(pc);
	if (!ordinary_epoch_site(pc) && !ordinary_epoch_aline_site(pc) && !jsr_site &&
	    !pc_relative_jsr_site)
		return;
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) {
		++g_ordinary_epoch.invalid_engine;
		stack_epoch_invalidate();
		return;
	}
	if (jsr_site)
		generic_jsr_evidence_observe(ei, pc, opcode, opa, opb);
	if (pc_relative_jsr_site)
		pc_relative_jsr_evidence_observe(ei, pc, opcode, opa, opb);
	if (pc == 0x68067d70u)
		return;
	if (pc == 0x68067e0cu) {
		if (opcode != 0x3b180002u) {
			++g_ordinary_jsr.wrong_opcode;
			stack_epoch_invalidate();
			return;
		}
		if (g_ordinary_jsr.active) {
			if (g_ordinary_jsr.expected == 1 && opa == g_ordinary_jsr.producer &&
			    g_ordinary_jsr.epoch == g_stack_epoch.serial) {
				++g_boundary_census.retries;
				return;
			}
			++g_ordinary_jsr.overlap;
			stack_epoch_invalidate();
			return;
		}
		const bool baseline = opa == 0x50066592u;
		const bool inner = opa == 0x50008b30u;
		if (!baseline && !inner)
			return; /* another generic JSR population remains evidence-only */
		if (g_stack_epoch.state != STACK_EPOCH_VALID) {
			++g_ordinary_jsr.wrong_value;
			return;
		}
		g_ordinary_jsr.active = true;
		g_ordinary_jsr.expected = 1;
		g_ordinary_jsr.engine = (uint8_t)ei;
		g_ordinary_jsr.route = baseline ? ORDINARY_JSR_ROUTE_BASELINE :
			ORDINARY_JSR_ROUTE_INNER_ACTIVATION;
		g_ordinary_jsr.producer = opa;
		g_ordinary_jsr.target_base = 0;
		g_ordinary_jsr.expected_target = baseline ? 0u : 0x50092060u;
		g_ordinary_jsr.continuation = baseline ? 0x50066594u : 0x50008b32u;
		g_ordinary_jsr.parent_frame = g_state.top().id;
		if (inner && g_state.top().kind != FrameKind::Exception68k) {
			++g_ordinary_jsr.wrong_value;
			g_ordinary_jsr.active = false;
			return;
		}
		g_ordinary_jsr.epoch = g_stack_epoch.serial;
		++g_ordinary_jsr.armed;
		++g_ordinary_jsr.route_armed[g_ordinary_jsr.route];
		return;
	}
	if (pc == 0x68067e10u || pc == 0x68067e24u) {
		const uint8_t expected = pc == 0x68067e10u ? 1 : 6;
		const uint32_t expected_opcode = pc == 0x68067e10u ?
			0xab630000u : 0xab630002u;
		if (!g_ordinary_jsr.active)
			return;
		if (g_ordinary_jsr.expected != expected ||
		    g_ordinary_jsr.epoch != g_stack_epoch.serial) {
			++g_ordinary_jsr.wrong_order;
			stack_epoch_invalidate();
			return;
		}
		if (opcode != expected_opcode) {
			++g_ordinary_jsr.wrong_opcode;
			stack_epoch_invalidate();
			return;
		}
		if (opa == 0 ||
		    (expected == 1 && g_ordinary_jsr.expected_target != 0 &&
		     opa != g_ordinary_jsr.expected_target) ||
		    (expected == 6 && opa != g_ordinary_jsr.target_base)) {
			++g_ordinary_jsr.wrong_value;
			stack_epoch_invalidate();
			return;
		}
		if (expected == 1) g_ordinary_jsr.target_base = opa;
		++g_ordinary_jsr.expected;
		return;
	}
	if (pc >= 0x68067e14u && pc <= 0x68067e20u) {
		static const uint32_t pcs[] = { 0x68067e14u, 0x68067e18u,
			0x68067e1cu, 0x68067e20u };
		static const uint32_t ops[] = { 0x507da2d6u, 0x537d1b78u,
			0x7ee903a6u, 0x7fa803a6u };
		const unsigned i = (pc - 0x68067e14u) / 4u;
		if (!g_ordinary_jsr.active)
			return;
		if (i >= 4 || pc != pcs[i] || g_ordinary_jsr.expected != i + 2 ||
		    g_ordinary_jsr.epoch != g_stack_epoch.serial) {
			++g_ordinary_jsr.wrong_order;
			stack_epoch_invalidate();
			return;
		}
		if (opcode != ops[i]) {
			++g_ordinary_jsr.wrong_opcode;
			stack_epoch_invalidate();
			return;
		}
		/* e14 explicitly reuses the target-object base. The other operands are
		 * retained only as opcode-named evidence; their produced values are not
		 * available at these pre-operation hooks and are never guessed. */
		if (pc == 0x68067e14u && opa != g_ordinary_jsr.target_base) {
			++g_ordinary_jsr.wrong_value;
			stack_epoch_invalidate();
			return;
		}
		++g_ordinary_jsr.expected;
		return;
	}
	if (pc == 0x68067d78u || pc == 0x68067e2cu) {
		ordinary_boundary_finish_call(pc, opcode, engine);
		return;
	}
	if (g_boundary_pending.active &&
	    g_boundary_pending.kind == ORDINARY_BOUNDARY_CALL) {
		if (((pc == 0x68067d74u && opcode == 0x9701fffcu) ||
		     (pc == 0x68067e28u && opcode == 0x9701fffcu)) &&
		    opa == g_boundary_pending.saved_r24 &&
		    opb == g_boundary_pending.pre_r1 &&
		    g_boundary_pending.epoch == g_stack_epoch.serial) {
			++g_boundary_census.retries;
			return;
		}
		++g_boundary_census.wrong_successor;
		ordinary_boundary_abort();
		stack_epoch_invalidate();
		return;
	}
	if (g_boundary_pending.active &&
	    g_boundary_pending.kind == ORDINARY_BOUNDARY_RETURN &&
	    pc == 0x680a73a8u && opcode == 0x83010000u &&
	    opa == g_boundary_pending.pre_r1 &&
	    g_boundary_pending.epoch == g_stack_epoch.serial) {
		++g_boundary_census.retries;
		return;
	}
	/* The RTS result exists only after lwz executes.  The unique next word is
	 * therefore the source-firewall receipt for that result: sampling r24 at
	 * the load would capture the old value, while sampling the hot branch target
	 * could attach unrelated dispatches.  Any broken compound invalidates the
	 * private observer; it never repairs or redirects guest execution. */
	if (pc == 0x680a73acu) {
		if (!ordinary_epoch_opcode(pc, opcode)) {
			++g_ordinary_epoch.successor_opcode_mismatch;
			stack_epoch_invalidate();
			return;
		}
		if (!g_ordinary_return.active) {
			++g_ordinary_epoch.successor_orphan;
			/* Direct entry at the shared mechanical successor is authentic during
			 * bootstrap. Without the load there is no numeric r1 receipt to retain,
			 * but the branch supplies no contradictory bank/owner evidence. */
			if (g_stack_epoch.state == STACK_EPOCH_VALID)
				stack_cursor_correlations_invalidate();
			return;
		}
		if (opb != g_ordinary_return.r1) {
			++g_ordinary_epoch.successor_r1_mismatch;
			stack_epoch_invalidate();
			return;
		}
		const int same = g_ordinary_return.match;
		const int rei = g_ordinary_return.return_engine;
		if (g_ordinary_return.via_relocation && same >= 0 &&
		    opa != g_ordinary_epoch.entries[same].saved_r24) {
			r1_relocation_fail(g_r1_relocation.wrong_returned);
			g_ordinary_return.active = false;
			return;
		}
		if (!ordinary_boundary_finish_return(same, ei, opa, opb)) {
			stack_epoch_invalidate();
			g_ordinary_return.active = false;
			return;
		}
		if (opa == 0x5000011eu && g_r1_relocation.active) {
			if (g_r1_relocation.pending || g_r1_relocation.expected != 5) {
				r1_relocation_fail(g_r1_relocation.wrong_order);
				g_ordinary_return.active = false;
				return;
			}
			++g_r1_relocation.completed;
			++g_r1_relocation.engine[g_r1_relocation.arm_engine][ei];
			g_r1_relocation.active = false;
		}
		if (same >= 0) {
			OrdinaryEpochEntry &match = g_ordinary_epoch.entries[same];
			if (g_ordinary_return.is_top &&
			    !ordinary_top_compare(match, ei,
				g_ordinary_return.event_sequence, opa)) {
				g_ordinary_return.active = false;
				return;
			}
			OrdinaryReceipt *receipt =
				(g_ordinary_return.is_top ||
				 g_ordinary_return.receipt_index == 0xffu) ? NULL :
				&g_ordinary_epoch.receipts[g_ordinary_return.receipt_index];
			if (receipt) {
				receipt->match_sequence = match.sequence;
				receipt->match_saved_r24 = match.saved_r24;
				receipt->match_site = match.push_site;
				receipt->match_engine = match.push_engine;
			}
			for (unsigned i = (unsigned)same + 1; i < g_ordinary_epoch.count; ++i) {
				OrdinaryEpochEntry &above = g_ordinary_epoch.entries[i];
				if (above.state == 1 && above.epoch == g_stack_epoch.serial) {
					if (receipt)
						++receipt->censored[above.push_site][above.push_engine];
					above.state = 2;
					++g_ordinary_epoch.censored_deeper[above.push_engine];
					if (above.target_index != 0xffu)
						g_ordinary_epoch.target[above.target_index].disposition =
							TARGET_CENSORED_DEEPER;
				}
			}
			if (!g_ordinary_return.is_top && match.target_index != 0xffu) {
				TargetLifecycle &target =
					g_ordinary_epoch.target[match.target_index];
				target.consumer_event = g_ordinary_return.event_sequence;
				target.returned_r24 = opa;
				target.successor_engine = (uint8_t)ei;
				target.disposition = TARGET_DEEPER;
			}
			++(g_ordinary_return.is_top ? g_ordinary_epoch.top[match.push_engine][rei] :
			      g_ordinary_epoch.deeper[match.push_engine][rei]);
			match.state = 2;
		} else if (same == -1)
			++g_ordinary_epoch.unmatched[rei];
		OrdinaryReceipt *receipt = g_ordinary_return.receipt_index == 0xffu ? NULL :
			&g_ordinary_epoch.receipts[g_ordinary_return.receipt_index];
		if (receipt) {
			receipt->returned_r24 = opa;
			receipt->successor_r1 = opb;
			receipt->successor_engine = (uint8_t)ei;
		}
		++g_ordinary_epoch.successor[rei][ei];
		++g_ordinary_epoch.successor_completed;
		g_ordinary_return.active = false;
		return;
	}
	if (g_ordinary_return.active) {
		ordinary_return_abandon();
		stack_epoch_invalidate();
		return;
	}
	if (ordinary_epoch_aline_site(pc)) {
		if (!ordinary_epoch_aline_opcode(pc, opcode)) {
			++g_ordinary_epoch.opcode_mismatch;
			stack_epoch_invalidate();
		} else {
			++g_ordinary_epoch.aline_excluded[ei];
		}
		return;
	}
	if (!ordinary_epoch_opcode(pc, opcode)) {
		++g_ordinary_epoch.opcode_mismatch;
		stack_epoch_invalidate();
		return;
	}
	const bool is_return = pc == 0x680a73a8u;
	if (g_stack_epoch.state != STACK_EPOCH_VALID) {
		++(is_return ? g_ordinary_epoch.stale_pop[ei] :
		              g_ordinary_epoch.stale_push[ei]);
		return;
	}
	/* Sequence every admitted ordinary event, including uneventful top returns;
	 * otherwise an exceptional receipt's ordinal would hide intervening work. */
	if (g_ordinary_epoch.event_sequence == UINT64_MAX) {
		++g_ordinary_epoch.receipt_overflow;
		return;
	}
	const uint64_t event_sequence = ++g_ordinary_epoch.event_sequence;
	/* The generated transition rows name r24 then base r1 for stwu; the RTS
	 * evidence-only hook names only base r1. */
	const uint32_t r1 = is_return ? opa : opb;
	const uint32_t cell = is_return ? r1 : r1 - 4u;
	if (!is_return) {
		const bool target_eligible =
			pc == 0x68067d74u && opa == 0x5000011eu;
		const bool jsr_eligible = pc == 0x68067e28u &&
			g_ordinary_jsr.active && g_ordinary_jsr.expected == 7 &&
			g_ordinary_jsr.epoch == g_stack_epoch.serial &&
			g_state.top().id == g_ordinary_jsr.parent_frame &&
			opa == g_ordinary_jsr.continuation;
		if (pc == 0x68067e28u && !jsr_eligible && g_ordinary_jsr.active) {
			++g_ordinary_jsr.wrong_value;
			stack_epoch_invalidate();
			return;
		}
		if (g_ordinary_epoch.count == kOrdinaryEpochCapacity) {
			++g_ordinary_epoch.overflow;
			return;
		}
		if (target_eligible &&
		    g_ordinary_epoch.target_count == kTargetLifecycleCapacity) {
			++g_ordinary_epoch.target_overflow;
			return;
		}
		OrdinaryEpochEntry &entry =
			g_ordinary_epoch.entries[g_ordinary_epoch.count++];
		entry.cell = cell;
		entry.relocated_cell = 0;
		entry.saved_r24 = opa;
		entry.epoch = g_stack_epoch.serial;
		entry.sequence = event_sequence;
		entry.push_engine = (uint8_t)ei;
		entry.push_site = (uint8_t)ordinary_epoch_push_site(pc);
		entry.target_index = 0xffu;
		entry.relocated_valid = 0;
		entry.state = 1;
		entry.boundary_committed = 0;
		entry.activation_candidate = 0;
		entry.evidence_jsr_producer = 0;
		entry.evidence_jsr_target_base = 0;
		entry.evidence_context_key = 0;
		entry.evidence_jsr_sequence = 0;
		entry.evidence_context_incarnation = 0;
		entry.evidence_parent_kind = 0xffu;
		entry.evidence_parent_present = 0;
		entry.evidence_jsr_engine = 0xffu;
		entry.evidence_jsr_commit_engine = 0xffu;
		entry.evidence_jsr_complete = 0;
		entry.evidence_route = 0;
		generic_jsr_evidence_bind(entry);
		pc_relative_jsr_evidence_bind(entry);
		/* v02.27's observed continuation 0x5000011e is admitted only at its
		 * verified BSR.W producer. This bounded ledger records raw operands and
		 * terminal evidence; it does not normalize the address or authorize use. */
		if (target_eligible) {
			if (g_r1_relocation.active) {
				if (g_r1_base.active) {
					++g_r1_base.overlap;
					g_r1_base.active = false;
				}
				r1_relocation_fail(g_r1_relocation.overlap);
				return;
			}
			if (g_r1_base.active) {
				r1_base_fail(g_r1_base.overlap);
				return;
			}
			memset(g_r1_base.evidence, 0, sizeof(g_r1_base.evidence));
			g_r1_base.active = true;
			g_r1_base.complete = false;
			g_r1_base.expected = 0;
			g_r1_base.evidence_count = 0;
			g_r1_base.ram_size = 0;
			g_r1_base.arm_engine = (uint8_t)ei;
			++g_r1_base.armed;
			memset(g_r1_relocation.steps, 0, sizeof(g_r1_relocation.steps));
			g_r1_relocation.active = true;
			g_r1_relocation.pending = false;
			g_r1_relocation.expected = 0;
			g_r1_relocation.arm_engine = (uint8_t)ei;
			g_r1_relocation.entry_index =
				(uint16_t)(&entry - g_ordinary_epoch.entries);
			g_r1_relocation.entry_epoch = entry.epoch;
			++g_r1_relocation.armed;
			entry.target_index = (uint8_t)g_ordinary_epoch.target_count;
			TargetLifecycle &target =
				g_ordinary_epoch.target[g_ordinary_epoch.target_count++];
			memset(&target, 0, sizeof(target));
			target.push_event = event_sequence;
			target.epoch = g_stack_epoch.serial;
			target.cell = cell;
			target.saved_r24 = opa;
			target.push_engine = (uint8_t)ei;
			target.push_site = entry.push_site;
			target.successor_engine = 0xffu;
			target.disposition = TARGET_OUTSTANDING;
			ordinary_boundary_stage_call(entry, ei, r1);
		} else if (jsr_eligible) {
			entry.activation_candidate =
				g_ordinary_jsr.route == ORDINARY_JSR_ROUTE_INNER_ACTIVATION;
			if (!ordinary_boundary_stage_call(entry, ei, r1, true))
				g_ordinary_jsr.active = false;
		}
		++g_ordinary_epoch.pushes[ei];
		return;
	}
	int same = -1, stale = -1;
	for (unsigned i = g_ordinary_epoch.count; i > 0; --i) {
		const OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[i - 1];
		if (entry.cell != cell &&
		    !(entry.relocated_valid && entry.relocated_cell == cell))
			continue;
		if (entry.state == 1 && entry.epoch == g_stack_epoch.serial) {
			same = (int)i - 1;
			break;
		}
		if (stale < 0 && entry.epoch != g_stack_epoch.serial)
			stale = (int)i - 1;
	}
	if (same >= 0) {
		bool is_top = true;
		for (unsigned i = (unsigned)same + 1; i < g_ordinary_epoch.count; ++i) {
			const OrdinaryEpochEntry &above = g_ordinary_epoch.entries[i];
			if (above.state == 1 && above.epoch == g_stack_epoch.serial)
				is_top = false;
		}
		OrdinaryReceipt *receipt = is_top ? NULL :
			ordinary_epoch_receipt(ORDINARY_RECEIPT_DEEPER, ei, cell,
				event_sequence);
		g_ordinary_return.active = true;
		g_ordinary_return.match = same;
		g_ordinary_return.event_sequence = event_sequence;
		g_ordinary_return.cell = cell;
		g_ordinary_return.r1 = r1;
		g_ordinary_return.return_engine = (uint8_t)ei;
		g_ordinary_return.receipt_index = receipt ?
			(uint8_t)(receipt - g_ordinary_epoch.receipts) : 0xffu;
		g_ordinary_return.is_top = is_top;
		g_ordinary_return.via_relocation =
			g_ordinary_epoch.entries[same].relocated_valid &&
			g_ordinary_epoch.entries[same].relocated_cell == cell &&
			g_ordinary_epoch.entries[same].cell != cell;
		if (!ordinary_boundary_stage_return(g_ordinary_epoch.entries[same], ei, r1)) {
			stack_epoch_invalidate();
			g_ordinary_return.active = false;
		}
	} else if (stale >= 0) {
		++g_ordinary_epoch.cross_epoch[
			g_ordinary_epoch.entries[stale].push_engine][ei];
		/* Cross-epoch cell reuse remains non-consuming, but its real RTS still
		 * reaches the exact successor. Stage -2 so that branch can authenticate
		 * completion without promoting the stale entry into a match. */
		g_ordinary_return.active = true;
		g_ordinary_return.match = -2;
		g_ordinary_return.event_sequence = event_sequence;
		g_ordinary_return.cell = cell;
		g_ordinary_return.r1 = r1;
		g_ordinary_return.return_engine = (uint8_t)ei;
		g_ordinary_return.receipt_index = 0xffu;
		g_ordinary_return.is_top = false;
		g_ordinary_return.via_relocation = false;
	} else {
		OrdinaryReceipt *receipt = ordinary_epoch_receipt(
			ORDINARY_RECEIPT_UNMATCHED, ei, cell, event_sequence);
		g_ordinary_return.active = true;
		g_ordinary_return.match = -1;
		g_ordinary_return.event_sequence = event_sequence;
		g_ordinary_return.cell = cell;
		g_ordinary_return.r1 = r1;
		g_ordinary_return.return_engine = (uint8_t)ei;
		g_ordinary_return.receipt_index = receipt ?
			(uint8_t)(receipt - g_ordinary_epoch.receipts) : 0xffu;
		g_ordinary_return.is_top = false;
		g_ordinary_return.via_relocation = false;
	}
}

const StackTransitionAdapter *stack_transition_find(uint32_t pc, uint32_t opcode,
	unsigned *index)
{
	for (unsigned i = 0; i < kStackTransitionAdapterCount; ++i) {
		if (kStackTransitionAdapters[i].pc == pc &&
		    kStackTransitionAdapters[i].opcode == opcode) {
			if (index) *index = i;
			return &kStackTransitionAdapters[i];
		}
	}
	return NULL;
}

bool stack_transition_pc_is_pinned(uint32_t pc)
{
	for (unsigned i = 0; i < kStackTransitionAdapterCount; ++i)
		if (kStackTransitionAdapters[i].pc == pc)
			return true;
	return false;
}

void stack_transition_tuple(uint32_t pc, uint32_t a, uint32_t b, uint32_t c)
{
	for (unsigned i = 0; i < g_stack_census.tuple_count; ++i) {
		const StackTransitionTuple &t = g_stack_census.tuples[i];
		if (t.pc == pc && t.a == a && t.b == b && t.c == c)
			return;
	}
	if (g_stack_census.tuple_count == kStackTransitionTupleCapacity) {
		++g_stack_census.tuple_overflow;
		return;
	}
	g_stack_census.tuples[g_stack_census.tuple_count++] = { pc, a, b, c };
}

void stack_transition_abandon_pending()
{
	if (g_stack_pending.active) {
		++g_stack_census.abandoned;
		const StackTransitionAdapter &pending =
			kStackTransitionAdapters[g_stack_pending.adapter];
		g_authority_current_b = pending.pc;
		/* A policy-1 row is an exact same-bank cursor mutation. Losing its
		 * successor makes the numeric r1 lifetime unknown, but supplies no
		 * contradictory evidence about the already authenticated bank/owner. */
		if (pending.policy == 1)
			stack_cursor_correlations_invalidate();
		else
			stack_epoch_invalidate();
		g_stack_pending.active = false;
	}
}

void stack_transition_reject(unsigned index, uint32_t a, uint32_t b, uint32_t c)
{
	const StackTransitionAuthorityEffect effect =
		stack_transition_authority_effect(kStackTransitionAdapters[index].pc);
	/* Unknown classification is itself a bank/owner failure. Cursor rows rotate
	 * only numeric-lifetime receipts; census rows preserve both layers. */
	if (effect == STACK_EFFECT_INVALIDATE_CURSOR_CORRELATIONS)
		stack_cursor_correlations_invalidate();
	else if (effect != STACK_EFFECT_CENSUS_ONLY)
		stack_epoch_invalidate();
	++g_stack_census.explicit_reject_hits;
	StackTransitionCensus::RejectEvidence &r = g_stack_census.rejects[index];
	if (r.hits == 0) {
		r.first_a = a;
		r.first_b = b;
		r.first_c = c;
	} else if (r.first_a != a || r.first_b != b || r.first_c != c) {
		r.varied = 1;
	}
	++r.hits;
}

/* MOVEC writes through the indexed EDP cell selected by r6. The exact live
 * selector 0x54 is VBR and therefore cannot change the active stack bank; the
 * neighbouring 0x48/0x4c/0x50 selectors are USP/ISP/MSP and must stay rejected.
 * Delay both rows until the exact isync successor arrives so a fault or branch
 * cannot turn the selector sample alone into a semantic event. */
bool stack_transition_movec(uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	if (g_movec_pending.active) {
		if (pc == 0x6806c820u && opcode == 0x4ca80020u) {
			++g_stack_census.exact_hits;
			if (g_movec_pending.c == 0x54u) {
				g_stack_census.semantic_hits += 2;
				++g_stack_census.movec_vbr_completed;
				++g_current_bank.movec_nonbank;
			} else {
				stack_transition_reject(g_movec_pending.adapter,
					g_movec_pending.a, g_movec_pending.b, g_movec_pending.c);
				unsigned successor = 0;
				stack_transition_find(pc, opcode, &successor);
				stack_transition_reject(successor, a, b, c);
				++g_stack_census.movec_stack_completed;
			}
			g_movec_pending.active = false;
			return true;
		}
		stack_transition_reject(g_movec_pending.adapter,
			g_movec_pending.a, g_movec_pending.b, g_movec_pending.c);
		g_movec_pending.active = false;
		++g_stack_census.movec_abandoned;
		stack_epoch_invalidate();
	}
	if (pc != 0x6806c81cu || opcode != 0x7cff312eu)
		return false;
	unsigned index = 0;
	stack_transition_find(pc, opcode, &index);
	++g_stack_census.exact_hits;
	++g_stack_census.movec_started;
	g_movec_pending.active = true;
	g_movec_pending.adapter = index;
	g_movec_pending.a = a;
	g_movec_pending.b = b;
	g_movec_pending.c = c;
	return true;
}

void stack_transition_reset_abandon()
{
	if (g_reset_ssp.active)
		stack_transition_reject(g_reset_ssp.adapter,
			g_reset_ssp.a, g_reset_ssp.b, g_reset_ssp.c);
	if (g_reset_pc.active)
		stack_transition_reject(g_reset_pc.adapter,
			g_reset_pc.a, g_reset_pc.b, g_reset_pc.c);
	g_reset_ssp.active = g_reset_pc.active = false;
	g_reset_step = 0;
	++g_stack_census.reset_abandoned;
	stack_epoch_invalidate();
}

/* The cold-reset context is not established by either load alone. Require the
 * exact v02.27 grammar from the zero low-memory base through first handler
 * dispatch. The loaded numbers prove continuity only; they mint no realm,
 * owner, returnability, or typed stack authority. */
bool stack_transition_reset(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	static const uint32_t pcs[] = {
		0x6806e9b0u,0x6806e9b4u,0x6806e9b8u,0x6806e9bcu,
		0x6806e9c0u,0x6806e9c4u,0x6806e9c8u,0x6806e9ccu,
		0x6806e9d0u,0x6806e9d4u,0x6806e9d8u,0x6806e9dcu,
		0x6806e9e0u,0x6806e9e4u,0x6806e9e8u };
	static const uint32_t ops[] = {
		0x3b000000u,0x80380000u,0x83180004u,0x3b800000u,
		0x939f0054u,0x3b200027u,0x4d6b5a42u,0x3b400000u,
		0x7c080120u,0x7c0103a6u,0xab780000u,0x537d1b78u,
		0x7fa903a6u,0xaf780002u,0x4e800420u };
	if (g_reset_step == 0) {
		if (pc != pcs[0] || opcode != ops[0])
			return false;
		g_reset_step = 1;
		g_reset_engine = (unsigned)engine;
		++g_stack_census.reset_started;
		++g_stack_census.exact_hits;
		return true;
	}
	if ((unsigned)engine != g_reset_engine || pc != pcs[g_reset_step] ||
	    opcode != ops[g_reset_step]) {
		stack_transition_reset_abandon();
		return false;
	}
	if ((g_reset_step == 1 || g_reset_step == 2) && a != 0) {
		++g_stack_census.reset_base_mismatch;
		stack_epoch_invalidate();
		stack_transition_reset_abandon();
		return false;
	}
	if (g_reset_step < 14)
		++g_stack_census.exact_hits;
	if (g_reset_step == 1 || g_reset_step == 2) {
		unsigned index = 0;
		stack_transition_find(pc, opcode, &index);
		StackTransitionPending &saved =
			(g_reset_step == 1) ? g_reset_ssp : g_reset_pc;
		saved.active = true;
		saved.adapter = index;
		saved.a = a; saved.b = b; saved.c = c;
	}
	if (++g_reset_step == sizeof(pcs) / sizeof(pcs[0])) {
		g_stack_census.semantic_hits += 2;
		++g_stack_census.reset_completed;
		stack_epoch_open_from_reset();
		ensure_initialized();
		++g_current_bank.generation;
		if (g_current_bank.generation == 0) ++g_current_bank.generation;
		g_current_bank.owner = OwnerId::from_producer(OWNER_COLD_RESET);
		g_current_bank.ref[DR_BANK_USP] = StackRef::unknown();
		g_current_bank.ref[DR_BANK_MSP] = StackRef::unknown();
		g_current_bank.ref[DR_BANK_ISP] = StackRef::known(
			StreamRealm::Effective, RefEncoding::RealmNative,
			ProducerId::from_producer(PRODUCER_RESET_ISP),
			g_current_bank.owner, g_current_bank.generation);
		g_current_bank.current = DR_BANK_ISP;
		a6_alias_invalidate();
		g_a6_link_count = 0;
		g_activation = ActivationPending();
		g_activation_restore = ActivationRestorePending();
		g_a5 = A5Temp();
		g_reset_ssp.active = g_reset_pc.active = false;
		g_reset_step = 0;
	}
	return true;
}

enum { A6_COMPOUND_NONE = 0, A6_COMPOUND_LINK,
	A6_COMPOUND_GENERIC_UNLK, A6_COMPOUND_OPTIMIZED_UNLK };

void a6_alias_invalidate()
{
	g_a6_alias.valid = false;
	g_a6_alias.ref = StackRef::unknown();
	g_a6_alias.owner = OwnerId();
	g_a6_alias.generation = 0;
}

void a6_pending_abandon(bool opcode, bool engine)
{
	if (opcode) ++g_a6_census.wrong_opcode;
	else if (engine) ++g_a6_census.engine_mismatch;
	else ++g_a6_census.wrong_order;
	g_a6_pending = A6Pending();
	a6_alias_invalidate();
}

void a6_value_abandon()
{
	++g_a6_census.wrong_value;
	g_a6_pending = A6Pending();
	a6_alias_invalidate();
}

const A6WriterAdapter *a6_writer_find_pc(uint32_t pc)
{
	for (unsigned i = 0; i < kA6WriterCount; ++i)
		if (kA6Writers[i].pc == pc) return &kA6Writers[i];
	return NULL;
}

bool a6_foreign_writer_observe(uint32_t pc, uint32_t opcode)
{
	const A6WriterAdapter *writer = a6_writer_find_pc(pc);
	if (!writer) return false;
	if (opcode != writer->opcode) {
		/* A pinned writer with different bytes is no longer the fixed mirror we
		 * reviewed. Treat that as observer identity loss, not an alias event. */
		++g_a6_census.writer_opcode_mismatch;
		++g_stack_census.opcode_mismatch;
		stack_epoch_invalidate();
		return true;
	}
	if (pc == 0x680688d8u && g_activation_restore.active) {
		return false;
	}
	if (writer->admitted) return false;
	++g_a6_census.foreign_writes;
	a6_alias_invalidate();
	g_a6_link_count = 0;
	if (g_a6_pending.kind != A6_COMPOUND_NONE) {
		++g_a6_census.foreign_pending;
		g_a6_pending = A6Pending();
	}
	return true;
}

const A5WriterAdapter *a5_writer_find_pc(uint32_t pc)
{
	for (unsigned i = 0; i < kA5WriterCount; ++i)
		if (kA5Writers[i].pc == pc) return &kA5Writers[i];
	return NULL;
}

bool a5_foreign_writer_observe(uint32_t pc, uint32_t opcode)
{
	const A5WriterAdapter *writer = a5_writer_find_pc(pc);
	if (!writer) return false;
	if (opcode != writer->opcode) {
		++g_a5_census.writer_opcode_mismatch;
		++g_stack_census.opcode_mismatch;
		stack_epoch_invalidate();
		return true;
	}
	if (writer->admitted) return false;
	++g_a5_census.foreign_writes;
	if (g_a5.active) {
		++g_a5_census.foreign_pending;
		if (g_a5_census.first_foreign_pending_pc == 0) {
			g_a5_census.first_foreign_pending_pc = pc;
			g_a5_census.first_foreign_pending_opcode = opcode;
		}
	}
	g_a5 = A5Temp();
	return true;
}

void a5_start_producer(unsigned route, int engine, uint32_t cursor)
{
	g_a5 = A5Temp();
	g_a5.active = true;
	g_a5.route = (uint8_t)route;
	g_a5.step = 1;
	g_a5.engine = (uint8_t)engine;
	g_a5.cursor = cursor;
	g_a5.last_pc = route == 1 ? 0x68065960u : 0x68065968u;
	g_a5.last_opcode = 0x7c350b78u;
	if (g_current_bank.current != DR_BANK_UNKNOWN) {
		g_a5.ref = g_current_bank.ref[g_current_bank.current];
		g_a5.owner = g_current_bank.owner;
		g_a5.generation = g_current_bank.generation;
	}
	++g_a5_census.producer_started[route - 1];
}

void a5_record_mismatch(uint32_t expected_pc, uint32_t expected_opcode,
	uint32_t actual_pc, uint32_t actual_opcode, int actual_engine)
{
	if (g_a5_census.mismatch_recorded) return;
	g_a5_census.mismatch_recorded = true;
	g_a5_census.mismatch_route = g_a5.route;
	g_a5_census.mismatch_step = g_a5.step;
	g_a5_census.mismatch_expected_engine = g_a5.engine;
	g_a5_census.mismatch_actual_engine = (uint8_t)actual_engine;
	g_a5_census.mismatch_expected_pc = expected_pc;
	g_a5_census.mismatch_expected_opcode = expected_opcode;
	g_a5_census.mismatch_actual_pc = actual_pc;
	g_a5_census.mismatch_actual_opcode = actual_opcode;
	g_a5_census.mismatch_last_pc = g_a5.last_pc;
	g_a5_census.mismatch_last_opcode = g_a5.last_opcode;
}

/* Authenticate the two A5 producer helpers, their successful return, and the
 * decoded tail. The numeric r21 cursor is continuity evidence only; authority
 * is copied exclusively from the typed current-bank ledger. */
bool a5_transition_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	static const uint32_t route_a_pc[] = {0x68065960u,0x68065964u,0x680661fcu,
		0x68066200u,0x68066204u,0x68066208u,0x6806620cu,0x68066210u};
	static const uint32_t route_a_op[] = {0x7c350b78u,0x48000898u,0xac980002u,
		0x7c21da14u,0x509d1b78u,0x7fa803a6u,0xaf780002u,0x4ca80020u};
	static const uint32_t route_b_pc[] = {0x68065968u,0x6806596cu,0x6806621cu,
		0x68066220u,0x68066224u,0x68066228u,0x6806622cu,0x68066230u,
		0x68066234u};
	static const uint32_t route_b_op[] = {0x7c350b78u,0x480008b0u,0xaf780004u,
		0x8098fffcu,0x537d1b78u,0x7fa803a6u,0xaf780002u,0x7c212214u,
		0x4ca80020u};
	static const uint32_t tail_pc[] = {0x68063360u,0x68063364u,0x68063368u,
		0x6806336cu,0x68063370u};
	static const uint32_t tail_op[] = {0x537d1b78u,0x7fa803a6u,0xaf780002u,
		0x7c751b78u,0x4ca80020u};
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) return false;

	/* A completed conditional helper earns its receipt only when its exact
	 * caller continuation appears; the fall-through branch is explicit loss. */
	if (g_a5.active && (g_a5.route == 1 || g_a5.route == 2)) {
		const unsigned count = g_a5.route == 1 ? 8 : 9;
		if (g_a5.step == count) {
			const uint32_t fail = g_a5.route == 1 ? 0x68066214u : 0x68066238u;
			const uint32_t fail_op = g_a5.route == 1 ? 0x48006f00u : 0x48006edcu;
			const uint32_t continuation = g_a5.route == 1 ? 0x68065968u : 0x68065970u;
			if (pc == fail) {
				if (opcode == fail_op) ++g_a5_census.failed_branch;
				else ++g_a5_census.wrong_opcode;
				g_a5 = A5Temp(); return true;
			}
			/* The helper may execute unrelated observed DR work before its
			 * computed return. Preserve the typed receipt while waiting; exact
			 * A5 writers and epoch/context loss already clear it upstream. */
			if (pc != continuation) return false;
			if ((uint8_t)ei != g_a5.engine) {
				a5_record_mismatch(continuation,
					g_a5.route == 1 ? route_b_op[0] : 0x38350004u,
					pc, opcode, ei);
				++g_a5_census.engine_mismatch;
				g_a5 = A5Temp(); return false;
			}
			const uint32_t continuation_op =
				g_a5.route == 1 ? route_b_op[0] : 0x38350004u;
			if (opcode != continuation_op) {
				a5_record_mismatch(continuation, continuation_op, pc, opcode, ei);
				++g_a5_census.wrong_opcode;
				g_a5 = A5Temp(); return true;
			}
			++g_a5_census.producer_completed[g_a5.route - 1];
			if (pc == 0x68065968u && opcode == route_b_op[0]) {
				a5_start_producer(2, ei, b); return true;
			}
			/* Route B continues directly into the consumer below. */
			g_a5.route = 3; g_a5.step = 1;
			g_a5.last_pc = pc; g_a5.last_opcode = opcode;
			++g_a5_census.return_started;
			if (opcode != 0x38350004u || a != g_a5.cursor) {
				a5_record_mismatch(0x68065970u, 0x38350004u, pc, opcode, ei);
				if (opcode != 0x38350004u) ++g_a5_census.wrong_opcode;
				else ++g_a5_census.wrong_value;
				g_a5 = A5Temp();
			}
			return true;
		}
	}

	if (!g_a5.active) {
		if ((pc == route_a_pc[0] && opcode == route_a_op[0]) ||
		    (pc == route_b_pc[0] && opcode == route_b_op[0])) {
			a5_start_producer(pc == route_a_pc[0] ? 1 : 2, ei, b);
			return true;
		}
		return false;
	}

	if (g_a5.route == 3) {
		if (g_a5.step == 1) {
			if (pc == 0x68065970u && opcode == 0x38350004u && a == g_a5.cursor) {
				++g_a5_census.retries; return true;
			}
			if (pc != 0x68065974u || opcode != 0x4bffd9ecu) {
				a5_record_mismatch(0x68065974u, 0x4bffd9ecu, pc, opcode, ei);
				if (pc == 0x68065974u) ++g_a5_census.wrong_opcode;
				else ++g_a5_census.wrong_order;
				g_a5 = A5Temp(); return false;
			}
			if (g_current_bank.current == DR_BANK_UNKNOWN ||
			    !g_a5.owner.valid() || g_a5.generation == 0) {
				++g_a5_census.wrong_value; g_a5 = A5Temp(); return false;
			}
			/* Evidence-only after the live route-A receipt was overwritten by
			 * 680649b4 before any continuation. Never mutate current authority. */
			g_a5.route = 4; g_a5.step = 0;
			g_a5.last_pc = pc; g_a5.last_opcode = opcode;
			return true;
		}
	}
	if (g_a5.route == 4) {
		if (pc == 0x68063374u) {
			if (opcode == 0x48009da0u) ++g_a5_census.failed_branch;
			else ++g_a5_census.wrong_opcode;
			g_a5 = A5Temp(); return true;
		}
		if (pc != tail_pc[g_a5.step] || opcode != tail_op[g_a5.step] ||
		    (uint8_t)ei != g_a5.engine) {
			a5_record_mismatch(tail_pc[g_a5.step], tail_op[g_a5.step],
				pc, opcode, ei);
			if ((uint8_t)ei != g_a5.engine) ++g_a5_census.engine_mismatch;
			else if (pc == tail_pc[g_a5.step]) ++g_a5_census.wrong_opcode;
			else ++g_a5_census.wrong_order;
			g_a5 = A5Temp(); return false;
		}
		g_a5.last_pc = pc; g_a5.last_opcode = opcode;
		if (++g_a5.step == 5) {
			++g_a5_census.tail_completed;
			++g_a5_census.engine[g_a5.engine][ei];
			g_a5 = A5Temp();
		}
		return true;
	}

	const uint32_t *pcs = g_a5.route == 1 ? route_a_pc : route_b_pc;
	const uint32_t *ops = g_a5.route == 1 ? route_a_op : route_b_op;
	const unsigned step = g_a5.step;
	if (pc == pcs[step - 1] && opcode == ops[step - 1]) {
		++g_a5_census.retries; return true;
	}
	if ((uint8_t)ei != g_a5.engine || pc != pcs[step] || opcode != ops[step]) {
		a5_record_mismatch(pcs[step], ops[step], pc, opcode, ei);
		if ((uint8_t)ei != g_a5.engine) ++g_a5_census.engine_mismatch;
		else if (pc == pcs[step]) ++g_a5_census.wrong_opcode;
		else ++g_a5_census.wrong_order;
		g_a5 = A5Temp(); return false;
	}
	g_a5.last_pc = pc; g_a5.last_opcode = opcode;
	++g_a5.step;
	return true;
}

/* Populate the typed A6 dependent/update transitions.  The operands below are
 * values named by pinned instructions and are used only for exact-compound
 * continuity. Numeric equality can bind the top LINK record, but can never
 * turn Unknown into Known. */
bool a6_transition_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	static const uint32_t link_pc[] = { 0x680661c0u,0x680661c4u,0x680661c8u,
		0x680661ccu,0x680661d0u,0x680661d4u,0x680661d8u };
	static const uint32_t link_op[] = { 0x96c1fffcu,0x509d1b78u,0x7fa803a6u,
		0x7c360b78u,0x7c21da14u,0xaf780002u,0x4ca80020u };
	static const uint32_t generic_pc[] = { 0x680661e0u,0x680661e4u,0x680661e8u,
		0x680661ecu,0x680661f0u,0x680661f4u };
	static const uint32_t generic_op[] = { 0x537d1b78u,0x7fa803a6u,0xaf780002u,
		0x38360004u,0x7c761b78u,0x4ca80020u };
	static const uint32_t optimized_pc[] = { 0x68068854u,0x68068858u,
		0x6806885cu,0x68068860u,0x68068864u,0x68068868u,
		0x6806886cu,0x68068870u };
	static const uint32_t optimized_op[] = { 0x80760000u,0x419a0064u,
		0x537d1b78u,0x7fa803a6u,0xaf780002u,0x38360004u,
		0x7c761b78u,0x4ca80020u };
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) return false;

	uint8_t kind = A6_COMPOUND_NONE;
	if (pc == link_pc[0]) kind = A6_COMPOUND_LINK;
	else if (pc == generic_pc[0]) kind = A6_COMPOUND_GENERIC_UNLK;
	else if (pc == optimized_pc[0]) kind = A6_COMPOUND_OPTIMIZED_UNLK;
	if (g_a6_pending.kind == A6_COMPOUND_NONE) {
		if (kind == A6_COMPOUND_NONE) return false;
		g_a6_pending.kind = kind;
		g_a6_pending.step = 1;
		g_a6_pending.engine = (uint8_t)ei;
		if (kind == A6_COMPOUND_LINK) {
			if (opcode != link_op[0]) { a6_pending_abandon(true, false); return false; }
			g_a6_pending.saved_a6 = a;
			g_a6_pending.pre_r1 = b;
			++g_a6_census.link_started;
		} else if (kind == A6_COMPOUND_GENERIC_UNLK) {
			if (opcode != generic_op[0]) { a6_pending_abandon(true, false); return false; }
			++g_a6_census.generic_started;
		} else {
			if (opcode != optimized_op[0]) { a6_pending_abandon(true, false); return false; }
			g_a6_pending.frame_a6 = a;
			++g_a6_census.optimized_started;
		}
		return true;
	}

	const uint32_t *pcs = g_a6_pending.kind == A6_COMPOUND_LINK ? link_pc :
		(g_a6_pending.kind == A6_COMPOUND_GENERIC_UNLK ? generic_pc : optimized_pc);
	const uint32_t *ops = g_a6_pending.kind == A6_COMPOUND_LINK ? link_op :
		(g_a6_pending.kind == A6_COMPOUND_GENERIC_UNLK ? generic_op : optimized_op);
	const unsigned count = g_a6_pending.kind == A6_COMPOUND_OPTIMIZED_UNLK ? 8 :
		(g_a6_pending.kind == A6_COMPOUND_LINK ? 7 : 6);
	const unsigned step = g_a6_pending.step;
	/* Identical pre-op delivery is a restart, not an overlap or second record. */
	if (pc == pcs[step - 1] && opcode == ops[step - 1]) {
		++g_a6_census.retries;
		return true;
	}
	if (kind != A6_COMPOUND_NONE) {
		++g_a6_census.overlap;
		g_a6_pending = A6Pending();
		a6_alias_invalidate();
		return false;
	}
	if ((uint8_t)ei != g_a6_pending.engine) {
		a6_pending_abandon(false, true);
		return false;
	}
	if (pc != pcs[step] || opcode != ops[step]) {
		a6_pending_abandon(pc == pcs[step], false);
		return false;
	}

	if (g_a6_pending.kind == A6_COMPOUND_LINK) {
		if (step == 3 && (a != g_a6_pending.saved_a6 || b != g_a6_pending.pre_r1 - 4u)) {
			a6_value_abandon(); return false;
		}
		if (step == 4 && a != g_a6_pending.pre_r1 - 4u) {
			a6_value_abandon(); return false;
		}
	} else if (g_a6_pending.kind == A6_COMPOUND_GENERIC_UNLK) {
		if (step == 3) g_a6_pending.frame_a6 = a;
		if (step == 4) {
			if (a != g_a6_pending.frame_a6) {
				a6_value_abandon(); return false;
			}
			g_a6_pending.loaded_a6 = b;
		}
	} else {
		if (step == 1) g_a6_pending.loaded_a6 = a;
		if (step == 5 && a != g_a6_pending.frame_a6) {
			a6_value_abandon(); return false;
		}
		if (step == 6 && (a != g_a6_pending.frame_a6 || b != g_a6_pending.loaded_a6)) {
			a6_value_abandon(); return false;
		}
	}

	if (++g_a6_pending.step != count) return true;
	const uint8_t arm = g_a6_pending.engine;
	if (g_a6_pending.kind == A6_COMPOUND_LINK) {
		if (g_a6_link_count == kA6LinkCapacity) {
			++g_a6_census.overflow;
			a6_alias_invalidate();
		} else {
			A6LinkRecord &r = g_a6_links[g_a6_link_count++];
			memset(&r, 0, sizeof(r));
			r.frame_a6 = g_a6_pending.pre_r1 - 4u;
			r.saved_a6 = g_a6_pending.saved_a6;
			r.prior = g_a6_alias;
			if (g_ordinary_epoch.count != 0) {
				OrdinaryEpochEntry &entry =
					g_ordinary_epoch.entries[g_ordinary_epoch.count - 1];
				if (entry.state == 1 && entry.activation_candidate &&
				    entry.boundary_committed &&
				    entry.epoch == g_stack_epoch.serial &&
				    entry.cell == r.frame_a6 + 4u &&
				    g_state.top().id == entry.boundary_frame &&
				    g_state.top().kind == FrameKind::Call68k) {
					r.boundary_frame = entry.boundary_frame;
					r.boundary_return = entry.boundary_return;
					r.boundary_epoch = entry.epoch;
					r.boundary_entry = (uint16_t)(g_ordinary_epoch.count - 1);
					r.activation_bound = true;
				}
			}
			g_a6_alias.valid = g_current_bank.current != DR_BANK_UNKNOWN;
			g_a6_alias.ref = g_a6_alias.valid ?
				g_current_bank.ref[g_current_bank.current] : StackRef::unknown();
			g_a6_alias.owner = g_current_bank.owner;
			g_a6_alias.generation = g_current_bank.generation;
			++g_a6_census.link_completed;
		}
	} else {
		const bool top = g_a6_link_count != 0 &&
			g_a6_links[g_a6_link_count - 1].frame_a6 == g_a6_pending.frame_a6;
		if (!top || !g_a6_alias.valid) {
			++g_a6_census.wrong_value;
			a6_alias_invalidate();
		} else {
			/* UNLK moves the typed A6 cursor into r1. */
			g_current_bank.ref[g_current_bank.current] = g_a6_alias.ref;
			g_current_bank.owner = g_a6_alias.owner;
			g_current_bank.generation = g_a6_alias.generation;
			A6LinkRecord r = g_a6_links[--g_a6_link_count];
			if (g_a6_pending.kind == A6_COMPOUND_OPTIMIZED_UNLK) {
				if (g_a6_pending.loaded_a6 == r.saved_a6)
					g_a6_alias = r.prior;
				else {
					++g_a6_census.wrong_value;
					a6_alias_invalidate();
				}
			} else {
				a6_alias_invalidate();
				++g_a6_census.unknown_restore;
			}
			if (g_a6_pending.kind == A6_COMPOUND_OPTIMIZED_UNLK)
				++g_a6_census.optimized_completed;
			else ++g_a6_census.generic_completed;
		}
	}
	++g_a6_census.engine[arm][ei];
	g_a6_pending = A6Pending();
	return true;
}

void activation_abandon(bool value_error)
{
	const bool had_boundary = g_activation.boundary_staged;
	if (value_error) ++g_a6_census.wrong_value;
	else ++g_a6_census.wrong_order;
	if (g_boundary_pending.active &&
	    g_boundary_pending.kind == ORDINARY_BOUNDARY_RETURN)
		ordinary_boundary_abort();
	g_activation = ActivationPending();
	g_a6_pending = A6Pending();
	a6_alias_invalidate();
	/* A rejected consumer burns the one-shot receipt. Keeping the typed call
	 * live would let a later numerically identical suffix retry stale authority. */
	if (had_boundary)
		stack_epoch_invalidate();
}

bool activation_owner_tuple_same(const ActivationOwnerTuple &a,
	const ActivationOwnerTuple &b)
{
	return a.context_incarnation == b.context_incarnation &&
		a.producer == b.producer && a.target_base == b.target_base &&
		a.continuation == b.continuation && a.context_key == b.context_key &&
		a.producer_known == b.producer_known &&
		a.producer_route == b.producer_route && a.push_site == b.push_site &&
		a.parent_kind == b.parent_kind &&
		a.parent_present == b.parent_present && a.bank == b.bank &&
		a.producer_engine == b.producer_engine &&
		a.activation_engine == b.activation_engine;
}

const char *activation_owner_route_name(uint8_t route)
{
	if (route == 1) return "generic-jsr";
	if (route == 2) return "pc-relative-jsr";
	return "none";
}

void activation_owner_tuple_add(const ActivationOwnerSample &sample, int match)
{
	ActivationOwnerTuple tuple = {};
	tuple.continuation = sample.continuation;
	tuple.activation_engine = sample.engine;
	tuple.push_site = 0xffu;
	tuple.parent_kind = 0xffu;
	tuple.producer_engine = 0xffu;
	tuple.bank = (uint8_t)g_current_bank.current;
	if (match >= 0 && (unsigned)match < g_ordinary_epoch.count) {
		const OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[match];
		tuple.push_site = entry.push_site;
		tuple.producer_known = entry.evidence_jsr_complete;
		tuple.producer_route = entry.evidence_route;
		tuple.producer = entry.evidence_jsr_producer;
		tuple.target_base = entry.evidence_jsr_target_base;
		tuple.context_key = entry.evidence_context_key;
		tuple.context_incarnation = entry.evidence_context_incarnation;
		tuple.parent_kind = entry.evidence_parent_kind;
		tuple.parent_present = entry.evidence_parent_present;
		tuple.producer_engine = entry.evidence_jsr_engine;
	}
	for (unsigned i = 0; i < g_activation_owner.tuple_count; ++i) {
		if (activation_owner_tuple_same(g_activation_owner.tuples[i], tuple)) {
			++g_activation_owner.tuples[i].hits;
			++g_activation_owner.tuple_hits;
			return;
		}
	}
	if (g_activation_owner.tuple_count == kActivationOwnerTupleCapacity) {
		++g_activation_owner.tuple_overflow;
		return;
	}
	tuple.hits = 1;
	g_activation_owner.tuples[g_activation_owner.tuple_count++] = tuple;
	++g_activation_owner.tuple_hits;
}

void activation_owner_observe(int ei, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	static const uint32_t pcs[] = { 0x680688bcu, 0x680688c0u,
		0x680688c4u, 0x680688c8u };
	static const uint32_t ops[] = { 0x83160004u, 0x38360008u,
		0xab780000u, 0x531da2d6u };
	ActivationOwnerCensus &c = g_activation_owner;
	if (!c.activation_active) {
		if (pc != pcs[0] || opcode != ops[0] ||
		    g_a6_pending.kind != A6_COMPOUND_OPTIMIZED_UNLK ||
		    g_a6_pending.step != 2 || g_a6_link_count == 0)
			return;
		const A6LinkRecord &link = g_a6_links[g_a6_link_count - 1];
		if (link.frame_a6 != a) return;
		c.activation_active = true;
		c.activation_step = 1;
		c.activation_engine = (uint8_t)ei;
		c.activation_frame = a;
		c.activation_match = -1;
		++c.activation_started;
		return;
	}
	unsigned step = c.activation_step;
	if ((step == 1 && pc == pcs[0] && opcode == ops[0] &&
	     a == c.activation_frame) ||
	    (step == 2 && pc == pcs[1] && opcode == ops[1] &&
	     a == c.activation_frame && b == c.activation_continuation) ||
	    (step == 3 && pc == pcs[2] && opcode == ops[2] &&
	     a == c.activation_continuation && b == c.activation_frame + 8u))
		return;
	if (step >= 4 || pc != pcs[step] || opcode != ops[step]) {
		++c.activation_rejected;
		c.activation_active = false;
		return;
	}
	if (step == 1) {
		if (a != c.activation_frame || b == 0) {
			++c.activation_rejected;
			c.activation_active = false;
			return;
		}
		c.activation_continuation = b;
		int newest = -1, match = -1;
		unsigned matches = 0;
		for (unsigned i = 0; i < g_ordinary_epoch.count; ++i) {
			const OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[i];
			if (entry.state != 1 || entry.epoch != g_stack_epoch.serial) continue;
			newest = (int)i;
			if (entry.cell == c.activation_frame + 4u) {
				match = (int)i;
				++matches;
			}
		}
		uint8_t classification = 0;
		if (matches == 0) classification = 3;
		else if (matches > 1) classification = 4;
		else if (match == newest) classification = 1;
		else classification = 2;
		c.activation_match = matches == 1 ? match : -1;
		ActivationOwnerSample sample = {};
		sample.frame_a6 = c.activation_frame;
		sample.continuation = b;
		sample.epoch = g_stack_epoch.serial;
		sample.engine = (uint8_t)ei;
		sample.push_site = 0xffu;
		sample.classification = classification;
		if (c.activation_match >= 0) {
			const OrdinaryEpochEntry &entry =
				g_ordinary_epoch.entries[c.activation_match];
			sample.saved_r24 = entry.saved_r24;
			sample.push_site = entry.push_site;
			sample.entry_sequence = entry.sequence;
			sample.continuation_match = entry.saved_r24 == b;
			if (entry.evidence_jsr_complete &&
			    entry.evidence_jsr_sequence == entry.sequence) {
				sample.producer = entry.evidence_jsr_producer;
				sample.target_base = entry.evidence_jsr_target_base;
				sample.producer_join = 1;
				sample.producer_route = entry.evidence_route;
			}
		}
		c.activation_sample = sample;
	}
	if (step == 2 && (a != c.activation_continuation ||
	                  b != c.activation_frame + 8u)) {
		++c.activation_rejected;
		c.activation_active = false;
		return;
	}
	if (step == 3) {
		if (a != c.activation_continuation) {
			++c.activation_rejected;
			c.activation_active = false;
			return;
		}
		ActivationOwnerSample &sample = c.activation_sample;
		if (sample.classification == 1) ++c.strict_top;
		else if (sample.classification == 2) ++c.deeper;
		else if (sample.classification == 3) ++c.absent;
		else ++c.multiple;
		if (c.activation_match < 0) ++c.continuation_no_match;
		else ++(sample.continuation_match ? c.continuation_match :
		                                      c.continuation_mismatch);
		if (sample.producer_join) ++c.producer_join;
		else if (c.activation_match >= 0) ++c.producer_missing;
		activation_owner_tuple_add(sample, c.activation_match);
		if (c.sample_count < kActivationOwnerSampleCapacity)
			c.samples[c.sample_count++] = sample;
		else ++c.sample_overflow;
		++c.activation_completed;
		c.activation_active = false;
		return;
	}
	++c.activation_step;
}

/* The activation arm is a return consumer, not a new authority producer.
 * It can pop only the exact Call68k receipt already bound to the top LINK;
 * r22/r24/r1 remain opcode-named continuity checks and never mint identity. */
bool activation_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b)
{
	static const uint32_t pcs[] = { 0x680688bcu, 0x680688c0u,
		0x680688c4u, 0x680688c8u };
	static const uint32_t ops[] = { 0x83160004u, 0x38360008u,
		0xab780000u, 0x531da2d6u };
	const int ei = ordinary_engine_index(engine);
	if (ei < 0) return false;
	activation_owner_observe(ei, pc, opcode, a, b);

	if (!g_activation.active) {
		if (pc != pcs[0]) return false;
		if (opcode != ops[0]) { ++g_a6_census.wrong_opcode; return true; }
		if (g_a6_pending.kind != A6_COMPOUND_OPTIMIZED_UNLK ||
		    g_a6_pending.step != 2)
			return false; /* common activation population, but no retained LINK */
		if (g_a6_link_count == 0) {
			++g_a6_census.activation_no_authority;
			g_a6_pending = A6Pending();
			a6_alias_invalidate();
			return true;
		}
		A6LinkRecord &link = g_a6_links[g_a6_link_count - 1];
		if (link.frame_a6 != a || !g_a6_alias.valid || !g_a6_alias.ref.is_known() ||
		    g_current_bank.current == DR_BANK_UNKNOWN ||
		    !g_current_bank.ref[g_current_bank.current].same_claim(g_a6_alias.ref) ||
		    g_current_bank.owner != g_a6_alias.owner ||
		    g_current_bank.generation != g_a6_alias.generation) {
			++g_a6_census.activation_unbound;
			activation_abandon(true);
			return true;
		}
		g_activation.active = true;
		g_activation.step = 1;
		g_activation.engine = (uint8_t)ei;
		g_activation.entry_index = 0xffffu;
		g_activation.frame_a6 = link.frame_a6;
		g_activation.epoch = g_stack_epoch.serial;
		if (link.activation_bound &&
		    link.boundary_entry < g_ordinary_epoch.count) {
			OrdinaryEpochEntry &entry =
				g_ordinary_epoch.entries[link.boundary_entry];
			if (entry.state == 1 && entry.sequence != 0 &&
			    entry.boundary_frame == link.boundary_frame &&
			    link.boundary_epoch == g_stack_epoch.serial &&
			    g_state.top().id == link.boundary_frame &&
			    g_state.top().kind == FrameKind::Call68k &&
			    ordinary_boundary_stage_return(entry, ei, link.frame_a6 + 8u)) {
				g_activation.boundary_staged = true;
				g_activation.continuation_known = true;
				g_activation.entry_index = link.boundary_entry;
				g_activation.continuation = entry.saved_r24;
				g_activation.entry_sequence = entry.sequence;
				++g_a6_census.activation_staged;
			}
		}
		if (!g_activation.boundary_staged)
			++g_a6_census.activation_no_authority;
		g_a6_pending = A6Pending();
		++g_a6_census.activation_started;
		return true;
	}

	const unsigned step = g_activation.step;
	if ((step == 1 && pc == pcs[0] && opcode == ops[0] &&
	     a == g_activation.frame_a6) ||
	    (step == 2 && pc == pcs[1] && opcode == ops[1] &&
	     a == g_activation.frame_a6 && b == g_activation.continuation) ||
	    (step == 3 && pc == pcs[2] && opcode == ops[2] &&
	     a == g_activation.continuation && b == g_activation.frame_a6 + 8u)) {
		++g_a6_census.retries;
		return true;
	}
	if (step >= 4 || pc != pcs[step] || opcode != ops[step] ||
	    g_activation.epoch != g_stack_epoch.serial ||
	    (g_activation.boundary_staged &&
	     g_activation.entry_index >= g_ordinary_epoch.count)) {
		if (step < 4 && pc == pcs[step] && opcode != ops[step])
			++g_a6_census.wrong_opcode;
		activation_abandon(false);
		return pc >= pcs[0] && pc <= pcs[3];
	}
	OrdinaryEpochEntry *entry = g_activation.boundary_staged ?
		&g_ordinary_epoch.entries[g_activation.entry_index] : NULL;
	if (entry && (entry->sequence != g_activation.entry_sequence ||
	    entry->state != 1 || g_state.top().id != entry->boundary_frame)) {
		++g_a6_census.activation_unbound;
		activation_abandon(true);
		return true;
	}
	if (step == 1) {
		if (a != g_activation.frame_a6 || b == 0 ||
		    (g_activation.continuation_known &&
		     b != g_activation.continuation)) {
			++g_a6_census.activation_wrong_continuation;
			activation_abandon(true);
			return true;
		}
		g_activation.continuation = b;
		g_activation.continuation_known = true;
	}
	if (step == 2 && (a != g_activation.continuation ||
	                  b != g_activation.frame_a6 + 8u)) {
		++g_a6_census.activation_wrong_stack;
		activation_abandon(true);
		return true;
	}
	if (step == 3) {
		if (a != g_activation.continuation ||
		    (g_activation.boundary_staged &&
		     !ordinary_boundary_finish_return(g_activation.entry_index, ei,
		         g_activation.continuation, g_activation.frame_a6 + 8u))) {
			++g_a6_census.activation_commit_failed;
			activation_abandon(true);
			return true;
		}
		A6LinkRecord link = g_a6_links[--g_a6_link_count];
		a6_alias_invalidate();
		if (entry) {
			entry->state = 2;
			++g_a6_census.activation_boundary_completed;
		}
		++g_a6_census.activation_completed;
		++g_a6_census.optimized_completed;
		++g_a6_census.activation_engine[g_activation.engine][ei];
		g_activation_restore.active = true;
		g_activation_restore.step = 0;
		g_activation_restore.engine = (uint8_t)ei;
		g_activation_restore.saved_a6 = link.saved_a6;
		g_activation_restore.epoch = g_stack_epoch.serial;
		g_activation_restore.prior = link.prior;
		g_activation = ActivationPending();
		return true;
	}
	++g_activation.step;
	return true;
}

bool activation_restore_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a)
{
	if (!g_activation_restore.active) return false;
	static const uint32_t pcs[] = { 0x680688ccu, 0x680688d0u,
		0x680688d4u, 0x680688d8u };
	static const uint32_t ops[] = { 0x537d1b78u, 0x7fa803a6u,
		0xaf780002u, 0x7c761b78u };
	const int ei = ordinary_engine_index(engine);
	const unsigned step = g_activation_restore.step;
	if (step == 3 && ei >= 0 && (uint8_t)ei == g_activation_restore.engine &&
	    g_activation_restore.epoch == g_stack_epoch.serial &&
	    pc == pcs[2] && opcode == ops[2]) {
		++g_a6_census.retries;
		return true;
	}
	if (ei < 0 || (uint8_t)ei != g_activation_restore.engine ||
	    g_activation_restore.epoch != g_stack_epoch.serial || step >= 4 ||
	    pc != pcs[step] || opcode != ops[step] ||
	    (step == 3 && a != g_activation_restore.saved_a6)) {
		++g_a6_census.activation_restore_failed;
		g_activation_restore = ActivationRestorePending();
		a6_alias_invalidate();
		return false;
	}
	if (++g_activation_restore.step == 4) {
		g_a6_alias = g_activation_restore.prior;
		g_activation_restore = ActivationRestorePending();
		++g_a6_census.activation_restore_completed;
	}
	return true;
}

/* Generic bank switch, exact post-plan words c498..c4c4. Every intermediate
 * instruction is named because candidate/successor-only hooks can falsely
 * complete after a taken branch or fault. r6/r7 are checked against the ROM's
 * exact {USP,USP,ISP,MSP} table using the opcode-defined selector bits. */
bool stack_transition_generic(int engine, uint32_t pc, uint32_t opcode,
	uint32_t a, uint32_t b, uint32_t c)
{
	static const uint32_t pcs[] = {
		0x6806c498u, 0x6806c49cu, 0x6806c4a0u, 0x6806c4a4u,
		0x6806c4a8u, 0x6806c4acu, 0x6806c4b0u, 0x6806c4b4u,
		0x6806c4b8u, 0x6806c4bcu, 0x6806c4c0u, 0x6806c4c4u
	};
	static const uint32_t ops[] = {
		0x5327e7beu, 0x5099c636u, 0x88c70000u, 0x7f202120u,
		0x5087a7beu, 0x4f4bd182u, 0x88e70000u, 0x4d08c382u,
		0x7c3f312eu, 0x4d08cb82u, 0x7c3f382eu, 0x4c9a0020u
	};
	static const uint8_t bank[4] = { 0x48, 0x48, 0x4c, 0x50 };
	if (pc == 0x6806c414u && opcode == 0x7c862378u) {
		if (g_generic_step != 0 ||
		    (g_generic_sr_valid && (unsigned)engine != g_generic_engine)) {
			/* Preserve the retained witness in the bounded diagnostic's b field;
			 * the instruction has no semantic operand-b at this site. */
			g_authority_current_b = g_generic_old_sr;
			++g_stack_census.generic_abandoned;
			stack_epoch_invalidate();
			g_generic_step = 0;
			return false;
		}
		/* c414 is also reached by SR-only changes which never enter c498. Until
		 * c498 consumes it, a later same-engine c414 supersedes that uncommitted
		 * witness. Live v02.27 executes 0x2700 then 0x2000 here after reset; treating
		 * the latter as contradictory destroyed authority before the first switch. */
		g_generic_old_sr = a;
		g_generic_sr_valid = true;
		g_generic_engine = (unsigned)engine;
		g_generic_sr_epoch = g_stack_epoch.serial;
		return false;
	}
	if (g_generic_step == 0) {
		if (pc != pcs[0] || opcode != ops[0])
			return false;
		if (!g_generic_sr_valid || g_stack_epoch.state != STACK_EPOCH_VALID ||
		    g_generic_sr_epoch != g_stack_epoch.serial ||
		    (unsigned)engine != g_generic_engine) {
			++g_stack_census.generic_abandoned;
			stack_epoch_invalidate();
			return false;
		}
		g_generic_new_mode = b;
		const DrStackBank source = stack_bank_from_selector(
			bank[(g_generic_new_mode >> 4) & 3u]);
		if (!current_bank_arm(source)) return false;
		g_generic_sr_valid = false;
		g_generic_step = 1;
		++g_stack_census.generic_started;
		return true;
	}
	if ((unsigned)engine != g_generic_engine ||
	    pc != pcs[g_generic_step] || opcode != ops[g_generic_step]) {
		++g_stack_census.generic_abandoned;
		stack_epoch_invalidate();
		g_generic_step = 0;
		return false;
	}
	if (pc == 0x6806c4b8u && c != bank[(g_generic_new_mode >> 4) & 3u]) {
		++g_stack_census.selector_mismatch;
		stack_epoch_invalidate();
		g_generic_step = 0;
		return false;
	}
	if (pc == 0x6806c4c0u && b != bank[(g_generic_old_sr >> 12) & 3u]) {
		++g_stack_census.selector_mismatch;
		stack_epoch_invalidate();
		g_generic_step = 0;
		return false;
	}
	if (++g_generic_step == sizeof(pcs) / sizeof(pcs[0])) {
		/* c498 carries the outgoing internal mode; c414 retained the incoming
		 * architectural SR. Keeping these axes straight prevents selecting the
		 * just-saved source bank and falsely preserving its authority. */
		const DrStackBank old_bank = stack_bank_from_selector(
			bank[(g_generic_new_mode >> 4) & 3u]);
		const DrStackBank new_bank = stack_bank_from_selector(
			bank[(g_generic_old_sr >> 12) & 3u]);
		if (current_bank_transfer(old_bank, new_bank))
			++g_stack_census.generic_completed;
		g_generic_step = 0;
	}
	return true;
}

bool stack_transition_fixed(int engine, uint32_t pc, uint32_t opcode)
{
	static const uint32_t msp_pc[] = {
		0x6806d29cu, 0x6806d2a0u, 0x6806d2a4u, 0x6806d2a8u };
	static const uint32_t msp_op[] = {
		0x903f0050u, 0x57390734u, 0x803f004cu, 0x60c61000u };
	if (g_fixed_kind == 0) {
		if (pc == msp_pc[0] && opcode == msp_op[0]) {
			if (!current_bank_arm(DR_BANK_MSP)) return false;
			g_fixed_kind = 1;
			g_fixed_engine = (unsigned)engine;
			g_fixed_step = 1;
			g_fixed_selected_msp = false;
			++g_stack_census.fixed_started;
			return true;
		}
		if (pc == 0x6806d7b0u && opcode == 0x903f0048u) {
			if (!current_bank_arm(DR_BANK_USP)) return false;
			g_fixed_kind = 2;
			g_fixed_engine = (unsigned)engine;
			g_fixed_step = 1;
			g_fixed_selected_msp = false;
			++g_stack_census.fixed_started;
			return true;
		}
		return false;
	}
	if (g_fixed_kind == 1) {
		if ((unsigned)engine != g_fixed_engine ||
		    pc != msp_pc[g_fixed_step] || opcode != msp_op[g_fixed_step]) {
			++g_stack_census.fixed_abandoned;
			stack_epoch_invalidate();
			g_fixed_kind = g_fixed_step = 0;
			return false;
		}
		if (++g_fixed_step == sizeof(msp_pc) / sizeof(msp_pc[0])) {
			if (current_bank_transfer(DR_BANK_MSP, DR_BANK_ISP))
				++g_stack_census.fixed_completed;
			g_fixed_kind = g_fixed_step = 0;
		}
		return true;
	}
	/* Exception entry admits the decoded optional MSP load but completes only
	 * when execution reaches the exact frame update. A taken d7c8 call cannot
	 * be assumed to return: its first target instruction abandons this record. */
	static const uint32_t exc_pc[] = {
		0x6806d7b4u,0x6806d7b8u,0x6806d7bcu,0x6806d7c0u };
	static const uint32_t exc_op[] = {
		0x803f004cu,0x63390020u,0x4d6b5a42u,0x409b0008u };
	if ((unsigned)engine != g_fixed_engine) {
		++g_stack_census.fixed_abandoned;
		stack_epoch_invalidate();
		g_fixed_kind = g_fixed_step = 0;
		return false;
	}
	if (g_fixed_step <= 4) {
		const unsigned i = g_fixed_step - 1;
		if ((unsigned)engine != g_fixed_engine ||
		    pc != exc_pc[i] || opcode != exc_op[i]) {
			++g_stack_census.fixed_abandoned;
			stack_epoch_invalidate();
			g_fixed_kind = g_fixed_step = 0;
			return false;
		}
		++g_fixed_step;
		return true;
	}
	if (g_fixed_step == 5 && pc == 0x6806d7c4u && opcode == 0x803f0050u) {
		g_fixed_selected_msp = true;
		g_fixed_step = 6;
		return true;
	}
	if ((g_fixed_step == 5 || g_fixed_step == 6) &&
	    pc == 0x6806d7c8u && opcode == 0x4d9f0021u) {
		g_fixed_step = 7;
		return true;
	}
	if (g_fixed_step == 7 && pc == 0x6806d7ccu && opcode == 0xb481fff8u) {
		if (current_bank_transfer(DR_BANK_USP,
		    g_fixed_selected_msp ? DR_BANK_MSP : DR_BANK_ISP)) {
			++g_stack_census.fixed_completed;
			g_exception_bank_receipt = true;
		}
		g_fixed_kind = g_fixed_step = 0;
		return true;
	}
	++g_stack_census.fixed_abandoned;
	stack_epoch_invalidate();
	g_fixed_kind = g_fixed_step = 0;
	return false;
}

bool mixed_context_evidence_site(uint32_t pc)
{
	switch (pc) {
	case 0x6806e14cu: case 0x6806e150u: case 0x6806e154u:
	case 0x6806e190u: case 0x6806e194u: case 0x6806e198u:
	case 0x6806e19cu: case 0x6806e8c4u:
	case 0x6806e1a0u: case 0x6806e1a4u: case 0x6806e1f0u:
	case 0x6806e1f4u: case 0x6806e1f8u: case 0x6806e200u:
	case 0x6806e204u: case 0x6806e228u: case 0x6806e22cu:
	case 0x6806e240u: case 0x6806e244u: case 0x6806e25cu:
	case 0x6806e260u: case 0x6806e274u:
		return true;
	}
	return false;
}

void mixed_context_evidence_observe(int engine, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb)
{
	const int ei = ordinary_engine_index(engine);
	struct Milestone { uint32_t pc, opcode; };
	static const Milestone exact[] = {
		{0x6806e14cu,0x9305003cu},{0x6806e150u,0x90050040u},
		{0x6806e154u,0x91050000u},{0x6806e190u,0x9023010cu},
		{0x6806e194u,0x98030000u},{0x6806e198u,0x3c800020u},
		{0x6806e19cu,0x408a0729u},{0x6806e8c4u,0x0fff0001u},
		{0x6806e1a0u,0x8023010cu},
		{0x6806e1a4u,0x807f0710u},{0x6806e1f0u,0x40960018u},
		{0x6806e1f4u,0x8305003cu},{0x6806e1f8u,0x57390566u},
		{0x6806e200u,0xab780000u},{0x6806e204u,0x4bffebd4u},
		{0x6806e228u,0x8305003cu},{0x6806e22cu,0x4fde9342u},
		{0x6806e240u,0x419e0061u},{0x6806e244u,0x38210100u},
		{0x6806e25cu,0x9305003cu},{0x6806e260u,0x90850040u},
		{0x6806e274u,0x4bfffee0u}
	};
	int site = -1;
	uint32_t expected = 0;
	for (unsigned i = 0; i < sizeof(exact) / sizeof(exact[0]); ++i)
		if (exact[i].pc == pc) { site = (int)i; expected = exact[i].opcode; break; }
	MixedContextEvidenceCensus &c = g_mixed_context_evidence;
	if (ei < 0) {
		++c.engine_mismatch;
		return;
	}
	if (!expected || opcode != expected) {
		++c.wrong_opcode;
		if (site >= 0) {
			++c.site_opcode_mismatch[site];
			unsigned slot = 0;
			for (; slot < kMixedContextOpcodeCapacity; ++slot) {
				MixedContextOpcodeTuple &t = c.mismatch_opcode[site][slot];
				if (t.hits && t.opcode == opcode) { ++t.hits; break; }
				if (!t.hits) { t.opcode = opcode; t.hits = 1; break; }
			}
			if (slot == kMixedContextOpcodeCapacity)
				++c.mismatch_opcode_overflow[site];
		}
		return;
	}
	++c.site_exact[site];
	auto newest = [&](uint8_t step, uint32_t key, uint64_t version,
	                  bool require_context) -> MixedContextEvidenceReceipt * {
		MixedContextEvidenceReceipt *found = 0;
		bool other_engine = false;
		unsigned matches = 0;
		for (unsigned i = 0; i < kMixedContextCapacity; ++i) {
			MixedContextEvidenceReceipt &r = c.receipt[i];
			if (!r.active || r.step != step)
				continue;
			if (require_context && (r.context_key != key ||
			    (version && r.context_version != version))) continue;
			if (r.engine != (uint8_t)ei) { other_engine = true; continue; }
			++matches;
			if (!found || r.sequence > found->sequence) found = &r;
		}
		if (require_context && matches > 1) {
			++c.ambiguity;
			return 0;
		}
		if (!found && other_engine) ++c.engine_mismatch;
		return found;
	};
	auto advance = [&](uint8_t from, uint8_t to) -> MixedContextEvidenceReceipt * {
		MixedContextEvidenceReceipt *r = newest(from, 0, 0, false);
		if (!r) { ++c.untracked; return 0; }
		r->step = to;
		return r;
	};
	if (pc == 0x6806e14cu) {
		MixedContextEvidenceReceipt *r = 0;
		for (unsigned i = 0; i < kMixedContextCapacity; ++i)
			if (!c.receipt[i].active) { r = &c.receipt[i]; break; }
		if (!r) { ++c.overflow; return; }
		*r = MixedContextEvidenceReceipt();
		r->active = true; r->step = 1; r->engine = (uint8_t)ei;
		r->cell = opb + 0x3cu; r->saved_r24 = opa;
		r->sequence = ++c.next_sequence;
		r->context_incarnation = g_nk_context_incarnation;
		r->bank = (uint8_t)g_current_bank.current; r->owner = g_current_bank.owner;
		r->bank_generation = g_current_bank.generation;
		if (g_current_bank.current != DR_BANK_UNKNOWN)
			r->stack = g_current_bank.ref[g_current_bank.current];
		if (g_state.depth()) {
			r->top_frame = g_state.top().id;
			r->top_kind = (uint8_t)g_state.top().kind;
		}
		++c.started;
		return;
	}
	if (pc == 0x6806e150u) {
		MixedContextEvidenceReceipt *r = newest(1,0,0,false);
		if (!r) { ++c.untracked; return; }
		if (opb + 0x3cu != r->cell) { ++c.cell_mismatch; return; }
		r->step=2; return;
	}
	if (pc == 0x6806e190u) {
		MixedContextEvidenceReceipt *a = newest(27,0,0,false);
		MixedContextEvidenceReceipt *b = newest(2,0,0,false);
		MixedContextEvidenceReceipt *r = !a ? b : (!b || a->sequence > b->sequence ? a : b);
		if (!r) { ++c.untracked; return; }
		r->context_key=opa;
		r->context_version=g_context_version + 1u;
		r->context_incarnation=g_nk_context_incarnation;
		r->step=3; return;
	}
	if (pc == 0x6806e194u) {
		MixedContextEvidenceReceipt *r = newest(3,opa,0,true);
		if (!r) { ++c.untracked; return; }
		r->step=4; return;
	}
	if (pc == 0x6806e198u) { advance(4,5); return; }
	if (pc == 0x6806e19cu) { advance(5,6); rac_child_milestone((uint8_t)ei,pc,opa); return; }
	if (pc == 0x6806e8c4u) {
		/* The manifest-authenticated arena word is the twui slot-1 gateway.
		 * Its native excursion returns through LR directly at e1a0; branch forms
		 * seen at other coordinates must not be projected onto this arena PC. */
		advance(6,8); rac_child_milestone((uint8_t)ei,pc,opa);
		return;
	}
	if (pc == 0x6806e1a0u) {
		const int slot = context_receipt_find(opa);
		if (slot < 0) {
			MixedContextEvidenceReceipt *r = newest(8,opa,0,true);
			if (r) {
				r->active = false;
				++c.excluded;
				++c.exclude_missing_receipt;
			} else ++c.untracked;
			return;
		}
		const uint64_t version = g_context_receipts[slot].version;
		MixedContextEvidenceReceipt *r = newest(8,opa,version,true);
		if (!r) { ++c.untracked; return; }
		r->step=9; return;
	}
	if (pc == 0x6806e1a4u) {
		/* Evidence dispatch runs before context_receipt_observe.  An active typed
		 * transaction makes this a join candidate; only the later successful
		 * authoritative commit notification seals it.  Untyped fallback is an
		 * honest exclusion, never a reason to strand this bounded receipt. */
		if (!g_context_restore.active || !g_context_restore.typed ||
		    !g_context_restore.version || g_context_restore.key != opb) {
			MixedContextEvidenceReceipt *r = newest(9,opb,0,true);
			if (!r) { ++c.untracked; return; }
			r->active = false;
			++c.excluded;
			if (!g_context_restore.active) ++c.exclude_no_active;
			else if (!g_context_restore.typed) ++c.exclude_untyped;
			else if (!g_context_restore.version) ++c.exclude_zero_version;
			else ++c.exclude_wrong_key;
			return;
		}
		MixedContextEvidenceReceipt *r =
			newest(9,opb,g_context_restore.version,true);
		if (!r) { ++c.untracked; return; }
		r->step=10; return;
	}
	if (pc == 0x6806e1f0u) {
		MixedContextEvidenceReceipt *r = newest(10,0,0,false);
		if (!r) { ++c.untracked; return; }
		const bool epoch_ok = g_stack_epoch.state == STACK_EPOCH_VALID;
		const bool incarnation_ok =
			g_nk_context_incarnation == r->context_incarnation;
		const bool bank_ok = g_current_bank.current != DR_BANK_UNKNOWN &&
			g_current_bank.current == (DrStackBank)r->bank;
		const bool owner_ok = g_current_bank.owner == r->owner;
		const bool generation_ok =
			g_current_bank.generation == r->bank_generation;
		const bool stack_ok = bank_ok &&
			r->stack.same_claim(g_current_bank.ref[g_current_bank.current]);
		const bool top_present = g_state.depth() != 0;
		const bool top_frame_ok = top_present && r->top_frame == g_state.top().id;
		const bool top_kind_ok = top_present &&
			r->top_kind == (uint8_t)g_state.top().kind;
		if (!epoch_ok) ++c.changed_epoch;
		if (!incarnation_ok) ++c.changed_incarnation;
		if (!bank_ok) ++c.changed_bank;
		if (!owner_ok) ++c.changed_owner;
		if (!generation_ok) ++c.changed_generation;
		if (!stack_ok) ++c.changed_stack;
		if (!top_present) ++c.changed_top_absent;
		if (top_present && !top_frame_ok) ++c.changed_top_frame;
		if (top_present && !top_kind_ok) ++c.changed_top_kind;
		if (!r->context_joined) {
			++c.context_receipt_loss;
			r->active=false;
			return;
		}
		r->step=11; return;
	}
	if (pc == 0x6806e1f4u || pc == 0x6806e228u) {
		MixedContextEvidenceReceipt *r = newest(11,0,0,false);
		if (!r) { ++c.untracked; return; }
		if (opa + 0x3cu != r->cell) { ++c.cell_mismatch; return; }
		if (pc == 0x6806e1f4u) r->step=12;
		else { r->step=20; ++c.redispatch; }
		return;
	}
	if (pc == 0x6806e1f8u) { advance(12,13); return; }
	/* The resumed cursor at e200 is mutable across RunAlternateContext.  The
	 * exact opcode advances the receipt, but its numeric r24 is not authority. */
	if (pc == 0x6806e200u) { advance(13,14); return; }
	if (pc == 0x6806e204u) {
		MixedContextEvidenceReceipt *r=advance(14,15);
		if (r) { ++c.terminal; r->active=false; }
		return;
	}
	if (pc == 0x6806e22cu) { advance(20,21); return; }
	if (pc == 0x6806e240u) { advance(21,22); return; }
	if (pc == 0x6806e244u) { advance(22,23); return; }
	if (pc == 0x6806e25cu) {
		MixedContextEvidenceReceipt *a=newest(23,0,0,false);
		MixedContextEvidenceReceipt *b=newest(21,0,0,false);
		MixedContextEvidenceReceipt *r=!a?b:(!b||a->sequence>b->sequence?a:b);
		if (!r) { ++c.untracked; return; }
		if (opb + 0x3cu != r->cell) { ++c.cell_mismatch; return; }
		r->step=24; return;
	}
	if (pc == 0x6806e260u) { advance(24,25); return; }
	if (pc == 0x6806e274u) { advance(25,26); return; }
	if (pc == 0x6806e154u) {
		MixedContextEvidenceReceipt *r=advance(26,27);
		if (r) ++c.cycles;
		return;
	}
	++c.untracked;
}

void stack_transition_report()
{
	if (g_stack_transition_gate <= 0)
		return;
	/* An enter can stage before Execute68k starts but never reach its commit
	 * call.  Abort that exact pending transaction at shutdown; leaving it live
	 * would make the diagnostic say pending=0 while BoundaryState disagrees. */
	if (g_host_reentry_depth < kHostReentryCapacity) {
		HostReentryEntry &entry = g_host_reentry[g_host_reentry_depth];
		if (entry.active && !entry.committed) {
			if (g_state.has_pending() && g_state.pending().id == entry.txn)
				g_state.abort_pending(entry.txn);
			entry = HostReentryEntry();
			++g_host_reentry_census.pending;
			++g_host_reentry_census.pending_shutdown;
		}
	}
	for (unsigned i = 0; i < kMixedContextCapacity; ++i) {
		if (!g_mixed_context_evidence.receipt[i].active) continue;
		++g_mixed_context_evidence.pending_shutdown;
		const unsigned step = g_mixed_context_evidence.receipt[i].step;
		if (step < kMixedContextStepCount)
			++g_mixed_context_evidence.pending_step[step];
		g_mixed_context_evidence.receipt[i].active = false;
	}
	for (unsigned i=0;i<kRacChildCapacity;++i) {
		if (!g_rac_child[i].active) continue;
		g_rac_child[i].active=false;
		++g_rac_child_census.pending_shutdown;
	}
	if (g_rac_rfi_receipt.active) {
		++g_rac_rfi_census.pending_shutdown;
		g_rac_rfi_receipt=RacRfiReturnReceipt();
	}
	if (g_rac_scheduler_save.active) {
		++g_rac_scheduler_save_census.pending_shutdown;
		g_rac_scheduler_save=RacSchedulerSavePending();
	}
	g_rac_scoped_active=-1;
	for (unsigned i = 0; i < 2; ++i) {
		if (g_rte_prelude[i]) { ++g_rte.pending_shutdown; g_rte_prelude[i] = false; }
	}
	if (g_ordinary_jsr.active) {
		++g_ordinary_jsr.pending_shutdown;
		g_ordinary_jsr.active = false;
		current_bank_invalidate();
	}
	if (g_activation_owner.jsr.active) {
		++g_activation_owner.jsr_pending_shutdown;
		g_activation_owner.jsr = GenericJsrEvidencePending();
	}
	if (g_activation_owner.pc_relative_jsr.active) {
		if (g_activation_owner.pc_relative_jsr.expected == 1)
			++g_activation_owner.pc_relative_jsr_alternate;
		else {
			++g_activation_owner.pc_relative_jsr_pending_shutdown;
			if (g_activation_owner.pc_relative_jsr.authority_staged) {
				ordinary_boundary_abort();
				++g_activation_owner.admitted_rejected;
			}
		}
		g_activation_owner.pc_relative_jsr = PcRelativeJsrEvidencePending();
	}
	if (g_activation_owner.activation_active) {
		++g_activation_owner.activation_pending_shutdown;
		g_activation_owner.activation_active = false;
	}
	if (g_activation.active) {
		++g_a6_census.pending_shutdown;
		g_activation = ActivationPending();
	}
	if (g_activation_restore.active) {
		++g_a6_census.pending_shutdown;
		g_activation_restore = ActivationRestorePending();
		a6_alias_invalidate();
	}
	for (unsigned i = 0; i < kRteWindowCapacity; ++i) {
		if (g_rte.windows[i].active) {
			++g_rte.pending_shutdown;
			g_rte.windows[i].active = false;
		}
	}
	if (g_exception_pending.active) {
		++g_exception_census.pending_shutdown;
		exception_boundary_abort(false);
		stack_epoch_invalidate();
	}
	if (g_exception_lifetime.pending.active) {
		++g_exception_lifetime.pending_shutdown;
		exception_shadow_abort();
	}
	if (g_exception_lifetime.rte_boundary.active) {
		++g_exception_lifetime.pending_shutdown;
		rte_boundary_fail();
	}
	for (unsigned i = 0; i < 2; ++i)
		if (g_exception_lifetime.rte_format[i].active ||
		    g_exception_lifetime.rte_format[i].complete) {
			++g_exception_lifetime.pending_shutdown;
			++g_exception_lifetime.format0_pending_shutdown;
			g_exception_lifetime.rte_format[i] = RteFormatPrelude();
		}
	if (g_exception_lifetime.aline_slot.active) {
		++g_exception_lifetime.pending_shutdown;
		++g_exception_lifetime.aline_slot_abandoned;
		g_exception_lifetime.aline_slot = AlineSlotPending();
	}
	if (g_exception_lifetime.aline_rts.active) {
		++g_exception_lifetime.pending_shutdown;
		g_exception_lifetime.aline_rts = AlineRtsPending();
	}
	if (g_exception_lifetime.aline_rtd.active) {
		++g_exception_lifetime.pending_shutdown;
		++g_exception_lifetime.aline_rtd_pending_shutdown;
		g_exception_lifetime.aline_rtd = AlineRtdPending();
	}
	if (g_exception_lifetime.aline_boundary_slot.active ||
	    g_exception_lifetime.aline_boundary_return.active) {
		++g_exception_lifetime.pending_shutdown;
		if (g_exception_lifetime.aline_boundary_return.staged)
			g_state.abort_pending(g_exception_lifetime.aline_boundary_return.txn);
		g_exception_lifetime.aline_boundary_slot = AlineBoundarySlotPending();
		g_exception_lifetime.aline_boundary_return = AlineBoundaryReturnPending();
		stack_epoch_invalidate();
	}
	for (unsigned i = 0; i < kExceptionRetireWindowCapacity; ++i)
		if (g_exception_lifetime.windows[i].active) {
			++g_exception_lifetime.pending_shutdown;
			g_exception_lifetime.windows[i].active = false;
		}
	if (g_boundary_pending.active) {
		++g_boundary_census.pending_shutdown;
		ordinary_boundary_abort();
		current_bank_invalidate();
	}
	uint64_t reject_sum = 0;
	for (unsigned i = 0; i < kStackTransitionAdapterCount; ++i)
		reject_sum += g_stack_census.rejects[i].hits;
	if (g_r1_base.active) {
		++g_r1_base.pending_shutdown;
		stack_epoch_invalidate();
	}
	if (g_r1_relocation.active) {
		++g_r1_relocation.pending_shutdown;
		stack_epoch_invalidate();
	}
	if (g_a6_pending.kind != A6_COMPOUND_NONE) {
		++g_a6_census.pending_shutdown;
		g_a6_pending = A6Pending();
		a6_alias_invalidate();
	}
	if (g_a5.active) {
		++g_a5_census.pending_shutdown;
		g_a5 = A5Temp();
	}
	if (g_context_save.active) {
		++g_context_census.pending_shutdown;
		context_boundary_abort(g_context_save.boundary_staged,
			g_context_save.boundary_txn, &g_context_census.boundary_reject);
		g_context_save = ContextPending();
	}
	if (g_context_restore.active) {
		++g_context_census.pending_shutdown;
		context_boundary_abort(g_context_restore.boundary_staged,
			g_context_restore.boundary_txn, &g_context_census.boundary_reject);
		g_context_restore = ContextPending();
		stack_epoch_invalidate();
	}
	if (g_nk_context_pending.kind) {
		++g_nk_context_census.pending_shutdown;
		context_boundary_abort(g_nk_context_pending.boundary_staged,
			g_nk_context_pending.boundary_txn,
			&g_nk_context_census.boundary_reject);
		g_nk_context_pending = NkContextPending();
	}
	const bool pending = g_stack_pending.active || g_movec_pending.active || g_reset_step ||
		g_bank_transfer.active ||
		g_generic_step != 0 || g_fixed_kind != 0;
	if (pending) {
		++g_stack_epoch.pending_shutdown;
		stack_epoch_invalidate();
	}
	const bool loss = pending || g_stack_census.abandoned ||
		g_stack_census.generic_abandoned || g_stack_census.explicit_reject_hits ||
		g_stack_census.fixed_abandoned ||
		g_stack_census.movec_abandoned ||
		g_stack_census.reset_abandoned || g_stack_census.reset_base_mismatch ||
		reject_sum != g_stack_census.explicit_reject_hits ||
		g_stack_census.identity_mismatch || g_stack_census.opcode_mismatch ||
		g_stack_census.tuple_overflow || g_stack_census.selector_mismatch ||
		g_stack_epoch.boundary_censor_failures ||
		g_current_bank.mismatch || g_current_bank.unclassified ||
		g_exception_census.unknown_bank || g_exception_census.overlap ||
		g_exception_census.wrong_order || g_exception_census.wrong_opcode ||
		g_exception_census.wrong_value || g_exception_census.engine_mismatch ||
		g_exception_census.stage_failed || g_exception_census.validate_failed ||
		g_exception_census.mark_failed || g_exception_census.commit_failed ||
		g_exception_census.epoch_loss || g_exception_census.pending_shutdown ||
		g_exception_census.overflow || g_a6_census.wrong_order ||
		g_a6_census.wrong_opcode || g_a6_census.wrong_value ||
		g_a6_census.engine_mismatch || g_a6_census.overlap ||
		g_a6_census.overflow || g_a6_census.pending_shutdown ||
		g_a5_census.wrong_order || g_a5_census.wrong_opcode ||
		g_a5_census.wrong_value || g_a5_census.engine_mismatch ||
		g_a5_census.pending_shutdown || g_context_census.missing ||
		g_context_census.wrong_order || g_context_census.wrong_opcode ||
		g_context_census.wrong_value || g_context_census.engine_mismatch ||
		g_context_census.overlap || g_context_census.capacity ||
		g_context_census.version_mismatch || g_context_census.context_mismatch ||
		g_context_census.pending_shutdown || g_context_census.boundary_reject ||
		(g_stack_census.engine_instructions[NS_DR_STACK_ENGINE_JIT] == 0 &&
		 g_stack_census.engine_instructions[NS_DR_STACK_ENGINE_INTERP] == 0);
	fprintf(stderr, "[DR-STACK-TRANSITION] verdict=%s identity=%s "
	        "jit_live=%llu interp_live=%llu started=%llu completed=%llu "
	        "abandoned=%llu pending=%u semantic=%llu explicit_reject=%llu "
	        "generic=%llu/%llu generic_abandoned=%llu selector_mismatch=%llu "
	        "fixed=%llu/%llu fixed_abandoned=%llu "
	        "movec_vbr=%llu/%llu movec_stack=%llu movec_abandoned=%llu "
	        "reset=%llu/%llu reset_abandoned=%llu reset_base_mismatch=%llu "
	        "opcode_mismatch=%llu identity_mismatch=%llu tuples=%u "
	        "tuple_overflow=%llu reject_accounted=%llu/%llu\n",
	        loss ? "INCONCLUSIVE" : "PASS",
	        g_stack_census.identity_mismatch ? "mismatch" : "v02.27-exact",
	        (unsigned long long)g_stack_census.engine_instructions[NS_DR_STACK_ENGINE_JIT],
	        (unsigned long long)g_stack_census.engine_instructions[NS_DR_STACK_ENGINE_INTERP],
	        (unsigned long long)g_stack_census.started,
	        (unsigned long long)g_stack_census.completed,
	        (unsigned long long)g_stack_census.abandoned, pending ? 1u : 0u,
	        (unsigned long long)g_stack_census.semantic_hits,
	        (unsigned long long)g_stack_census.explicit_reject_hits,
	        (unsigned long long)g_stack_census.generic_completed,
	        (unsigned long long)g_stack_census.generic_started,
	        (unsigned long long)g_stack_census.generic_abandoned,
	        (unsigned long long)g_stack_census.selector_mismatch,
	        (unsigned long long)g_stack_census.fixed_completed,
	        (unsigned long long)g_stack_census.fixed_started,
	        (unsigned long long)g_stack_census.fixed_abandoned,
	        (unsigned long long)g_stack_census.movec_vbr_completed,
	        (unsigned long long)g_stack_census.movec_started,
	        (unsigned long long)g_stack_census.movec_stack_completed,
	        (unsigned long long)g_stack_census.movec_abandoned,
	        (unsigned long long)g_stack_census.reset_completed,
	        (unsigned long long)g_stack_census.reset_started,
	        (unsigned long long)g_stack_census.reset_abandoned,
	        (unsigned long long)g_stack_census.reset_base_mismatch,
	        (unsigned long long)g_stack_census.opcode_mismatch,
	        (unsigned long long)g_stack_census.identity_mismatch,
	        g_stack_census.tuple_count,
	        (unsigned long long)g_stack_census.tuple_overflow,
	        (unsigned long long)reject_sum,
	        (unsigned long long)g_stack_census.explicit_reject_hits);
	for (unsigned i = 0; i < kStackTransitionAdapterCount; ++i) {
		const StackTransitionCensus::RejectEvidence &r = g_stack_census.rejects[i];
		if (r.hits == 0)
			continue;
		const StackTransitionAdapter &a = kStackTransitionAdapters[i];
		fprintf(stderr, "[DR-STACK-REJECT] pc=%08x opcode=%08x kind=%u "
		        "hits=%llu first=%08x/%08x/%08x varied=%u\n",
		        a.pc, a.opcode, a.kind, (unsigned long long)r.hits,
		        r.first_a, r.first_b, r.first_c, r.varied ? 1u : 0u);
	}
	fprintf(stderr, "[DR-STACK-EPOCH] verdict=%s state=%s serial=%llu "
	        "opens=%llu rotations=%llu suspensions=%llu invalidations=%llu repeated=%llu "
	        "boundary_censors=%llu censored_frames=%llu censor_failures=%llu "
	        "pending_shutdown=%llu authority=none\n",
	        (!loss && g_stack_epoch.state == STACK_EPOCH_VALID) ? "PASS" : "INCONCLUSIVE",
	        stack_epoch_state_name(),
	        (unsigned long long)g_stack_epoch.serial,
	        (unsigned long long)g_stack_epoch.opens,
	        (unsigned long long)g_stack_epoch.rotations,
	        (unsigned long long)g_stack_epoch.suspensions,
	        (unsigned long long)g_stack_epoch.invalidations,
	        (unsigned long long)g_stack_epoch.repeated_invalidations,
	        (unsigned long long)g_stack_epoch.boundary_censors,
	        (unsigned long long)g_stack_epoch.boundary_censored_frames,
	        (unsigned long long)g_stack_epoch.boundary_censor_failures,
	        (unsigned long long)g_stack_epoch.pending_shutdown);
	fprintf(stderr, "[DR-CURRENT-BANK] verdict=%s current=%u known=%u "
	        "refs=%u/%u/%u transfers=%llu kk=%llu ku=%llu uk=%llu uu=%llu "
	        "mismatch=%llu unclassified=%llu movec_nonbank=%llu "
	        "authority=typed-only\n",
	        (!loss && g_stack_epoch.state == STACK_EPOCH_VALID) ? "PASS" : "INCONCLUSIVE",
	        (unsigned)g_current_bank.current,
	        (g_current_bank.current != DR_BANK_UNKNOWN &&
	         g_current_bank.ref[g_current_bank.current].is_known()) ? 1u : 0u,
	        g_current_bank.ref[DR_BANK_USP].is_known() ? 1u : 0u,
	        g_current_bank.ref[DR_BANK_ISP].is_known() ? 1u : 0u,
	        g_current_bank.ref[DR_BANK_MSP].is_known() ? 1u : 0u,
	        (unsigned long long)g_current_bank.transfers,
	        (unsigned long long)g_current_bank.known_to_known,
	        (unsigned long long)g_current_bank.known_to_unknown,
	        (unsigned long long)g_current_bank.unknown_to_known,
	        (unsigned long long)g_current_bank.unknown_to_unknown,
	        (unsigned long long)g_current_bank.mismatch,
	        (unsigned long long)g_current_bank.unclassified,
	        (unsigned long long)g_current_bank.movec_nonbank);
	fprintf(stderr, "[DR-HOST-REENTRY] verdict=%s depth=%u entered=%llu committed=%llu "
	        "exited=%llu nested=%llu no_authority=%llu stale=%llu wrong_owner=%llu "
	        "wrong_top=%llu pending=%llu capacity=%llu missing_exec_return=%llu "
	        "censored=%llu epoch_invalid=%llu bank_unknown=%llu bank_ref_unknown=%llu "
	        "stack_authority_missing=%llu stream_unknown=%llu owner_mismatch=%llu "
	        "generation_mismatch=%llu stack_mismatch=%llu "
	        "pending_shutdown=%llu authority=inherited-typed\n",
	        (g_host_reentry_census.entered != 0 &&
	         g_host_reentry_census.entered == g_host_reentry_census.committed &&
	         g_host_reentry_census.committed == g_host_reentry_census.exited &&
	         g_host_reentry_depth == 0 && !g_host_reentry_census.no_authority &&
	         !g_host_reentry_census.stale && !g_host_reentry_census.wrong_owner &&
	         !g_host_reentry_census.wrong_top && !g_host_reentry_census.pending &&
	         !g_host_reentry_census.capacity &&
	         !g_host_reentry_census.missing_exec_return) ? "PASS" : "INCONCLUSIVE",
	        g_host_reentry_depth,
	        (unsigned long long)g_host_reentry_census.entered,
	        (unsigned long long)g_host_reentry_census.committed,
	        (unsigned long long)g_host_reentry_census.exited,
	        (unsigned long long)g_host_reentry_census.nested,
	        (unsigned long long)g_host_reentry_census.no_authority,
	        (unsigned long long)g_host_reentry_census.stale,
	        (unsigned long long)g_host_reentry_census.wrong_owner,
	        (unsigned long long)g_host_reentry_census.wrong_top,
	        (unsigned long long)g_host_reentry_census.pending,
	        (unsigned long long)g_host_reentry_census.capacity,
	        (unsigned long long)g_host_reentry_census.missing_exec_return,
	        (unsigned long long)g_host_reentry_census.censored,
	        (unsigned long long)g_host_reentry_census.epoch_invalid,
	        (unsigned long long)g_host_reentry_census.bank_unknown,
	        (unsigned long long)g_host_reentry_census.bank_ref_unknown,
	        (unsigned long long)g_host_reentry_census.stack_authority_missing,
	        (unsigned long long)g_host_reentry_census.stream_unknown,
	        (unsigned long long)g_host_reentry_census.owner_mismatch,
	        (unsigned long long)g_host_reentry_census.generation_mismatch,
	        (unsigned long long)g_host_reentry_census.stack_mismatch,
	        (unsigned long long)g_host_reentry_census.pending_shutdown);
	const bool mixed_lossless = g_mixed_context_evidence.started != 0 &&
		g_mixed_context_evidence.started == g_mixed_context_evidence.terminal +
			g_mixed_context_evidence.excluded +
			g_mixed_context_evidence.context_receipt_loss +
			g_mixed_context_evidence.pending_shutdown &&
		!g_mixed_context_evidence.wrong_order &&
		!g_mixed_context_evidence.wrong_opcode &&
		!g_mixed_context_evidence.engine_mismatch &&
		!g_mixed_context_evidence.cell_mismatch &&
		!g_mixed_context_evidence.context_receipt_loss &&
		!g_mixed_context_evidence.ambiguity &&
		!g_mixed_context_evidence.overflow &&
		!g_mixed_context_evidence.pending_shutdown;
	fprintf(stderr, "[DR-MIXED-CONTEXT-EVIDENCE] verdict=%s started=%llu "
	        "terminal=%llu redispatch=%llu cycles=%llu wrong_order=%llu "
	        "wrong_opcode=%llu engine_mismatch=%llu cell_mismatch=%llu "
	        "excluded=%llu context_receipt_loss=%llu ambiguity=%llu overflow=%llu "
	        "untracked=%llu pending_shutdown=%llu "
	        "static_grammar=verified authority=none "
	        "boundary_mutation=0 numeric_mint=0\n",
	        mixed_lossless ? "PASS" : "INCONCLUSIVE",
	        (unsigned long long)g_mixed_context_evidence.started,
	        (unsigned long long)g_mixed_context_evidence.terminal,
	        (unsigned long long)g_mixed_context_evidence.redispatch,
	        (unsigned long long)g_mixed_context_evidence.cycles,
	        (unsigned long long)g_mixed_context_evidence.wrong_order,
	        (unsigned long long)g_mixed_context_evidence.wrong_opcode,
	        (unsigned long long)g_mixed_context_evidence.engine_mismatch,
	        (unsigned long long)g_mixed_context_evidence.cell_mismatch,
	        (unsigned long long)g_mixed_context_evidence.excluded,
	        (unsigned long long)g_mixed_context_evidence.context_receipt_loss,
	        (unsigned long long)g_mixed_context_evidence.ambiguity,
	        (unsigned long long)g_mixed_context_evidence.overflow,
	        (unsigned long long)g_mixed_context_evidence.untracked,
	        (unsigned long long)g_mixed_context_evidence.pending_shutdown);
	fprintf(stderr, "[DR-MIXED-CONTEXT-EXCLUSION] missing_receipt=%llu "
	        "no_active=%llu untyped=%llu zero_version=%llu wrong_key=%llu "
	        "receipt_loss=%llu accounted=%llu/%llu balanced=%u gap=%lld "
	        "authority=none boundary_mutation=0\n",
	        (unsigned long long)g_mixed_context_evidence.exclude_missing_receipt,
	        (unsigned long long)g_mixed_context_evidence.exclude_no_active,
	        (unsigned long long)g_mixed_context_evidence.exclude_untyped,
	        (unsigned long long)g_mixed_context_evidence.exclude_zero_version,
	        (unsigned long long)g_mixed_context_evidence.exclude_wrong_key,
	        (unsigned long long)g_mixed_context_evidence.context_receipt_loss,
	        (unsigned long long)(g_mixed_context_evidence.terminal +
	            g_mixed_context_evidence.excluded +
	            g_mixed_context_evidence.context_receipt_loss +
	            g_mixed_context_evidence.pending_shutdown),
	        (unsigned long long)g_mixed_context_evidence.started,
	        (unsigned)(g_mixed_context_evidence.started ==
	            g_mixed_context_evidence.terminal +
	            g_mixed_context_evidence.excluded +
	            g_mixed_context_evidence.context_receipt_loss +
	            g_mixed_context_evidence.pending_shutdown),
	        (long long)g_mixed_context_evidence.started -
	            (long long)(g_mixed_context_evidence.terminal +
	            g_mixed_context_evidence.excluded +
	            g_mixed_context_evidence.context_receipt_loss +
	            g_mixed_context_evidence.pending_shutdown));
	fprintf(stderr, "[DR-MIXED-CONTEXT-TRANSFER] epoch=%llu incarnation=%llu "
	        "bank=%llu owner=%llu generation=%llu stack=%llu top_absent=%llu "
	        "top_frame=%llu top_kind=%llu classification=before-after "
	        "authority=none boundary_mutation=0 numeric_mint=0\n",
	        (unsigned long long)g_mixed_context_evidence.changed_epoch,
	        (unsigned long long)g_mixed_context_evidence.changed_incarnation,
	        (unsigned long long)g_mixed_context_evidence.changed_bank,
	        (unsigned long long)g_mixed_context_evidence.changed_owner,
	        (unsigned long long)g_mixed_context_evidence.changed_generation,
	        (unsigned long long)g_mixed_context_evidence.changed_stack,
	        (unsigned long long)g_mixed_context_evidence.changed_top_absent,
	        (unsigned long long)g_mixed_context_evidence.changed_top_frame,
	        (unsigned long long)g_mixed_context_evidence.changed_top_kind);
	static const uint32_t mixed_sites[kMixedContextSiteCount] = {
		0x6806e14cu,0x6806e150u,0x6806e154u,0x6806e190u,
		0x6806e194u,0x6806e198u,0x6806e19cu,0x6806e8c4u,
		0x6806e1a0u,0x6806e1a4u,0x6806e1f0u,
		0x6806e1f4u,0x6806e1f8u,0x6806e200u,0x6806e204u,
		0x6806e228u,0x6806e22cu,0x6806e240u,0x6806e244u,
		0x6806e25cu,0x6806e260u,0x6806e274u
	};
	for (unsigned i = 0; i < kMixedContextSiteCount; ++i)
	{
		fprintf(stderr, "[DR-MIXED-CONTEXT-SITE] pc=%08x exact=%llu "
		        "opcode_mismatch=%llu raw=%llu opcode_tuple_overflow=%llu "
		        "authority=none\n", mixed_sites[i],
		        (unsigned long long)g_mixed_context_evidence.site_exact[i],
		        (unsigned long long)g_mixed_context_evidence.site_opcode_mismatch[i],
		        (unsigned long long)(g_mixed_context_evidence.site_exact[i] +
		            g_mixed_context_evidence.site_opcode_mismatch[i]),
		        (unsigned long long)g_mixed_context_evidence.mismatch_opcode_overflow[i]);
		for (unsigned j = 0; j < kMixedContextOpcodeCapacity; ++j) {
			const MixedContextOpcodeTuple &t =
				g_mixed_context_evidence.mismatch_opcode[i][j];
			if (!t.hits) continue;
			fprintf(stderr, "[DR-MIXED-CONTEXT-OPCODE] pc=%08x "
			        "observed=%08x hits=%llu accepted=0 authority=none\n",
			        mixed_sites[i], t.opcode, (unsigned long long)t.hits);
		}
	}
	for (unsigned i = 0; i < kMixedContextStepCount; ++i)
		if (g_mixed_context_evidence.pending_step[i])
			fprintf(stderr, "[DR-MIXED-CONTEXT-PENDING] step=%u hits=%llu "
			        "authority=none\n", i,
			        (unsigned long long)g_mixed_context_evidence.pending_step[i]);
	fprintf(stderr, "[DR-CONTEXT-RECEIPT] verdict=%s retained=%u/%u "
	        "save=%llu/%llu restore=%llu/%llu engine=%llu/%llu/%llu/%llu "
	        "retries=%llu superseded=%llu missing=%llu wrong_order=%llu "
	        "wrong_opcode=%llu wrong_value=%llu engine_mismatch=%llu "
	        "overlap=%llu capacity=%llu version_mismatch=%llu context_mismatch=%llu "
	        "pending_shutdown=%llu boundary=%llu/%llu rejected=%llu "
	        "authority=typed-keyed-reusable numeric_mint=0\n",
	        loss ? "INCONCLUSIVE" : "PASS", g_context_receipt_count,
	        kContextReceiptCapacity,
	        (unsigned long long)g_context_census.save_completed,
	        (unsigned long long)g_context_census.save_started,
	        (unsigned long long)g_context_census.restore_completed,
	        (unsigned long long)g_context_census.restore_started,
	        (unsigned long long)g_context_census.engine[0][0],
	        (unsigned long long)g_context_census.engine[0][1],
	        (unsigned long long)g_context_census.engine[1][0],
	        (unsigned long long)g_context_census.engine[1][1],
	        (unsigned long long)g_context_census.retries,
	        (unsigned long long)g_context_census.superseded,
	        (unsigned long long)g_context_census.missing,
	        (unsigned long long)g_context_census.wrong_order,
	        (unsigned long long)g_context_census.wrong_opcode,
	        (unsigned long long)g_context_census.wrong_value,
	        (unsigned long long)g_context_census.engine_mismatch,
	        (unsigned long long)g_context_census.overlap,
	        (unsigned long long)g_context_census.capacity,
	        (unsigned long long)g_context_census.version_mismatch,
	        (unsigned long long)g_context_census.context_mismatch,
	        (unsigned long long)g_context_census.pending_shutdown,
	        (unsigned long long)g_context_census.boundary_commit,
	        (unsigned long long)g_context_census.boundary_stage,
	        (unsigned long long)g_context_census.boundary_reject);
	/* A missing incoming typed receipt is the expected native-context arm and
	 * stays suspended. Once a keyed typed receipt exists, however, a changed
	 * guard is contradictory and nk_context_fail has already revoked globally. */
	const bool nk_context_loss = g_nk_context_census.wrong_order ||
		g_nk_context_census.wrong_opcode || g_nk_context_census.wrong_value ||
		g_nk_context_census.engine_mismatch || g_nk_context_census.overlap ||
		g_nk_context_census.capacity ||
		g_nk_context_census.ewa_mismatch ||
		g_nk_context_census.version_mismatch ||
		g_nk_context_census.second_typed_key ||
		g_nk_context_census.boundary_mismatch ||
		g_nk_context_census.boundary_reject ||
		g_nk_context_census.pending_shutdown;
	fprintf(stderr, "[DR-NK-CONTEXT-TRANSFER] verdict=%s "
	        "raw=%llu/%llu/%llu/%llu/%llu/%llu retained=%u/%u "
	        "save=%llu/%llu restore=%llu/%llu "
	        "engine=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu "
	        "retries=%llu wrong_order=%llu wrong_opcode=%llu wrong_value=%llu "
	        "engine_mismatch=%llu overlap=%llu capacity=%llu missing=%llu "
	        "value_match=%llu value_changed=%llu "
	        "typed_save=%llu untyped_save=%llu typed_restore=%llu suspended_restore=%llu "
	        "typed_key=%08x active_key=%08x incarnation=%llu "
	        "evidence_key=%08x evidence_incarnation=%llu evidence_version=%llu "
	        "evidence_restore=%llu evidence_save=%llu "
	        "revoked=%llu poisons=%llu "
	        "second_key=%llu boundary_mismatch=%llu "
	        "bind=%llu retention=%llu shadow=%llu foreign=%llu "
	        "ewa=%08x ewa_mismatch=%llu version_mismatch=%llu pending_shutdown=%llu "
		        "authority=typed-keyed transition_commit=%llu transition_stage=%llu "
		        "transition_rejected=%llu coverage=relocated-v02.27-exact\n",
	        nk_context_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_nk_context_census.raw[0],
	        (unsigned long long)g_nk_context_census.raw[1],
	        (unsigned long long)g_nk_context_census.raw[2],
	        (unsigned long long)g_nk_context_census.raw[3],
	        (unsigned long long)g_nk_context_census.raw[4],
	        (unsigned long long)g_nk_context_census.raw[5],
	        nk_context_receipt_valid_count(), kNkContextReceiptCapacity,
	        (unsigned long long)g_nk_context_census.completed[0],
	        (unsigned long long)g_nk_context_census.started[0],
	        (unsigned long long)g_nk_context_census.completed[1],
	        (unsigned long long)g_nk_context_census.started[1],
	        (unsigned long long)g_nk_context_census.engine[0][0][0],
	        (unsigned long long)g_nk_context_census.engine[0][0][1],
	        (unsigned long long)g_nk_context_census.engine[0][1][0],
	        (unsigned long long)g_nk_context_census.engine[0][1][1],
	        (unsigned long long)g_nk_context_census.engine[1][0][0],
	        (unsigned long long)g_nk_context_census.engine[1][0][1],
	        (unsigned long long)g_nk_context_census.engine[1][1][0],
	        (unsigned long long)g_nk_context_census.engine[1][1][1],
	        (unsigned long long)g_nk_context_census.retries,
	        (unsigned long long)g_nk_context_census.wrong_order,
	        (unsigned long long)g_nk_context_census.wrong_opcode,
	        (unsigned long long)g_nk_context_census.wrong_value,
	        (unsigned long long)g_nk_context_census.engine_mismatch,
	        (unsigned long long)g_nk_context_census.overlap,
	        (unsigned long long)g_nk_context_census.capacity,
	        (unsigned long long)g_nk_context_census.missing,
	        (unsigned long long)g_nk_context_census.value_matched,
	        (unsigned long long)g_nk_context_census.value_changed,
	        (unsigned long long)g_nk_context_census.typed_save,
	        (unsigned long long)g_nk_context_census.untyped_save,
	        (unsigned long long)g_nk_context_census.typed_restore,
	        (unsigned long long)g_nk_context_census.suspended_restore,
	        g_nk_context_typed_key, g_nk_context_active_key,
	        (unsigned long long)g_nk_context_incarnation,
	        g_nk_evidence_key,
	        (unsigned long long)g_nk_evidence_incarnation,
	        (unsigned long long)g_nk_evidence_version,
	        (unsigned long long)g_nk_context_census.evidence_restore,
	        (unsigned long long)g_nk_context_census.evidence_save,
	        (unsigned long long)g_nk_context_census.receipt_revoked,
	        (unsigned long long)g_nk_context_census.poisons,
	        (unsigned long long)g_nk_context_census.second_typed_key,
	        (unsigned long long)g_nk_context_census.boundary_mismatch,
	        (unsigned long long)g_nk_context_census.bind_attempted,
	        (unsigned long long)g_nk_context_census.bind_retention,
	        (unsigned long long)g_nk_context_census.bind_shadow,
	        (unsigned long long)g_nk_context_census.bind_foreign,
	        g_nk_context_ewa,
	        (unsigned long long)g_nk_context_census.ewa_mismatch,
	        (unsigned long long)g_nk_context_census.version_mismatch,
	        (unsigned long long)g_nk_context_census.pending_shutdown,
		        (unsigned long long)g_nk_context_census.boundary_commit,
		        (unsigned long long)g_nk_context_census.boundary_stage,
		        (unsigned long long)g_nk_context_census.boundary_reject);
	fprintf(stderr, "[DR-RAC-CHILD-LINEAGE] started=%llu child_restore=%llu "
	        "child_save=%llu parent_restore=%llu consumed=%llu rejected=%llu "
	        "ambiguity=%llu overflow=%llu pending_shutdown=%llu "
	        "mismatch=%llu/%llu/%llu snapshot=%llu/%llu/%llu "
	        "authority=scoped-exact canonical_key=%08x one_way=%llu\n",
	        (unsigned long long)g_rac_child_census.started,
	        (unsigned long long)g_rac_child_census.child_restore,
	        (unsigned long long)g_rac_child_census.child_save,
	        (unsigned long long)g_rac_child_census.parent_restore,
	        (unsigned long long)g_rac_child_census.consumed,
	        (unsigned long long)g_rac_child_census.rejected,
	        (unsigned long long)g_rac_child_census.ambiguity,
	        (unsigned long long)g_rac_child_census.overflow,
	        (unsigned long long)g_rac_child_census.pending_shutdown,
	        (unsigned long long)g_rac_child_census.state_mismatch,
	        (unsigned long long)g_rac_child_census.value_mismatch,
	        (unsigned long long)g_rac_child_census.incarnation_mismatch,
	        (unsigned long long)g_rac_child_census.snapshot_depth,
	        (unsigned long long)g_rac_child_census.snapshot_generation,
	        (unsigned long long)g_rac_child_census.snapshot_top,
	        g_nk_context_typed_key,
	        (unsigned long long)g_rac_child_census.one_way);
	fprintf(stderr, "[DR-RAC-RFI-RETURN] observed=%llu nested=%llu retained=%llu "
	        "joined=%llu censored=%llu replay=%llu mismatch=%llu pending=%llu "
	        "preload_continuity=%llu/%llu loaded=%llu/%llu "
	        "direct_r1=%08x rfi_r1=%08x loaded_r1=%08x "
	        "first=%08x/%08x key=%08x "
	        "authority=scoped-route-input rfi_r1_numeric_mint=0 "
	        "direct_boundary_mutation=0\n",
	        (unsigned long long)g_rac_rfi_census.observed,
	        (unsigned long long)g_rac_rfi_census.nested,
	        (unsigned long long)g_rac_rfi_census.retained,
	        (unsigned long long)g_rac_rfi_census.joined,
	        (unsigned long long)g_rac_rfi_census.censored,
	        (unsigned long long)g_rac_rfi_census.replay,
	        (unsigned long long)g_rac_rfi_census.mismatch,
	        (unsigned long long)g_rac_rfi_census.pending_shutdown,
	        (unsigned long long)g_rac_rfi_census.preload_equal,
	        (unsigned long long)g_rac_rfi_census.preload_mismatch,
	        (unsigned long long)g_rac_rfi_census.loaded_equal,
	        (unsigned long long)g_rac_rfi_census.loaded_different,
	        g_rac_rfi_census.first_direct_r1,g_rac_rfi_census.first_rfi_r1,
	        g_rac_rfi_census.first_loaded_r1,
	        g_rac_rfi_census.first_target,g_rac_rfi_census.first_lr,
	        g_rac_rfi_census.first_key);
	fprintf(stderr, "[DR-RAC-RFI-CANDIDATE-CENSUS] observed=%llu "
	        "known_source=%llu other_source=%llu target_e1a0=%llu "
	        "wrong_target=%llu lr_e1a0=%llu wrong_lr=%llu tuples=%u/%u "
	        "overflow=%llu authority=none boundary_stage=0 boundary_commit=0 "
	        "receipt_mutation=0 numeric_mint=0\n",
	        (unsigned long long)g_rac_rfi_route_census.observed,
	        (unsigned long long)g_rac_rfi_route_census.known_source,
	        (unsigned long long)g_rac_rfi_route_census.other_source,
	        (unsigned long long)g_rac_rfi_route_census.target_e1a0,
	        (unsigned long long)g_rac_rfi_route_census.wrong_target,
	        (unsigned long long)g_rac_rfi_route_census.lr_e1a0,
	        (unsigned long long)g_rac_rfi_route_census.wrong_lr,
	        g_rac_rfi_route_census.route_count,(unsigned)kRacRfiRouteCapacity,
	        (unsigned long long)g_rac_rfi_route_census.overflow);
	for (unsigned i=0; i<g_rac_rfi_route_census.route_count; ++i) {
		const RacRfiRouteTuple &t=g_rac_rfi_route_census.route[i];
		fprintf(stderr, "[DR-RAC-RFI-CANDIDATE] index=%u source=%08x "
		        "target=%08x lr=%08x first_r1=%08x first_key=%08x "
		        "first_child=%u first_engine=%u/%u first_version=%llu "
		        "first_incarnation=%llu count=%llu r1_changed=%llu "
		        "lineage_changed=%llu "
		        "authority=none\n",i,t.source,t.target,t.lr,t.first_r1,
		        t.first_key,
		        (unsigned)t.first_child_slot,(unsigned)t.first_dr_engine,
		        (unsigned)t.first_nk_engine,
		        (unsigned long long)t.first_direct_version,
		        (unsigned long long)t.first_incarnation,
		        (unsigned long long)t.count,
		        (unsigned long long)t.r1_changed,
		        (unsigned long long)t.lineage_changed);
	}
	fprintf(stderr, "[DR-RAC-SCHEDULER-SAVE] started=%llu stored=%llu sealed=%llu "
	        "retries=%llu rejected=%llu pending=%llu "
	        "first=%08x/%08x engine=%u child=%u version=%llu incarnation=%llu "
	        "authority=scoped-input boundary_stage=0 boundary_commit=0 "
	        "numeric_mint=0 direct_boundary_mutation=0\n",
	        (unsigned long long)g_rac_scheduler_save_census.started,
	        (unsigned long long)g_rac_scheduler_save_census.stored,
	        (unsigned long long)g_rac_scheduler_save_census.sealed,
	        (unsigned long long)g_rac_scheduler_save_census.retries,
	        (unsigned long long)g_rac_scheduler_save_census.rejected,
	        (unsigned long long)g_rac_scheduler_save_census.pending_shutdown,
	        g_rac_scheduler_save_census.first_key,
	        g_rac_scheduler_save_census.first_value,
	        (unsigned)g_rac_scheduler_save_census.first_engine,
	        (unsigned)g_rac_scheduler_save_census.first_child,
	        (unsigned long long)g_rac_scheduler_save_census.first_version,
	        (unsigned long long)g_rac_scheduler_save_census.first_incarnation);
	if (g_rac_one_way_first_failure.valid) {
		const RacOneWayFirstFailure &f=g_rac_one_way_first_failure;
		fprintf(stderr, "[DR-RAC-ONE-WAY-FIRST-FAILURE] reason=%08x "
		        "r1=%08x/%08x slot=%u key=%08x version=%llu/%llu "
		        "incarnation=%llu depth=%u/%u generation=%llu/%llu "
		        "top=%08x/%08x rfi=%08x/%08x rfi_r1=%08x "
		        "authority=diagnostic-only\n",
		        f.reason,f.expected_r1,f.observed_r1,(unsigned)f.slot,f.key,
		        (unsigned long long)f.direct_version,
		        (unsigned long long)f.child_version,
		        (unsigned long long)f.incarnation,
		        f.snapshot_depth,f.current_depth,
		        (unsigned long long)f.snapshot_generation,
		        (unsigned long long)f.current_generation,
		        f.snapshot_top.value(),f.current_top.value(),
		        f.rfi_target,f.rfi_lr,f.rfi_r1);
	}
	if (g_rac_first_context_mismatch.valid) {
		const RacFirstContextMismatch &m=g_rac_first_context_mismatch;
		fprintf(stderr, "[DR-RAC-FIRST-CONTEXT-MISMATCH] pc=%08x opcode=%08x "
		        "engine=%u incarnation=%llu child=%d/%u scoped_active=%d "
		        "typed=%08x active=%08x direct=%08x/%llu parent=%08x/%llu "
		        "chronology=%u authority=diagnostic-only\n",
		        m.pc,m.opcode,m.engine,(unsigned long long)m.incarnation,
		        m.child_slot,m.child_step,m.scoped_active,m.typed_key,m.active_key,
		        m.direct_key,(unsigned long long)m.direct_version,m.parent_key,
		        (unsigned long long)m.parent_version,m.chronology_count);
		for (unsigned i=0;i<m.chronology_count;++i) {
			const RacChronologyEvent &e=m.chronology[i];
			fprintf(stderr, "[DR-RAC-FIRST-CONTEXT-MILESTONE] index=%u pc=%08x "
			        "engine=%u key=%08x step=%u slot=%d authority=diagnostic-only\n",
			        i,e.pc,e.engine,e.key,e.step,e.slot);
		}
	}
	fprintf(stderr, "[DR-NK-CONTEXT-FIRST] events=%u sequence=",
	        g_nk_context_census.first_count);
	for (unsigned i = 0; i < g_nk_context_census.first_count; ++i)
		fprintf(stderr, "%s%08x(%08x,%08x)", i ? ">" : "",
		        g_nk_context_census.first_pc[i],
		        g_nk_context_census.first_a[i],
		        g_nk_context_census.first_b[i]);
	fprintf(stderr, " authority=typed-keyed\n");
	static const char *const authority_kind[] = {
		"INVALID", "RESET", "DIRECT", "NK", "SUSPEND", "RESTORE", "INVALIDATE"
	};
	for (unsigned i = 0; i < g_authority_first_count; ++i) {
		const AuthorityFirstEvent &e = g_authority_first[i];
		fprintf(stderr, "[DR-AUTHORITY-FIRST] index=%u kind=%s pc=%08x opcode=%08x "
		        "engine=%u state=%u bank=%u typed_key=%08x active_key=%08x "
		        "a=%08x b=%08x incarnation=%llu repeats=%llu authority=trace-only\n",
		        i, e.kind < sizeof(authority_kind) / sizeof(authority_kind[0]) ?
		        authority_kind[e.kind] : "INVALID", e.pc, e.opcode,
		        (unsigned)e.engine, (unsigned)e.state, (unsigned)e.bank,
		        e.typed_key, e.active_key, e.detail_a, e.detail_b,
		        (unsigned long long)e.incarnation,
		        (unsigned long long)e.repeats);
	}
	fprintf(stderr, "[DR-AUTHORITY-FIRST] events=%u invalidation_dropped=%llu "
	        "capacity=%u authority=trace-only\n", g_authority_first_count,
	        (unsigned long long)g_authority_first_invalidation_dropped,
	        kAuthorityFirstCapacity);
	fprintf(stderr, "[DR-A6-ALIAS] verdict=%s known=%u valid=%u links=%u/%u "
	        "link=%llu/%llu generic=%llu/%llu optimized=%llu/%llu "
	        "engine=%llu/%llu/%llu/%llu retries=%llu unknown_restore=%llu "
	        "wrong_order=%llu wrong_opcode=%llu wrong_value=%llu "
	        "engine_mismatch=%llu overlap=%llu overflow=%llu "
	        "pending_shutdown=%llu foreign_writes=%llu foreign_pending=%llu "
	        "writer_opcode_mismatch=%llu writer_mirror=%u/39 "
	        "authority=typed-only boundary_frames=0 coverage=fixed-v02.27-only\n",
	        loss ? "INCONCLUSIVE" : "PASS",
	        (g_a6_alias.valid && g_a6_alias.ref.is_known()) ? 1u : 0u,
	        g_a6_alias.valid ? 1u : 0u, g_a6_link_count, kA6LinkCapacity,
	        (unsigned long long)g_a6_census.link_completed,
	        (unsigned long long)g_a6_census.link_started,
	        (unsigned long long)g_a6_census.generic_completed,
	        (unsigned long long)g_a6_census.generic_started,
	        (unsigned long long)g_a6_census.optimized_completed,
	        (unsigned long long)g_a6_census.optimized_started,
	        (unsigned long long)g_a6_census.engine[0][0],
	        (unsigned long long)g_a6_census.engine[0][1],
	        (unsigned long long)g_a6_census.engine[1][0],
	        (unsigned long long)g_a6_census.engine[1][1],
	        (unsigned long long)g_a6_census.retries,
	        (unsigned long long)g_a6_census.unknown_restore,
	        (unsigned long long)g_a6_census.wrong_order,
	        (unsigned long long)g_a6_census.wrong_opcode,
	        (unsigned long long)g_a6_census.wrong_value,
	        (unsigned long long)g_a6_census.engine_mismatch,
	        (unsigned long long)g_a6_census.overlap,
	        (unsigned long long)g_a6_census.overflow,
	        (unsigned long long)g_a6_census.pending_shutdown,
	        (unsigned long long)g_a6_census.foreign_writes,
	        (unsigned long long)g_a6_census.foreign_pending,
	        (unsigned long long)g_a6_census.writer_opcode_mismatch,
	        kA6WriterCount);
	fprintf(stderr, "[DR-ACTIVATION-LIFETIME] verdict=%s active=%u "
	        "started=%llu staged=%llu completed=%llu boundary_pop=%llu engine=%llu/%llu/%llu/%llu "
	        "unbound=%llu wrong_continuation=%llu wrong_stack=%llu "
	        "commit_failed=%llu no_authority=%llu restore=%llu/%llu pending_shutdown=%llu authority=retained-inner-call "
	        "numeric_mint=0 coverage=activation-v02.27-exact\n",
	        (g_a6_census.activation_boundary_completed != 0 &&
	         g_a6_census.activation_started == g_a6_census.activation_staged &&
	         g_a6_census.activation_staged == g_a6_census.activation_completed &&
	         g_a6_census.activation_completed == g_a6_census.activation_boundary_completed &&
	         !g_a6_census.activation_no_authority &&
	         !g_a6_census.activation_unbound &&
	         !g_a6_census.activation_wrong_continuation &&
	         !g_a6_census.activation_wrong_stack &&
	         !g_a6_census.activation_commit_failed &&
	         g_a6_census.activation_restore_completed ==
	             g_a6_census.activation_completed &&
	         !g_a6_census.activation_restore_failed &&
	         !g_a6_census.pending_shutdown) ? "PASS" : "INCONCLUSIVE",
	        g_activation.active ? 1u : 0u,
	        (unsigned long long)g_a6_census.activation_started,
	        (unsigned long long)g_a6_census.activation_staged,
	        (unsigned long long)g_a6_census.activation_completed,
	        (unsigned long long)g_a6_census.activation_boundary_completed,
	        (unsigned long long)g_a6_census.activation_engine[0][0],
	        (unsigned long long)g_a6_census.activation_engine[0][1],
	        (unsigned long long)g_a6_census.activation_engine[1][0],
	        (unsigned long long)g_a6_census.activation_engine[1][1],
	        (unsigned long long)g_a6_census.activation_unbound,
	        (unsigned long long)g_a6_census.activation_wrong_continuation,
	        (unsigned long long)g_a6_census.activation_wrong_stack,
	        (unsigned long long)g_a6_census.activation_commit_failed,
	        (unsigned long long)g_a6_census.activation_no_authority,
	        (unsigned long long)g_a6_census.activation_restore_completed,
	        (unsigned long long)g_a6_census.activation_restore_failed,
	        (unsigned long long)g_a6_census.pending_shutdown);
	const uint64_t owner_classified = g_activation_owner.strict_top +
		g_activation_owner.deeper + g_activation_owner.absent +
		g_activation_owner.multiple;
	const uint64_t owner_continuations = g_activation_owner.continuation_match +
		g_activation_owner.continuation_mismatch +
		g_activation_owner.continuation_no_match;
	const bool owner_lossless = g_activation_owner.activation_completed != 0 &&
		g_activation_owner.activation_started ==
			g_activation_owner.activation_completed +
			g_activation_owner.activation_rejected +
			g_activation_owner.activation_pending_shutdown &&
		g_activation_owner.activation_completed == owner_classified &&
		g_activation_owner.activation_completed == owner_continuations &&
		g_activation_owner.tuple_hits == owner_classified &&
		g_activation_owner.jsr_started == g_activation_owner.jsr_completed &&
		g_activation_owner.pc_relative_jsr_started ==
			g_activation_owner.pc_relative_jsr_completed +
			g_activation_owner.pc_relative_jsr_alternate +
			g_activation_owner.pc_relative_jsr_untracked +
			g_activation_owner.pc_relative_jsr_rejected &&
		g_activation_owner.admitted_started ==
			g_activation_owner.admitted_committed +
			g_activation_owner.admitted_rejected &&
		!g_activation_owner.tuple_overflow &&
		!g_activation_owner.jsr_rejected &&
		!g_activation_owner.pc_relative_jsr_rejected &&
		!g_activation_owner.admitted_rejected &&
		!g_activation_owner.activation_rejected &&
		!g_activation_owner.jsr_pending_shutdown &&
		!g_activation_owner.pc_relative_jsr_pending_shutdown &&
		!g_activation_owner.activation_pending_shutdown &&
		!g_activation_owner.jsr.active &&
		!g_activation_owner.activation_active;
	fprintf(stderr, "[DR-ACTIVATION-OWNER-CENSUS] verdict=%s "
	        "narrative_status=EVIDENCE_ONLY jsr=%llu/%llu pc_relative_jsr=%llu/%llu alternate=%llu untracked=%llu rejected=%llu/%llu "
	        "admitted=%llu/%llu admission_rejected=%llu "
	        "activation=%llu/%llu strict_top=%llu deeper=%llu absent=%llu "
	        "multiple=%llu classified=%llu continuation=%llu/%llu/%llu "
	        "producer_join=%llu "
	        "producer_missing=%llu samples=%u overflow=%llu "
	        "tuples=%u/%u tuple_hits=%llu tuple_overflow=%llu "
	        "activation_rejected=%llu active=%u pending_shutdown=%llu/%llu "
	        "census_authority=none admission_authority=pc-relative-jsr-exact "
	        "boundary_mutation=%llu/%llu\n",
	        owner_lossless ? "PASS" : "INCONCLUSIVE",
	        (unsigned long long)g_activation_owner.jsr_completed,
	        (unsigned long long)g_activation_owner.jsr_started,
	        (unsigned long long)g_activation_owner.pc_relative_jsr_completed,
	        (unsigned long long)g_activation_owner.pc_relative_jsr_started,
	        (unsigned long long)g_activation_owner.pc_relative_jsr_alternate,
	        (unsigned long long)g_activation_owner.pc_relative_jsr_untracked,
	        (unsigned long long)g_activation_owner.jsr_rejected,
	        (unsigned long long)g_activation_owner.pc_relative_jsr_rejected,
	        (unsigned long long)g_activation_owner.admitted_committed,
	        (unsigned long long)g_activation_owner.admitted_started,
	        (unsigned long long)g_activation_owner.admitted_rejected,
	        (unsigned long long)g_activation_owner.activation_completed,
	        (unsigned long long)g_activation_owner.activation_started,
	        (unsigned long long)g_activation_owner.strict_top,
	        (unsigned long long)g_activation_owner.deeper,
	        (unsigned long long)g_activation_owner.absent,
	        (unsigned long long)g_activation_owner.multiple,
	        (unsigned long long)owner_classified,
	        (unsigned long long)g_activation_owner.continuation_match,
	        (unsigned long long)g_activation_owner.continuation_mismatch,
	        (unsigned long long)g_activation_owner.continuation_no_match,
	        (unsigned long long)g_activation_owner.producer_join,
	        (unsigned long long)g_activation_owner.producer_missing,
	        g_activation_owner.sample_count,
	        (unsigned long long)g_activation_owner.sample_overflow,
	        g_activation_owner.tuple_count, kActivationOwnerTupleCapacity,
	        (unsigned long long)g_activation_owner.tuple_hits,
	        (unsigned long long)g_activation_owner.tuple_overflow,
	        (unsigned long long)g_activation_owner.activation_rejected,
	        g_activation_owner.activation_active ? 1u : 0u,
	        (unsigned long long)g_activation_owner.jsr_pending_shutdown,
	        (unsigned long long)g_activation_owner.activation_pending_shutdown,
	        (unsigned long long)g_activation_owner.admitted_committed,
	        (unsigned long long)g_a6_census.activation_boundary_completed);
	for (unsigned i = 0; i < g_activation_owner.tuple_count; ++i) {
		const ActivationOwnerTuple &t = g_activation_owner.tuples[i];
		fprintf(stderr, "[DR-ACTIVATION-OWNER-TUPLE] index=%u hits=%llu "
		        "push_site=%u producer_known=%u route=%s producer=%08x target=%08x "
		        "continuation=%08x parent=%u/%u context=%08x/%llu bank=%u "
		        "engine=%u/%u authority=none\n", i,
		        (unsigned long long)t.hits, (unsigned)t.push_site,
		        (unsigned)t.producer_known,
		        activation_owner_route_name(t.producer_route),
		        t.producer, t.target_base,
		        t.continuation, (unsigned)t.parent_present,
		        (unsigned)t.parent_kind, t.context_key,
		        (unsigned long long)t.context_incarnation, (unsigned)t.bank,
		        (unsigned)t.producer_engine, (unsigned)t.activation_engine);
	}
	for (unsigned i = 0; i < g_activation_owner.sample_count; ++i) {
		const ActivationOwnerSample &s = g_activation_owner.samples[i];
		fprintf(stderr, "[DR-ACTIVATION-OWNER-SAMPLE] index=%u epoch=%llu "
		        "frame=%08x continuation=%08x saved=%08x producer=%08x "
		        "entry_sequence=%llu push_site=%u class=%u continuation_match=%u "
		        "producer_join=%u route=%s engine=%u authority=none\n", i,
		        (unsigned long long)s.epoch, s.frame_a6, s.continuation,
		        s.saved_r24, s.producer,
		        (unsigned long long)s.entry_sequence, (unsigned)s.push_site,
		        (unsigned)s.classification, (unsigned)s.continuation_match,
		        (unsigned)s.producer_join,
		        activation_owner_route_name(s.producer_route),
		        (unsigned)s.engine);
	}
	fprintf(stderr, "[DR-A5-TEMP] verdict=%s active=%u route=%u "
	        "producer_a=%llu/%llu producer_b=%llu/%llu return=%llu/%llu "
	        "tail=%llu engine=%llu/%llu/%llu/%llu retries=%llu "
	        "failed_branch=%llu wrong_order=%llu wrong_opcode=%llu "
	        "wrong_value=%llu engine_mismatch=%llu pending_shutdown=%llu "
	        "foreign_writes=%llu foreign_pending=%llu writer_opcode_mismatch=%llu "
	        "foreign_pending_first=%08x/%08x "
	        "writer_mirror=%u/47 authority=none transition_commit=0 boundary_frames=0 "
	        "coverage=fixed-v02.27-only\n",
	        loss ? "INCONCLUSIVE" : "PASS", g_a5.active ? 1u : 0u,
	        (unsigned)g_a5.route,
	        (unsigned long long)g_a5_census.producer_completed[0],
	        (unsigned long long)g_a5_census.producer_started[0],
	        (unsigned long long)g_a5_census.producer_completed[1],
	        (unsigned long long)g_a5_census.producer_started[1],
	        (unsigned long long)g_a5_census.return_committed,
	        (unsigned long long)g_a5_census.return_started,
	        (unsigned long long)g_a5_census.tail_completed,
	        (unsigned long long)g_a5_census.engine[0][0],
	        (unsigned long long)g_a5_census.engine[0][1],
	        (unsigned long long)g_a5_census.engine[1][0],
	        (unsigned long long)g_a5_census.engine[1][1],
	        (unsigned long long)g_a5_census.retries,
	        (unsigned long long)g_a5_census.failed_branch,
	        (unsigned long long)g_a5_census.wrong_order,
	        (unsigned long long)g_a5_census.wrong_opcode,
	        (unsigned long long)g_a5_census.wrong_value,
	        (unsigned long long)g_a5_census.engine_mismatch,
	        (unsigned long long)g_a5_census.pending_shutdown,
	        (unsigned long long)g_a5_census.foreign_writes,
	        (unsigned long long)g_a5_census.foreign_pending,
	        (unsigned long long)g_a5_census.writer_opcode_mismatch,
	        g_a5_census.first_foreign_pending_pc,
	        g_a5_census.first_foreign_pending_opcode,
	        kA5WriterCount);
	if (g_a5_census.mismatch_recorded)
		fprintf(stderr, "[DR-A5-MISMATCH] route=%u step=%u expected=%08x/%08x/%u "
		        "actual=%08x/%08x/%u last=%08x/%08x first_only=1 authority=none\n",
		        (unsigned)g_a5_census.mismatch_route,
		        (unsigned)g_a5_census.mismatch_step,
		        g_a5_census.mismatch_expected_pc,
		        g_a5_census.mismatch_expected_opcode,
		        (unsigned)g_a5_census.mismatch_expected_engine,
		        g_a5_census.mismatch_actual_pc,
		        g_a5_census.mismatch_actual_opcode,
		        (unsigned)g_a5_census.mismatch_actual_engine,
		        g_a5_census.mismatch_last_pc,
		        g_a5_census.mismatch_last_opcode);
	fprintf(stderr, "[DR-EXCEPTION-BOUNDARY] verdict=%s committed=%llu/%llu "
	        "retained=%u/%u engine=%llu/%llu/%llu/%llu pending=%u "
	        "banked=%llu inherited=%llu unbanked=%llu unknown_bank=%llu "
	        "overlap=%llu wrong_order=%llu "
	        "wrong_opcode=%llu wrong_value=%llu engine_mismatch=%llu "
	        "stage_failed=%llu validate_failed=%llu mark_failed=%llu "
	        "commit_failed=%llu epoch_loss=%llu pending_shutdown=%llu "
	        "retries=%llu overflow=%llu authority=bank-epoch-only\n",
	        loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_exception_census.committed,
	        (unsigned long long)g_exception_census.staged,
	        g_exception_census.count, kExceptionEpochCapacity,
	        (unsigned long long)g_exception_census.engine[0][0],
	        (unsigned long long)g_exception_census.engine[0][1],
	        (unsigned long long)g_exception_census.engine[1][0],
	        (unsigned long long)g_exception_census.engine[1][1],
	        g_exception_pending.active ? 1u : 0u,
	        (unsigned long long)g_exception_census.banked,
	        (unsigned long long)g_exception_census.inherited,
	        (unsigned long long)g_exception_census.unbanked,
	        (unsigned long long)g_exception_census.unknown_bank,
	        (unsigned long long)g_exception_census.overlap,
	        (unsigned long long)g_exception_census.wrong_order,
	        (unsigned long long)g_exception_census.wrong_opcode,
	        (unsigned long long)g_exception_census.wrong_value,
	        (unsigned long long)g_exception_census.engine_mismatch,
	        (unsigned long long)g_exception_census.stage_failed,
	        (unsigned long long)g_exception_census.validate_failed,
	        (unsigned long long)g_exception_census.mark_failed,
	        (unsigned long long)g_exception_census.commit_failed,
	        (unsigned long long)g_exception_census.epoch_loss,
	        (unsigned long long)g_exception_census.pending_shutdown,
	        (unsigned long long)g_exception_census.retries,
	        (unsigned long long)g_exception_census.overflow);
	/* Bounded final-state disclosure: these eight authority receipts are the
	 * complete set that can block later exception admission.  Reporting their
	 * typed lineage lets a live falsifier distinguish a genuinely open nested
	 * frame from a missed A-line closure without sampling guest memory or
	 * changing BoundaryState. */
	for (unsigned i = 0; i < g_exception_census.count; ++i) {
		const ExceptionEpochEntry &e = g_exception_census.entries[i];
		fprintf(stderr, "[DR-EXCEPTION-RETAINED] index=%u top=%u "
		        "frame=%08x frame_r1=%08x saved_pc=%08x handler=%08x "
		        "continuation_cell=%08x continuation=%08x receipt=%llu "
		        "bank=%u owner=%08x generation=%llu context=%08x "
		        "incarnation=%llu authority_live=%u "
		        "authority=evidence-report/no-mutation\n",
		        i, i + 1 == g_exception_census.count ? 1u : 0u,
		        e.frame.value(), e.frame_r1, e.saved_pc, e.handler_pc,
		        e.aline_continuation_cell, e.aline_continuation,
		        (unsigned long long)e.aline_receipt_version,
		        (unsigned)e.authority_bank, e.authority_owner.value(),
		        (unsigned long long)e.authority_generation, e.context_key,
		        (unsigned long long)e.context_incarnation,
		        exception_epoch_authority_live(e) ? 1u : 0u);
	}
	const bool lifetime_loss = g_exception_lifetime.overflow ||
		g_exception_lifetime.pending_overlap || g_exception_lifetime.wrong_order ||
		g_exception_lifetime.wrong_opcode || g_exception_lifetime.wrong_value ||
		g_exception_lifetime.engine_mismatch ||
		g_exception_lifetime.pending_shutdown ||
		g_exception_lifetime.retire_overflow ||
		g_exception_lifetime.retire_wrong_order[0] ||
		g_exception_lifetime.retire_wrong_order[1] ||
		g_exception_lifetime.target_mismatch[0] ||
		g_exception_lifetime.target_mismatch[1] ||
		g_exception_lifetime.context_mismatch[0] ||
		g_exception_lifetime.context_mismatch[1] ||
		g_exception_lifetime.format0_rejected ||
		g_exception_lifetime.format0_pending_shutdown ||
		g_exception_lifetime.rte_boundary_rejected ||
		g_exception_lifetime.aline_slot_abandoned ||
		g_exception_lifetime.aline_overlap || g_exception_lifetime.aline_wrong_order ||
		g_exception_lifetime.aline_wrong_opcode || g_exception_lifetime.aline_wrong_value ||
		g_exception_lifetime.aline_invalid_engine ||
		g_exception_lifetime.aline_context_mismatch ||
		g_exception_lifetime.aline_no_receipt ||
		g_exception_lifetime.aline_rtd_no_receipt ||
		g_exception_lifetime.aline_rtd_wrong_order ||
		g_exception_lifetime.aline_rtd_wrong_opcode ||
		g_exception_lifetime.aline_rtd_target_mismatch ||
		g_exception_lifetime.aline_rtd_immediate_mismatch ||
		g_exception_lifetime.aline_rtd_context_mismatch ||
		g_exception_lifetime.aline_boundary_rejected ||
		g_exception_lifetime.aline_rtd_pending_shutdown;
	fprintf(stderr, "[DR-EXCEPTION-LIFETIME] verdict=%s entered=%llu depth=%u "
	        "max_depth=%u cap=%u overflow=%llu pending=%u overlap=%llu "
	        "wrong_order=%llu wrong_opcode=%llu wrong_value=%llu "
	        "engine_mismatch=%llu retries=%llu pending_shutdown=%llu "
	        "guest=%llu/%llu/%llu armed=%llu/%llu/%llu consumed=%llu "
	        "target_mismatch=%llu context_mismatch=%llu order=%llu "
	        "fe01=%llu/%llu/%llu armed=%llu/%llu/%llu consumed=%llu "
	        "target_mismatch=%llu context_mismatch=%llu order=%llu "
	        "fe01_prelude=%llu abandoned=%llu retire_overflow=%llu orphan=%llu "
	        "format0=%llu/%llu/%llu rejected=%llu retry=%llu pending=%llu "
	        "guest_top=%llu/%llu absent=%llu/%llu "
	        "aline_slot=%llu/%llu abandoned=%llu aline_rts=%llu/%llu/%llu "
	        "aline_overlap=%llu aline_order=%llu aline_opcode=%llu "
	        "aline_value=%llu aline_engine=%llu aline_context=%llu "
	        "aline_no_receipt=%llu "
	        "vectors=%u authority=retained-exception boundary_pop=%llu "
	        "boundary_stage=%llu boundary_rejected=%llu boundary_retry=%llu "
	        "rte_boundary_pop=%llu rte_boundary_stage=%llu "
	        "rte_boundary_rejected=%llu rte_boundary_retry=%llu "
	        "rte_engine=%llu/%llu/%llu/%llu\n",
	        lifetime_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_exception_lifetime.entered,
	        g_exception_lifetime.depth, g_exception_lifetime.max_depth,
	        kExceptionShadowCapacity,
	        (unsigned long long)g_exception_lifetime.overflow,
	        g_exception_lifetime.pending.active ? 1u : 0u,
	        (unsigned long long)g_exception_lifetime.pending_overlap,
	        (unsigned long long)g_exception_lifetime.wrong_order,
	        (unsigned long long)g_exception_lifetime.wrong_opcode,
	        (unsigned long long)g_exception_lifetime.wrong_value,
	        (unsigned long long)g_exception_lifetime.engine_mismatch,
	        (unsigned long long)g_exception_lifetime.retries,
	        (unsigned long long)g_exception_lifetime.pending_shutdown,
	        (unsigned long long)g_exception_lifetime.completed[0],
	        (unsigned long long)(g_exception_lifetime.armed[0][0] +
			g_exception_lifetime.armed[0][1] + g_exception_lifetime.armed[0][2]),
	        (unsigned long long)g_exception_lifetime.consumed[0],
	        (unsigned long long)g_exception_lifetime.armed[0][1],
	        (unsigned long long)g_exception_lifetime.armed[0][2],
	        (unsigned long long)g_exception_lifetime.armed[0][0],
	        (unsigned long long)g_exception_lifetime.consumed[0],
	        (unsigned long long)g_exception_lifetime.target_mismatch[0],
	        (unsigned long long)g_exception_lifetime.context_mismatch[0],
	        (unsigned long long)g_exception_lifetime.retire_wrong_order[0],
	        (unsigned long long)g_exception_lifetime.completed[1],
	        (unsigned long long)(g_exception_lifetime.armed[1][0] +
			g_exception_lifetime.armed[1][1] + g_exception_lifetime.armed[1][2]),
	        (unsigned long long)g_exception_lifetime.consumed[1],
	        (unsigned long long)g_exception_lifetime.armed[1][1],
	        (unsigned long long)g_exception_lifetime.armed[1][2],
	        (unsigned long long)g_exception_lifetime.armed[1][0],
	        (unsigned long long)g_exception_lifetime.consumed[1],
	        (unsigned long long)g_exception_lifetime.target_mismatch[1],
	        (unsigned long long)g_exception_lifetime.context_mismatch[1],
	        (unsigned long long)g_exception_lifetime.retire_wrong_order[1],
	        (unsigned long long)g_exception_lifetime.fe01_armed,
	        (unsigned long long)g_exception_lifetime.fe01_abandoned,
	        (unsigned long long)g_exception_lifetime.retire_overflow,
	        (unsigned long long)g_exception_lifetime.retire_orphan,
	        (unsigned long long)g_exception_lifetime.format0_completed,
	        (unsigned long long)g_exception_lifetime.format0_started,
	        (unsigned long long)g_exception_lifetime.format0_consumed,
	        (unsigned long long)g_exception_lifetime.format0_rejected,
	        (unsigned long long)g_exception_lifetime.format0_retries,
	        (unsigned long long)g_exception_lifetime.format0_pending_shutdown,
	        (unsigned long long)g_exception_lifetime.physical_top[0],
	        (unsigned long long)g_exception_lifetime.context_top[0],
	        (unsigned long long)g_exception_lifetime.absent_no_context[0],
	        (unsigned long long)g_exception_lifetime.absent_foreign_r1[0],
	        (unsigned long long)g_exception_lifetime.aline_slot_committed,
	        (unsigned long long)g_exception_lifetime.aline_slot_armed,
	        (unsigned long long)g_exception_lifetime.aline_slot_abandoned,
	        (unsigned long long)g_exception_lifetime.aline_rts_completed,
	        (unsigned long long)g_exception_lifetime.aline_rts_armed,
	        (unsigned long long)g_exception_lifetime.aline_rts_consumed,
	        (unsigned long long)g_exception_lifetime.aline_overlap,
	        (unsigned long long)g_exception_lifetime.aline_wrong_order,
	        (unsigned long long)g_exception_lifetime.aline_wrong_opcode,
	        (unsigned long long)g_exception_lifetime.aline_wrong_value,
	        (unsigned long long)g_exception_lifetime.aline_invalid_engine,
	        (unsigned long long)g_exception_lifetime.aline_context_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_no_receipt,
	        g_exception_lifetime.vector_count,
	        (unsigned long long)g_exception_lifetime.aline_boundary_committed,
	        (unsigned long long)g_exception_lifetime.aline_boundary_staged,
	        (unsigned long long)g_exception_lifetime.aline_boundary_rejected,
	        (unsigned long long)g_exception_lifetime.aline_boundary_retries,
	        (unsigned long long)g_exception_lifetime.rte_boundary_committed,
	        (unsigned long long)g_exception_lifetime.rte_boundary_staged,
	        (unsigned long long)g_exception_lifetime.rte_boundary_rejected,
	        (unsigned long long)g_exception_lifetime.rte_boundary_retries,
	        (unsigned long long)g_exception_lifetime.rte_boundary_engine[0][0],
	        (unsigned long long)g_exception_lifetime.rte_boundary_engine[0][1],
	        (unsigned long long)g_exception_lifetime.rte_boundary_engine[1][0],
	        (unsigned long long)g_exception_lifetime.rte_boundary_engine[1][1]);
	fprintf(stderr, "[DR-ALINE-RTD] verdict=%s slot=%llu/%llu route=%llu/%llu "
	        "no_receipt=%llu order=%llu opcode=%llu target=%llu immediate=%llu "
	        "context=%llu pending_shutdown=%llu authority=none shadow_consume=%llu "
	        "boundary_pop=0\n",
	        (g_exception_lifetime.aline_rtd_no_receipt ||
	         g_exception_lifetime.aline_rtd_wrong_order ||
	         g_exception_lifetime.aline_rtd_wrong_opcode ||
	         g_exception_lifetime.aline_rtd_target_mismatch ||
	         g_exception_lifetime.aline_rtd_immediate_mismatch ||
	         g_exception_lifetime.aline_rtd_context_mismatch ||
	         g_exception_lifetime.aline_rtd_pending_shutdown) ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_exception_lifetime.aline_rtd_slot_committed,
	        (unsigned long long)g_exception_lifetime.aline_rtd_slot_armed,
	        (unsigned long long)g_exception_lifetime.aline_rtd_completed,
	        (unsigned long long)g_exception_lifetime.aline_rtd_armed,
	        (unsigned long long)g_exception_lifetime.aline_rtd_no_receipt,
	        (unsigned long long)g_exception_lifetime.aline_rtd_wrong_order,
	        (unsigned long long)g_exception_lifetime.aline_rtd_wrong_opcode,
	        (unsigned long long)g_exception_lifetime.aline_rtd_target_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rtd_immediate_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rtd_context_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rtd_pending_shutdown,
	        (unsigned long long)g_exception_lifetime.aline_rtd_consumed);
	fprintf(stderr, "[DR-ALINE-DIAGNOSTIC] split=handler:%llu/source:%llu/"
	        "base:%llu/displacement:%llu/rts-target:%llu/rts-cursor:%llu/"
	        "rts-fetch:%llu/rts-sp:%llu/slot-context:%llu/rts-context:%llu "
	        "milestones=%llu/%llu/%llu/%llu/%llu/%llu cap=%u authority=none\n",
	        (unsigned long long)g_exception_lifetime.aline_handler_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_source_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_base_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_displacement_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rts_target_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rts_cursor_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rts_fetch_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rts_sp_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_slot_context_mismatch,
	        (unsigned long long)g_exception_lifetime.aline_rts_context_mismatch,
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[0],
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[1],
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[2],
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[3],
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[4],
	        (unsigned long long)g_exception_lifetime.depth_milestone_ordinal[5],
	        kExceptionShadowCapacity);
	if (g_exception_lifetime.first_aline_mismatch.valid) {
		const AlineFirstMismatch &m = g_exception_lifetime.first_aline_mismatch;
		fprintf(stderr, "[DR-ALINE-FIRST-MISMATCH] cause=%s ordinal=%llu "
		        "engine=%u kind=%u step=%u depth=%u pc=%08x opcode=%08x "
		        "actual=%08x/%08x/%08x expected=%08x/%08x/%08x cursor=%08x "
		        "top=%08x/%08x/%08x/%08x/%llu/%llu first_only=1 authority=none\n",
		        aline_mismatch_name(m.cause), (unsigned long long)m.ordinal,
		        (unsigned)m.engine, (unsigned)m.kind, (unsigned)m.step, m.depth,
		        m.pc, m.opcode, m.actual_a, m.actual_b, m.actual_c,
		        m.expected_a, m.expected_b, m.expected_c, m.cursor,
		        m.top_frame_r1, m.top_saved_pc, m.top_handler_pc, m.top_context_key,
		        (unsigned long long)m.top_context_incarnation,
		        (unsigned long long)m.top_receipt_sequence);
	}
	if (g_exception_lifetime.first_overflow.valid) {
		const ExceptionFirstOverflow &o = g_exception_lifetime.first_overflow;
		fprintf(stderr, "[DR-EXCEPTION-FIRST-OVERFLOW] ordinal=%llu engine=%u "
		        "depth=%u incoming=%08x/%08x/%08x/%08x/%08x/%llu "
		        "top=%08x/%08x/%08x/%08x/%08x/%llu first_only=1 authority=none\n",
		        (unsigned long long)o.ordinal, (unsigned)o.engine, o.depth,
		        o.frame_r1, o.saved_pc, o.vector, o.handler_pc, o.context_key,
		        (unsigned long long)o.context_incarnation,
		        o.top.frame_r1, o.top.saved_pc, o.top.vector, o.top.handler_pc,
		        o.top.context_key, (unsigned long long)o.top.context_incarnation);
	}
	for (unsigned i = 0; i < g_exception_lifetime.vector_count; ++i)
		fprintf(stderr, "[DR-EXCEPTION-VECTOR] vector=%08x hits=%llu authority=none\n",
		        g_exception_lifetime.vectors[i].vector,
		        (unsigned long long)g_exception_lifetime.vectors[i].hits);
	const bool rte_loss = g_rte.opcode_mismatch || g_rte.target_mismatch ||
		g_rte.successor_mismatch || g_rte.overlap || g_rte.overflow ||
		g_rte.signature_overflow || g_rte.orphan || g_rte.prelude_mismatch ||
		g_rte.epoch_loss || g_rte.context_mismatch ||
		g_rte.pending_shutdown;
	fprintf(stderr, "[DR-RTE-CORRELATION] verdict=%s prelude=%llu/%llu "
	        "opened=%llu/%llu/%llu completed=%llu/%llu/%llu "
	        "engine=%llu/%llu/%llu/%llu signatures=%u/%u "
	        "opcode_mismatch=%llu target_mismatch=%llu successor_mismatch=%llu "
	        "overlap=%llu overflow=%llu signature_overflow=%llu orphan=%llu "
	        "prelude_mismatch=%llu epoch_loss=%llu context_mismatch=%llu "
	        "pending_shutdown=%llu authority=none boundary_pop=0\n",
	        rte_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_rte.preludes[0],
	        (unsigned long long)g_rte.preludes[1],
	        (unsigned long long)g_rte.opened[RTE_UNRETAINED],
	        (unsigned long long)g_rte.opened[RTE_RETAINED_TOP],
	        (unsigned long long)g_rte.opened[RTE_RETAINED_NON_TOP],
	        (unsigned long long)g_rte.completed[RTE_UNRETAINED],
	        (unsigned long long)g_rte.completed[RTE_RETAINED_TOP],
	        (unsigned long long)g_rte.completed[RTE_RETAINED_NON_TOP],
	        (unsigned long long)g_rte.engine[0][0],
	        (unsigned long long)g_rte.engine[0][1],
	        (unsigned long long)g_rte.engine[1][0],
	        (unsigned long long)g_rte.engine[1][1],
	        g_rte.signature_count, kRteSignatureCapacity,
	        (unsigned long long)g_rte.opcode_mismatch,
	        (unsigned long long)g_rte.target_mismatch,
	        (unsigned long long)g_rte.successor_mismatch,
	        (unsigned long long)g_rte.overlap,
	        (unsigned long long)g_rte.overflow,
	        (unsigned long long)g_rte.signature_overflow,
	        (unsigned long long)g_rte.orphan,
	        (unsigned long long)g_rte.prelude_mismatch,
	        (unsigned long long)g_rte.epoch_loss,
	        (unsigned long long)g_rte.context_mismatch,
	        (unsigned long long)g_rte.pending_shutdown);
	for (unsigned i = 0; i < g_rte.signature_count; ++i) {
		const RteSignature &s = g_rte.signatures[i];
		const char *retention = s.retention == RTE_RETAINED_TOP ? "RETAINED_TOP" :
			(s.retention == RTE_RETAINED_NON_TOP ? "RETAINED_NON_TOP" : "UNRETAINED");
		fprintf(stderr, "[DR-RTE-ROUTE] index=%u retention=%s signature=%04x "
		        "hits=%llu authority=none boundary_pop=0\n", i, retention,
		        (unsigned)s.route, (unsigned long long)s.hits);
	}
	const bool boundary_loss = g_boundary_census.unknown_bank ||
		g_boundary_census.overlap || g_boundary_census.aborted ||
		g_boundary_census.stage_failed || g_boundary_census.validate_failed ||
		g_boundary_census.mark_failed || g_boundary_census.commit_failed ||
		g_boundary_census.wrong_successor ||
		g_boundary_census.wrong_continuation || g_boundary_census.stale ||
		g_boundary_census.epoch_loss || g_boundary_census.pending_shutdown;
	fprintf(stderr, "[DR-ORDINARY-BOUNDARY] verdict=%s call=%llu/%llu "
	        "return=%llu/%llu engine=%llu/%llu/%llu/%llu "
	        "depth=%u pending=%u bank=%u known=%u "
	        "unknown_bank=%llu overlap=%llu aborted=%llu stage_failed=%llu "
	        "validate_failed=%llu mark_failed=%llu commit_failed=%llu "
	        "wrong_successor=%llu wrong_continuation=%llu stale=%llu "
	        "epoch_loss=%llu pending_shutdown=%llu retries=%llu "
	        "authority=bank-epoch-only\n",
	        boundary_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_boundary_census.call_committed,
	        (unsigned long long)g_boundary_census.call_staged,
	        (unsigned long long)g_boundary_census.return_committed,
	        (unsigned long long)g_boundary_census.return_staged,
	        (unsigned long long)g_boundary_census.engine[0][0],
	        (unsigned long long)g_boundary_census.engine[0][1],
	        (unsigned long long)g_boundary_census.engine[1][0],
	        (unsigned long long)g_boundary_census.engine[1][1],
	        g_state.depth(), g_state.has_pending() ? 1u : 0u,
	        (unsigned)g_current_bank.current,
	        (g_current_bank.current != DR_BANK_UNKNOWN &&
	         g_current_bank.ref[g_current_bank.current].is_known()) ? 1u : 0u,
	        (unsigned long long)g_boundary_census.unknown_bank,
	        (unsigned long long)g_boundary_census.overlap,
	        (unsigned long long)g_boundary_census.aborted,
	        (unsigned long long)g_boundary_census.stage_failed,
	        (unsigned long long)g_boundary_census.validate_failed,
	        (unsigned long long)g_boundary_census.mark_failed,
	        (unsigned long long)g_boundary_census.commit_failed,
	        (unsigned long long)g_boundary_census.wrong_successor,
	        (unsigned long long)g_boundary_census.wrong_continuation,
	        (unsigned long long)g_boundary_census.stale,
	        (unsigned long long)g_boundary_census.epoch_loss,
	        (unsigned long long)g_boundary_census.pending_shutdown,
	        (unsigned long long)g_boundary_census.retries);
	const bool jsr_loss = g_ordinary_jsr.armed != g_ordinary_jsr.completed ||
		g_ordinary_jsr.wrong_order ||
		g_ordinary_jsr.wrong_opcode || g_ordinary_jsr.wrong_value ||
		g_ordinary_jsr.overlap || g_ordinary_jsr.epoch_loss ||
		g_ordinary_jsr.pending_shutdown;
	fprintf(stderr, "[DR-ORDINARY-JSR] verdict=%s producer=50066592 "
	        "continuation=50066594 armed=%llu completed=%llu "
	        "engine=%llu/%llu/%llu/%llu wrong_order=%llu wrong_opcode=%llu "
	        "wrong_value=%llu overlap=%llu epoch_loss=%llu pending_shutdown=%llu "
	        "authority=bank-epoch-only\n",
	        jsr_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_ordinary_jsr.route_armed[ORDINARY_JSR_ROUTE_BASELINE],
	        (unsigned long long)g_ordinary_jsr.route_completed[ORDINARY_JSR_ROUTE_BASELINE],
	        (unsigned long long)g_ordinary_jsr.engine_pair[0][0],
	        (unsigned long long)g_ordinary_jsr.engine_pair[0][1],
	        (unsigned long long)g_ordinary_jsr.engine_pair[1][0],
	        (unsigned long long)g_ordinary_jsr.engine_pair[1][1],
	        (unsigned long long)g_ordinary_jsr.wrong_order,
	        (unsigned long long)g_ordinary_jsr.wrong_opcode,
	        (unsigned long long)g_ordinary_jsr.wrong_value,
	        (unsigned long long)g_ordinary_jsr.overlap,
	        (unsigned long long)g_ordinary_jsr.epoch_loss,
	        (unsigned long long)g_ordinary_jsr.pending_shutdown);
	fprintf(stderr, "[DR-INNER-JSR] verdict=%s producer=50008b30 "
	        "target=50092060 continuation=50008b32 armed=%llu completed=%llu "
	        "authority=exception-parent-bank-epoch numeric_mint=0\n",
	        (!jsr_loss &&
	         g_ordinary_jsr.route_armed[ORDINARY_JSR_ROUTE_INNER_ACTIVATION] != 0 &&
	         g_ordinary_jsr.route_armed[ORDINARY_JSR_ROUTE_INNER_ACTIVATION] ==
	             g_ordinary_jsr.route_completed[ORDINARY_JSR_ROUTE_INNER_ACTIVATION]) ?
	            "PASS" : "INCONCLUSIVE",
	        (unsigned long long)g_ordinary_jsr.route_armed[ORDINARY_JSR_ROUTE_INNER_ACTIVATION],
	        (unsigned long long)g_ordinary_jsr.route_completed[ORDINARY_JSR_ROUTE_INNER_ACTIVATION]);
	const bool base_loss = g_r1_base.wrong_order || g_r1_base.wrong_opcode ||
		g_r1_base.missing_successor ||
		g_r1_base.wrong_value || g_r1_base.alternate_branch ||
		g_r1_base.overlap || g_r1_base.epoch_loss ||
		g_r1_base.pending_shutdown || g_r1_base.overflow;
	fprintf(stderr, "[DR-R1-BASE] verdict=%s armed=%llu completed=%llu "
	        "engine=%llu/%llu/%llu/%llu wrong_order=%llu wrong_opcode=%llu "
	        "missing_successor=%llu wrong_value=%llu alternate_branch=%llu "
	        "overlap=%llu epoch_loss=%llu "
	        "pending_shutdown=%llu overflow=%llu cap=%u authority=none\n",
	        base_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_r1_base.armed,
	        (unsigned long long)g_r1_base.completed,
	        (unsigned long long)g_r1_base.engine[0][0],
	        (unsigned long long)g_r1_base.engine[0][1],
	        (unsigned long long)g_r1_base.engine[1][0],
	        (unsigned long long)g_r1_base.engine[1][1],
	        (unsigned long long)g_r1_base.wrong_order,
	        (unsigned long long)g_r1_base.wrong_opcode,
	        (unsigned long long)g_r1_base.missing_successor,
	        (unsigned long long)g_r1_base.wrong_value,
	        (unsigned long long)g_r1_base.alternate_branch,
	        (unsigned long long)g_r1_base.overlap,
	        (unsigned long long)g_r1_base.epoch_loss,
	        (unsigned long long)g_r1_base.pending_shutdown,
	        (unsigned long long)g_r1_base.overflow,
	        kR1BaseEvidenceCapacity);
	for (unsigned i = 0; i < g_r1_base.evidence_count; ++i) {
		const R1BaseEvidence &e = g_r1_base.evidence[i];
		fprintf(stderr, "[DR-R1-BASE-EVIDENCE] index=%u pc=%08x engine=%u "
		        "a=%08x b=%08x raw=1 authority=none\n",
		        i, e.pc, (unsigned)e.engine, e.a, e.b);
	}
	const bool relocation_loss = g_r1_relocation.wrong_order ||
		g_r1_relocation.wrong_opcode || g_r1_relocation.missing_successor ||
		g_r1_relocation.overlap || g_r1_relocation.pending_shutdown ||
		g_r1_relocation.overflow || g_r1_relocation.epoch_loss ||
		g_r1_relocation.unexpected_writer || g_r1_relocation.stale_entry ||
		g_r1_relocation.alias_conflict || g_r1_relocation.wrong_destination ||
		g_r1_relocation.wrong_returned;
	fprintf(stderr, "[DR-R1-RELOCATION] verdict=%s armed=%llu completed=%llu "
	        "engine=%llu/%llu/%llu/%llu wrong_order=%llu wrong_opcode=%llu "
	        "missing_successor=%llu overlap=%llu pending_shutdown=%llu overflow=%llu "
	        "epoch_loss=%llu unexpected_writer=%llu stale_entry=%llu "
	        "alias_conflict=%llu wrong_destination=%llu wrong_returned=%llu "
	        "cap=%u authority=none\n",
	        relocation_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_r1_relocation.armed,
	        (unsigned long long)g_r1_relocation.completed,
	        (unsigned long long)g_r1_relocation.engine[0][0],
	        (unsigned long long)g_r1_relocation.engine[0][1],
	        (unsigned long long)g_r1_relocation.engine[1][0],
	        (unsigned long long)g_r1_relocation.engine[1][1],
	        (unsigned long long)g_r1_relocation.wrong_order,
	        (unsigned long long)g_r1_relocation.wrong_opcode,
	        (unsigned long long)g_r1_relocation.missing_successor,
	        (unsigned long long)g_r1_relocation.overlap,
	        (unsigned long long)g_r1_relocation.pending_shutdown,
	        (unsigned long long)g_r1_relocation.overflow,
	        (unsigned long long)g_r1_relocation.epoch_loss,
	        (unsigned long long)g_r1_relocation.unexpected_writer,
	        (unsigned long long)g_r1_relocation.stale_entry,
	        (unsigned long long)g_r1_relocation.alias_conflict,
	        (unsigned long long)g_r1_relocation.wrong_destination,
	        (unsigned long long)g_r1_relocation.wrong_returned,
	        kR1RelocationCapacity);
	for (unsigned i = 0; i < g_r1_relocation.expected && i < 5; ++i) {
		const R1RelocationStep &s = g_r1_relocation.steps[i];
		fprintf(stderr, "[DR-R1-RELOCATION-STEP] index=%u pc=%08x engine=%u "
		        "pre_a=%08x pre_b=%08x post=%08x authority=none\n",
		        i, s.pc, s.engine, s.pre_a, s.pre_b, s.post);
	}
	uint64_t outstanding[2] = { 0, 0 };
	for (unsigned i = 0; i < g_ordinary_epoch.count; ++i) {
		const OrdinaryEpochEntry &entry = g_ordinary_epoch.entries[i];
		if (entry.state == 1 && entry.epoch == g_stack_epoch.serial)
			++outstanding[entry.push_engine];
	}
	const bool ordinary_loss = g_stack_epoch.state != STACK_EPOCH_VALID ||
		g_ordinary_return.active ||
		g_ordinary_epoch.overflow || g_ordinary_epoch.receipt_overflow ||
		g_ordinary_epoch.target_overflow || g_ordinary_epoch.mismatch_overflow ||
		g_ordinary_epoch.opcode_mismatch ||
		g_ordinary_epoch.invalid_engine;
	fprintf(stderr, "[DR-ORDINARY-JOIN] verdict=%s epoch=%llu authority=none "
	        "push=%llu/%llu stale_push=%llu/%llu stale_pop=%llu/%llu "
	        "top=%llu/%llu/%llu/%llu deeper=%llu/%llu/%llu/%llu "
	        "cross_epoch=%llu/%llu/%llu/%llu unmatched=%llu/%llu "
	        "censored_invalidation=%llu/%llu censored_rotation=%llu/%llu "
	        "censored_deeper=%llu/%llu outstanding=%llu/%llu "
	        "aline_excluded=%llu/%llu overflow=%llu receipt_overflow=%llu "
	        "successor=%llu/%llu/%llu/%llu successor_completed=%llu "
	        "successor_abandoned=%llu successor_pending=%u orphan=%llu "
	        "successor_r1_mismatch=%llu successor_opcode_mismatch=%llu "
	        "receipts=%u/%u opcode_mismatch=%llu "
	        "invalid_engine=%llu\n",
	        ordinary_loss ? "INCONCLUSIVE" : "PASS",
	        (unsigned long long)g_stack_epoch.serial,
	        (unsigned long long)g_ordinary_epoch.pushes[0],
	        (unsigned long long)g_ordinary_epoch.pushes[1],
	        (unsigned long long)g_ordinary_epoch.stale_push[0],
	        (unsigned long long)g_ordinary_epoch.stale_push[1],
	        (unsigned long long)g_ordinary_epoch.stale_pop[0],
	        (unsigned long long)g_ordinary_epoch.stale_pop[1],
	        (unsigned long long)g_ordinary_epoch.top[0][0],
	        (unsigned long long)g_ordinary_epoch.top[0][1],
	        (unsigned long long)g_ordinary_epoch.top[1][0],
	        (unsigned long long)g_ordinary_epoch.top[1][1],
	        (unsigned long long)g_ordinary_epoch.deeper[0][0],
	        (unsigned long long)g_ordinary_epoch.deeper[0][1],
	        (unsigned long long)g_ordinary_epoch.deeper[1][0],
	        (unsigned long long)g_ordinary_epoch.deeper[1][1],
	        (unsigned long long)g_ordinary_epoch.cross_epoch[0][0],
	        (unsigned long long)g_ordinary_epoch.cross_epoch[0][1],
	        (unsigned long long)g_ordinary_epoch.cross_epoch[1][0],
	        (unsigned long long)g_ordinary_epoch.cross_epoch[1][1],
	        (unsigned long long)g_ordinary_epoch.unmatched[0],
	        (unsigned long long)g_ordinary_epoch.unmatched[1],
	        (unsigned long long)g_ordinary_epoch.censored_invalidation[0],
	        (unsigned long long)g_ordinary_epoch.censored_invalidation[1],
	        (unsigned long long)g_ordinary_epoch.censored_rotation[0],
	        (unsigned long long)g_ordinary_epoch.censored_rotation[1],
	        (unsigned long long)g_ordinary_epoch.censored_deeper[0],
	        (unsigned long long)g_ordinary_epoch.censored_deeper[1],
	        (unsigned long long)outstanding[0],
	        (unsigned long long)outstanding[1],
	        (unsigned long long)g_ordinary_epoch.aline_excluded[0],
	        (unsigned long long)g_ordinary_epoch.aline_excluded[1],
	        (unsigned long long)g_ordinary_epoch.overflow,
	        (unsigned long long)g_ordinary_epoch.receipt_overflow,
	        (unsigned long long)g_ordinary_epoch.successor[0][0],
	        (unsigned long long)g_ordinary_epoch.successor[0][1],
	        (unsigned long long)g_ordinary_epoch.successor[1][0],
	        (unsigned long long)g_ordinary_epoch.successor[1][1],
	        (unsigned long long)g_ordinary_epoch.successor_completed,
	        (unsigned long long)g_ordinary_epoch.successor_abandoned,
	        g_ordinary_return.active ? 1u : 0u,
	        (unsigned long long)g_ordinary_epoch.successor_orphan,
	        (unsigned long long)g_ordinary_epoch.successor_r1_mismatch,
	        (unsigned long long)g_ordinary_epoch.successor_opcode_mismatch,
	        g_ordinary_epoch.receipt_count, kOrdinaryReceiptCapacity,
	        (unsigned long long)g_ordinary_epoch.opcode_mismatch,
	        (unsigned long long)g_ordinary_epoch.invalid_engine);
	for (unsigned i = 0; i < g_ordinary_epoch.receipt_count; ++i) {
		const OrdinaryReceipt &r = g_ordinary_epoch.receipts[i];
		fprintf(stderr, "[DR-ORDINARY-RECEIPT] index=%u kind=%s epoch=%llu "
		        "event=%llu cell=%08x return_engine=%u match_site=%u "
		        "match_engine=%u match_event=%llu match_saved_r24=%08x "
		        "returned_r24=%08x successor_r1=%08x successor_engine=%u active=",
		        i, r.kind == ORDINARY_RECEIPT_DEEPER ? "DEEPER" : "UNMATCHED",
		        (unsigned long long)r.epoch,
		        (unsigned long long)r.event_sequence, r.cell,
		        (unsigned)r.return_engine, (unsigned)r.match_site,
		        (unsigned)r.match_engine,
		        (unsigned long long)r.match_sequence, r.match_saved_r24,
		        r.returned_r24, r.successor_r1, (unsigned)r.successor_engine);
		for (unsigned site = 0; site < kOrdinaryPushSiteCount; ++site)
			fprintf(stderr, "%s%u/%u", site ? "," : "",
			        r.active[site][0], r.active[site][1]);
		fprintf(stderr, " censored=");
		for (unsigned site = 0; site < kOrdinaryPushSiteCount; ++site)
			fprintf(stderr, "%s%u/%u", site ? "," : "",
			        r.censored[site][0], r.censored[site][1]);
		fprintf(stderr, " authority=none\n");
	}
	fprintf(stderr, "[DR-ORDINARY-SITES] order="
	        "68067d24,68067d74,68067e28,68067e54,68067e88,680684a8 "
	        "authority=none\n");
	fprintf(stderr, "[DR-BSR-TARGET] target=5000011e producer=68067d74 "
	        "lifecycles=%u/%u mismatches=%u/%u lifecycle_overflow=%llu "
	        "mismatch_overflow=%llu authority=none\n",
	        g_ordinary_epoch.target_count, kTargetLifecycleCapacity,
	        g_ordinary_epoch.mismatch_count, kTargetMismatchCapacity,
	        (unsigned long long)g_ordinary_epoch.target_overflow,
	        (unsigned long long)g_ordinary_epoch.mismatch_overflow);
	for (unsigned i = 0; i < g_ordinary_epoch.target_count; ++i) {
		const TargetLifecycle &t = g_ordinary_epoch.target[i];
		fprintf(stderr, "[DR-BSR-LIFECYCLE] index=%u push_event=%llu epoch=%llu "
		        "push_engine=%u push_site=%u cell=%08x saved_r24=%08x "
		        "disposition=%s consumer_event=%llu successor_engine=%u "
		        "returned_r24=%08x authority=none\n", i,
		        (unsigned long long)t.push_event, (unsigned long long)t.epoch,
		        (unsigned)t.push_engine, (unsigned)t.push_site, t.cell,
		        t.saved_r24, target_disposition_name(t.disposition),
		        (unsigned long long)t.consumer_event, (unsigned)t.successor_engine,
		        t.returned_r24);
	}
	for (unsigned i = 0; i < g_ordinary_epoch.mismatch_count; ++i) {
		const TargetMismatchReceipt &r = g_ordinary_epoch.mismatch[i];
		fprintf(stderr, "[DR-ORDINARY-TOP-MISMATCH] index=%u push_event=%llu "
		        "epoch=%llu push_engine=%u push_site=%u cell=%08x "
		        "saved_r24=%08x consumer_event=%llu successor_engine=%u "
		        "returned_r24=%08x authority=none\n", i,
		        (unsigned long long)r.push_event, (unsigned long long)r.epoch,
		        (unsigned)r.push_engine, (unsigned)r.push_site, r.cell,
		        r.saved_r24, (unsigned long long)r.consumer_event,
		        (unsigned)r.successor_engine, r.returned_r24);
	}
}

}  // namespace

extern "C" uint64_t ns_dr_host_reentry_enter(void)
{
	/* Execute68k reaches this C seam directly. Resolve the same rollback gate
	 * before initialization so explicit OFF cannot create observer state or
	 * census merely because a legacy nested execute was attempted. */
	if (!ns_dr_stack_transition_observe_enabled())
		return 0;
	ensure_initialized();
	if (!g_state.initialized() || g_state.has_pending() ||
	    g_host_reentry_depth == kHostReentryCapacity) {
		if (g_host_reentry_depth == kHostReentryCapacity)
			++g_host_reentry_census.capacity;
		else
			++g_host_reentry_census.pending;
		return 0;
	}
	const ContextFrame &parent = g_state.top();
	StackRef parent_stack;
	if (g_stack_epoch.state != STACK_EPOCH_VALID) {
		++g_host_reentry_census.epoch_invalid;
		++g_host_reentry_census.no_authority;
		return 0;
	}
	if (g_current_bank.current == DR_BANK_UNKNOWN) {
		++g_host_reentry_census.bank_unknown;
		++g_host_reentry_census.no_authority;
		return 0;
	}
	if (!g_current_bank.ref[g_current_bank.current].is_known()) {
		++g_host_reentry_census.bank_ref_unknown;
		++g_host_reentry_census.no_authority;
		return 0;
	}
	if (!boundary_ok(g_state.stack_authority(parent.id, &parent_stack))) {
		++g_host_reentry_census.stack_authority_missing;
		++g_host_reentry_census.no_authority;
		return 0;
	}
	if (parent.owner != g_current_bank.owner) {
		++g_host_reentry_census.owner_mismatch;
		++g_host_reentry_census.wrong_owner;
		return 0;
	}
	if (parent.producer_generation != g_current_bank.generation) {
		++g_host_reentry_census.generation_mismatch;
		++g_host_reentry_census.wrong_owner;
		return 0;
	}
	if (!parent_stack.same_claim(g_current_bank.ref[g_current_bank.current])) {
		++g_host_reentry_census.stack_mismatch;
		++g_host_reentry_census.wrong_owner;
		return 0;
	}
	if (!parent.current_stream.is_known()) {
		++g_host_reentry_census.stream_unknown;
		++g_host_reentry_census.no_authority;
		return 0;
	}

	uint32_t serial = g_host_reentry_serial++;
	if (g_host_reentry_serial == 0) ++g_host_reentry_serial;
	FrameClaim claim;
	claim.id = FrameId::from_producer(0x68120000u + serial);
	claim.owner = parent.owner;
	claim.producer_generation = parent.producer_generation;
	const ProducerId producer = ProducerId::from_producer(PRODUCER_HOST_REENTRY);
	claim.current_stream = StreamRef::known(parent.current_stream.realm(),
		parent.current_stream.encoding(), producer, claim.owner,
		claim.producer_generation);
	claim.parent_stream = parent.current_stream;
	claim.target = TargetRef::known(parent.current_stream.realm(),
		parent.current_stream.encoding(), producer, claim.owner,
		claim.producer_generation);
	claim.return_ref = ReturnRef::known(parent.current_stream.realm(),
		parent.current_stream.encoding(), producer, claim.owner,
		claim.producer_generation);
	claim.stack = parent_stack;

	TxnId txn;
	if (!boundary_ok(g_state.stage_host_reentry_enter(claim, &txn)) ||
	    !boundary_ok(g_state.validate(txn))) {
		if (g_state.has_pending() && g_state.pending().id == txn)
			g_state.abort_pending(txn);
		++g_host_reentry_census.pending;
		return 0;
	}
	HostReentryEntry &entry = g_host_reentry[g_host_reentry_depth];
	entry = HostReentryEntry();
	entry.active = true;
	entry.token = (static_cast<uint64_t>(serial) << 32) | txn.value();
	entry.parent = parent.id;
	entry.owner = claim.owner;
	entry.stack = claim.stack;
	entry.return_ref = claim.return_ref;
	entry.txn = txn;
	++g_host_reentry_census.entered;
	if (g_host_reentry_depth) ++g_host_reentry_census.nested;
	return entry.token;
}

extern "C" int ns_dr_host_reentry_commit_enter(uint64_t token)
{
	if (g_host_reentry_depth >= kHostReentryCapacity) return 0;
	HostReentryEntry &entry = g_host_reentry[g_host_reentry_depth];
	if (!entry.active || entry.committed || entry.token != token) {
		if (entry.active && !entry.committed && g_state.has_pending() &&
		    g_state.pending().id == entry.txn)
			g_state.abort_pending(entry.txn);
		entry = HostReentryEntry();
		++g_host_reentry_census.stale;
		return 0;
	}
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.mark_operated(entry.txn)) ||
	    !boundary_ok(g_state.commit(entry.txn, &receipt)) ||
	    receipt.frame_kind != FrameKind::HostReentry) {
		if (g_state.has_pending() && g_state.pending().id == entry.txn)
			g_state.abort_pending(entry.txn);
		entry = HostReentryEntry();
		++g_host_reentry_census.pending;
		return 0;
	}
	entry.committed = true;
	entry.frame = receipt.frame;
	++g_host_reentry_depth;
	++g_host_reentry_census.committed;
	return 1;
}

extern "C" int ns_dr_host_reentry_exit(uint64_t token, int authenticated_exec_return)
{
	if (g_host_reentry_depth == 0) {
		++g_host_reentry_census.stale;
		return 0;
	}
	HostReentryEntry &entry = g_host_reentry[g_host_reentry_depth - 1];
	if (!authenticated_exec_return) {
		++g_host_reentry_census.missing_exec_return;
		/* Without the exact CPU bridge receipt this is not a return. Globally
		 * revoke the dependent boundary stack instead of forging a pop from the
		 * fact that a host function happened to return. */
		host_reentry_censor_all();
		return 0;
	}
	/* BoundaryState generation is a mutation serial, not a frame incarnation:
	 * an authenticated child may push and pop while this host frame remains
	 * committed. Exact top identity plus the inherited owner/StackRef claim
	 * below proves that balanced lifetime without accepting an unretired child. */
	if (!entry.active || !entry.committed || entry.token != token ||
	    g_state.has_pending() ||
	    g_state.top().id != entry.frame ||
	    g_state.top().kind != FrameKind::HostReentry) {
		++g_host_reentry_census.wrong_top;
		host_reentry_censor_all();
		return 0;
	}
	StackRef current;
	if (g_stack_epoch.state != STACK_EPOCH_VALID ||
	    g_current_bank.current == DR_BANK_UNKNOWN ||
	    g_current_bank.owner != entry.owner ||
	    !boundary_ok(g_state.stack_authority(entry.frame, &current)) ||
	    !current.same_claim(entry.stack) ||
	    !g_current_bank.ref[g_current_bank.current].same_claim(entry.stack)) {
		++g_host_reentry_census.wrong_owner;
		host_reentry_censor_all();
		return 0;
	}
	TxnId txn;
	BoundaryReceipt receipt;
	if (!boundary_ok(g_state.stage_host_reentry_exit(entry.frame,
	        entry.return_ref, &txn)) ||
	    !boundary_ok(g_state.validate(txn)) ||
	    !boundary_ok(g_state.mark_operated(txn)) ||
	    !boundary_ok(g_state.commit(txn, &receipt))) {
		if (g_state.has_pending() && g_state.pending().id == txn)
			g_state.abort_pending(txn);
		++g_host_reentry_census.pending;
		return 0;
	}
	const FrameId parent = entry.parent;
	--g_host_reentry_depth;
	entry = HostReentryEntry();
	if (g_state.top().id != parent) {
		/* Receipt already committed; report the impossible contract breach loudly. */
		++g_host_reentry_census.wrong_top;
		return 0;
	}
	++g_host_reentry_census.exited;
	return 1;
}

extern "C" int ns_dr_stack_transition_observe_enabled(void)
{
	if (__builtin_expect(g_stack_transition_gate < 0, false)) {
		const char *gate = getenv("NS_M18_DR_STACK_TRANSITIONS");
		/* This heavyweight observer must be explicitly armed before code generation,
		 * so ordinary runs emit no hook and preserve the old instruction bytes. On the
		 * measured NewWorld 9.2.2 path, the same-config 10-second checkpoint fell from
		 * 272M blocks OFF to about 6.8M ON (~40x), and Finder READY moved from 23.3s to
		 * minutes. Keep it for bounded diagnostic runs, not product execution. Unknown
		 * tokens fail closed; the exact-ROM guard remains the authority boundary. */
		g_stack_transition_gate = gate && strcmp(gate, "1148") == 0 ? 2 :
			env_explicitly_on(gate) ? 1 : 0;
		if (g_stack_transition_gate)
			fprintf(stderr, "[DR-STACK-TRANSITION] observer ARMED mode=%s "
			        "(fail-closed; retained routes authoritative, "
			        "remaining routes evidence-only)\n",
			        g_stack_transition_gate == 2 ? "1148" : "full");
	}
	return g_stack_transition_gate;
}

extern "C" int ns_dr_stack_transition_is_site(uint32_t pc)
{
	if (g_stack_transition_gate == 2)
		return ((pc >= 0x680688bcu && pc <= 0x680688d8u) ||
		        (pc >= 0x68067e0cu && pc <= 0x68067e2cu)) &&
		       ((pc & 3u) == 0);
	if (pc==0x00f245a0u || pc==0x00f245a4u || pc==0x00f245a8u) return 1;
	if (nk_context_site_index(pc) >= 0) return 1;
	if (a5_writer_find_pc(pc)) return 1;
	if (a6_writer_find_pc(pc)) return 1;
	switch (pc) {
	case 0x68065964u: case 0x6806596cu: case 0x68065970u: case 0x68065974u:
	case 0x680661fcu: case 0x68066200u: case 0x68066204u: case 0x68066208u:
	case 0x6806620cu: case 0x68066210u: case 0x68066214u:
	case 0x6806621cu: case 0x68066220u: case 0x68066224u: case 0x68066228u:
	case 0x6806622cu: case 0x68066230u: case 0x68066234u: case 0x68066238u:
	case 0x68063360u: case 0x68063364u: case 0x68063368u:
	case 0x68063370u: case 0x68063374u:
		return 1;
	}
	switch (pc) {
	case 0x680661c0u: case 0x680661c4u: case 0x680661c8u:
	case 0x680661ccu: case 0x680661d0u: case 0x680661d4u:
	case 0x680661d8u:
	case 0x680661e0u: case 0x680661e4u: case 0x680661e8u:
	case 0x680661ecu: case 0x680661f0u: case 0x680661f4u:
	case 0x68068854u: case 0x68068858u: case 0x6806885cu:
	case 0x68068860u: case 0x68068864u: case 0x68068868u:
	case 0x6806886cu: case 0x68068870u:
	case 0x680688bcu: case 0x680688c0u:
	case 0x680688c4u: case 0x680688c8u: case 0x680688ccu:
	case 0x680688d0u: case 0x680688d4u: case 0x680688d8u:
		return 1;
	}
	if (ordinary_epoch_site(pc) || ordinary_epoch_aline_site(pc) ||
	    ordinary_jsr_site(pc) || pc_relative_jsr_evidence_site(pc) ||
	    mixed_context_evidence_site(pc) ||
	    r1_relocation_site(pc) ||
	    exception_entry_site(pc) || rte_site_index(pc) >= 0 ||
	    (pc >= 0x6806c68cu && pc <= 0x6806c69cu && ((pc & 3u) == 0)) ||
	    pc == 0x6806e6ccu || pc == 0x6806e6d0u ||
	    pc == 0x680616ccu || pc == 0x680616d0u || pc == 0x680616d4u ||
	    pc == 0x680a73a0u || pc == 0x680a73a4u ||
	    (pc >= 0x68067de0u && pc <= 0x68067e00u && ((pc & 3u) == 0)) ||
	    (pc >= 0x68067da0u && pc <= 0x68067dbcu && ((pc & 3u) == 0)))
		return 1;
	if (stack_transition_pc_is_pinned(pc)) {
		return 1;
	}
	for (unsigned i = 0; i < kStackTransitionAdapterCount; ++i)
		if (kStackTransitionAdapters[i].successor_pc == pc)
			return 1;
	return 0;
}

extern "C" int ns_dr_stack_transition_block_has_site(uint32_t pc,
	uint32_t instructions)
{
	if (instructions == 0) return 0;
	const uint64_t lo = pc;
	const uint64_t hi = lo + (uint64_t)instructions * 4u;
	if (g_stack_transition_gate == 2) {
		for (uint32_t site = 0x680688bcu; site <= 0x680688d8u; site += 4u)
			if (lo <= site && site < hi) return 1;
		for (uint32_t site = 0x68067e0cu; site <= 0x68067e2cu; site += 4u)
			if (lo <= site && site < hi) return 1;
		return 0;
	}
	/* Arena blocks already feed the complete transition stream, including
	 * explicit rejects. Outside it, admit only a block containing an exact
	 * relocated NK context or scoped scheduler-save word. */
	if (lo < 0x68100000ull && hi > 0x68000000ull) return 1;
	static const uint32_t sites[] = { 0x00f12b68u, 0x00f12b6cu,
		0x00f12b70u,
		0x00f12c38u, 0x00f12c40u, 0x00f12c44u,
		0x00f245a0u, 0x00f245a4u, 0x00f245a8u };
	for (unsigned i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i)
		if (lo <= sites[i] && sites[i] < hi) return 1;
	return 0;
}

extern "C" int ns_dr_stack_transition_operands(uint32_t pc, uint32_t opcode,
	int *ra, int *rb, int *rc)
{
	if (pc==0x00f245a0u || pc==0x00f245a4u || pc==0x00f245a8u) {
		if (ra) *ra=pc==0x00f245a0u?14:6;
		if (rb) *rb=pc==0x00f245a4u?8:-1;
		if (rc) *rc=-1;
		return 1;
	}
	if (mixed_context_evidence_site(pc)) {
		int a = -1, b = -1;
		if (pc == 0x6806e14cu || pc == 0x6806e25cu) { a = 24; b = 5; }
		else if (pc == 0x6806e150u) { a = 0; b = 5; }
		else if (pc == 0x6806e154u) { a = 8; b = 5; }
		else if (pc == 0x6806e190u) { a = 3; b = 1; }
		else if (pc == 0x6806e194u) { a = 3; b = 0; }
		else if (pc == 0x6806e8c4u) a = 3;
		else if (pc == 0x6806e244u) a = 1;
		else if (pc == 0x6806e1a0u) { a = 3; b = 1; }
		else if (pc == 0x6806e1a4u) { a = 1; b = 3; }
		else if (pc == 0x6806e1f4u || pc == 0x6806e228u) a = 5;
		else if (pc == 0x6806e1f8u) a = 25;
		else if (pc == 0x6806e200u) a = 24;
		else if (pc == 0x6806e260u) { a = 4; b = 5; }
		if (ra) *ra = a;
		if (rb) *rb = b;
		if (rc) *rc = -1;
		return 1;
	}
	const int nk_site = nk_context_site_index(pc);
	if (nk_site >= 0) {
		int a = -1, b = -1;
		/* Only instruction operands are exported. The c44 successor deliberately
		 * exports none; sampling r1/r6/r8 there would turn register residue into
		 * apparent evidence. */
		if (nk_site == 0) a = 1;
		else if (nk_site == 1) { a = 6; b = 8; }
		else if (nk_site == 2) a = 6;
		else if (nk_site == 3) a = 6;
		else if (nk_site == 4) { a = 1; b = 8; }
		if (ra) *ra = a; if (rb) *rb = b; if (rc) *rc = -1;
		return 1;
	}
	if (pc == 0x6806e6ccu || pc == 0x6806e6d0u) {
		if (ra) *ra = pc == 0x6806e6ccu ? 1 : -1;
		if (rb) *rb = -1; if (rc) *rc = -1;
		return 1;
	}
	if (pc == 0x680616ccu || pc == 0x680616d0u || pc == 0x680616d4u) {
		int a = -1, b = -1, c = -1;
		if (pc == 0x680616ccu) a = 24;
		else if (pc == 0x680616d0u) { a = 4; b = 1; c = 27; }
		if (ra) *ra = a; if (rb) *rb = b; if (rc) *rc = c;
		return 1;
	}
	if (pc == 0x680a73a0u || pc == 0x680a73a4u ||
	    (pc >= 0x68067de0u && pc <= 0x68067e00u && ((pc & 3u) == 0))) {
		int a = -1, b = -1;
		if (pc == 0x680a73a0u) a = 1;
		else if (pc == 0x680a73a4u) { a = 24; b = 1; }
		else if (pc == 0x68067de0u || pc == 0x68067de4u || pc == 0x68067df8u)
			a = 24;
		else if (pc == 0x68067de8u) a = 23;
		else if (pc == 0x68067decu) { a = 6; b = 29; }
		else if (pc == 0x68067df0u) a = 29;
		else if (pc == 0x68067df4u) { a = 1; b = 27; }
		else if (pc == 0x68067dfcu) a = 1;
		if (ra) *ra = a; if (rb) *rb = b; if (rc) *rc = -1;
		return 1;
	}
	if (pc >= 0x68067da0u && pc <= 0x68067dbcu && ((pc & 3u) == 0)) {
		int a = -1, b = -1;
		if (pc == 0x68067da0u || pc == 0x68067da4u || pc == 0x68067db4u)
			a = 24;
		else if (pc == 0x68067da8u) a = 23;
		else if (pc == 0x68067dacu) { a = 27; b = 29; }
		else if (pc == 0x68067db0u) a = 29;
		else if (pc == 0x68067db8u) a = 1;
		if (ra) *ra = a; if (rb) *rb = b; if (rc) *rc = -1;
		return 1;
	}
	const A5WriterAdapter *a5writer = a5_writer_find_pc(pc);
	if (a5writer) {
		if (ra) *ra = a5writer->operand_a;
		if (rb) *rb = a5writer->operand_b;
		if (rc) *rc = -1;
		return 1;
	}
	if (pc == 0x68065970u) {
		if (ra) *ra = 21; if (rb) *rb = -1; if (rc) *rc = -1;
		return 1;
	}
	const A6WriterAdapter *writer = a6_writer_find_pc(pc);
	if (writer) {
		if (ra) *ra = writer->operand_a;
		if (rb) *rb = writer->operand_b;
		if (rc) *rc = -1;
		return 1;
	}
	int a6a = -1, a6b = -1;
	switch (pc) {
	case 0x680661c0u: a6a = 22; a6b = 1; break;
	case 0x680661ccu: a6a = 22; a6b = 1; break;
	case 0x680661d0u: a6a = 1; a6b = 27; break;
	case 0x680661ecu: a6a = 22; break;
	case 0x680661f0u: a6a = 22; a6b = 3; break;
	case 0x68068854u: a6a = 22; break;
	case 0x68068858u: a6a = 3; break;
	case 0x68068868u: a6a = 22; break;
	case 0x6806886cu: a6a = 22; a6b = 3; break;
	case 0x680688bcu: a6a = 22; break;
	case 0x680688c0u: a6a = 22; a6b = 24; break;
	case 0x680688c4u: a6a = 24; a6b = 1; break;
	case 0x680688c8u: a6a = 24; break;
	case 0x680688d8u: a6a = 3; break;
	case 0x68067e0cu: a6a = 24; break;
	case 0x68067e10u: a6a = 3; break;
	case 0x68067e14u: a6a = 3; break;
	case 0x68067e18u: a6a = 27; break;
	case 0x68067e1cu: a6a = 23; break;
	case 0x68067e20u: a6a = 29; break;
	case 0x68067e24u: a6a = 3; break;
	case 0x68067e28u: a6a = 1; a6b = 24; break;
	case 0x68067e2cu: a6a = 3; break;
	default:
		if (ns_dr_stack_transition_is_site(pc) &&
		    ((pc >= 0x680661c0u && pc <= 0x680661f4u) ||
		     (pc >= 0x68068854u && pc <= 0x68068870u) ||
		     (pc >= 0x680688bcu && pc <= 0x680688d8u) ||
		     (pc >= 0x68067e0cu && pc <= 0x68067e2cu))) {
			if (ra) *ra = -1; if (rb) *rb = -1; if (rc) *rc = -1;
			return 1;
		}
		break;
	}
	if (a6a >= 0) {
		if (ra) *ra = a6a; if (rb) *rb = a6b; if (rc) *rc = -1;
		return 1;
	}
	const StackTransitionAdapter *adapter = stack_transition_find(pc, opcode, NULL);
	if (!adapter && pc == 0x68067d70u) {
		if (ra) *ra = 24; if (rb) *rb = -1; if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && pc >= 0x6806c68cu && pc <= 0x6806c6a0u &&
	    ((pc & 3u) == 0)) {
		int a = -1, b = -1;
		if (pc == 0x6806c68cu || pc == 0x6806c69cu) a = 1;
		else if (pc == 0x6806c690u) a = 31;
		else if (pc == 0x6806c694u) { a = 4; b = 5; }
		else if (pc == 0x6806c698u || pc == 0x6806c6a0u) a = 5;
		if (ra) *ra = a; if (rb) *rb = b; if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && (pc == 0x6806e194u || pc == 0x6806e1a4u)) {
		if (pc == 0x6806e194u) {
			if (ra) *ra = 3; if (rb) *rb = -1; if (rc) *rc = -1;
		} else {
			/* At the pre-e1a4 hook, r1 is the post-e1a0 result while r3 still
			 * identifies the ContextBlock whose slot supplied it. */
			if (ra) *ra = 1; if (rb) *rb = 3; if (rc) *rc = -1;
		}
		return 1;
	}
	const int rte_site = rte_site_index(pc);
	if (!adapter && rte_site >= 0) {
		int a = -1;
		if (pc == 0x6806c6a0u) a = 5;
		else if (pc == 0x6806c6a4u || pc == 0x6806c6acu ||
		         pc == 0x6806c6b0u) a = 1;
		else if (pc == 0x6806c3ecu || pc == 0x6806c3f4u) a = 7;
		else if (pc == 0x6806c3f0u) a = 4;
		else if (pc == 0x6806c6b8u || pc == 0x6806c6bcu) a = 3;
		if (ra) *ra = a; if (rb) *rb = -1; if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && exception_entry_site(pc)) {
		int a = -1, b = -1;
		if (pc == 0x6806d7d0u) { a = 24; b = 1; }
		else if (pc == 0x6806d7d4u) a = 6;
		else if (pc == 0x6806d7d8u) { a = 28; b = 7; }
		else if (pc == 0x6806d7dcu) { a = 6; b = 1; }
		else if (pc == 0x6806d7e0u || pc == 0x6806d7e4u) a = 24;
		if (ra) *ra = a;
		if (rb) *rb = b;
		if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && ordinary_jsr_site(pc)) {
		int a = -1;
		if (pc == 0x68067e0cu) a = 24;
		else if (pc == 0x68067e10u || pc == 0x68067e14u ||
		         pc == 0x68067e24u || pc == 0x68067e2cu) a = 3;
		else if (pc == 0x68067e18u) a = 27;
		else if (pc == 0x68067e1cu) a = 23;
		else if (pc == 0x68067e20u) a = 29;
		else if (pc == 0x68067e28u) a = 1;
		if (ra) *ra = a;
		if (rb) *rb = pc == 0x68067e28u ? 24 : -1;
		if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && r1_relocation_site(pc)) {
		int a = -1, b = -1;
		if (pc == 0x68097170u) { a = 22; b = 27; }
		else if (pc == 0x68097174u) a = 4;
		else if (pc == 0x68060fc0u) { a = 24; b = 27; }
		else if (pc == 0x68060fc4u) { a = 4; b = 15; }
		else if (pc == 0x68060fc8u) { a = 15; b = 27; }
		else if (pc == 0x68086438u) { a = 4; b = 15; }
		else if (pc == 0x6808643cu) a = 4;
		else if (pc == 0x68066440u) { a = 24; b = 27; }
		else if (pc == 0x68066444u) a = 24;
		else if (pc == 0x68066448u) { a = 29; b = 27; }
		else if (pc == 0x6806644cu) a = 29;
		else if (pc == 0x68066450u) { a = 6; b = 4; }
		else if (pc == 0x68066454u) { a = 24; b = 27; }
		else if (pc == 0x68066458u) { a = 6; b = 4; }
		else if (pc == 0x6806645cu) a = 4;
		else if (pc == 0x680b2060u) { a = 24; b = 3; }
		else if (pc == 0x680b2064u) a = 3;
		else if (pc == 0x680971e0u) { a = 24; b = 27; }
		else if (pc == 0x68060fa4u) a = 24;
		else if (pc == 0x68060fb4u) { a = 4; b = 15; }
		else if (pc == 0x68060fb8u) a = 15;
		else if (pc == 0x680972f8u || pc == 0x680972fcu) a = 1;
		else if (pc == 0x680633ccu) a = 4;
		else if (pc == 0x680633d0u) a = 1;
		else if (pc == 0x680efeb0u) a = 22;
		else if (pc == 0x680efeb4u) { a = 4; b = 22; }
		else if (pc == 0x680649f4u) { a = 4; b = 1; }
		else if (pc == 0x680649f8u || pc == 0x680613f8u) a = 1;
		else if (pc == 0x680613f4u) { a = 4; b = 1; }
		if (ra) *ra = a;
		if (rb) *rb = b;
		if (rc) *rc = -1;
		return 1;
	}
	if (!adapter && (ordinary_epoch_opcode(pc, opcode) ||
	                 ordinary_epoch_aline_opcode(pc, opcode))) {
		/* RTS load observes pre-load r1 only; its authenticated successor observes
		 * the compound's post-load r24 plus the same r1.  This exact result contract
		 * prevents the pre-value or a later hot dispatch from becoming evidence. */
		if (ra) *ra = pc == 0x680a73acu ? 24 : 1;
		if (rb) *rb = (pc == 0x680a73a8u || pc == 0x680a73acu) ?
			(pc == 0x680a73acu ? 1 : 24) : -1;
		if (rc) *rc = -1;
		return 1;
	}
	if (ra) *ra = adapter ? adapter->operand_a : -1;
	if (rb) *rb = adapter ? adapter->operand_b : -1;
	if (rc) *rc = adapter ? adapter->operand_c : -1;
	return adapter != NULL;
}

extern "C" void ns_dr_rac_rfi_committed(uint32_t rfi_pc, uint32_t target,
	uint32_t lr, uint32_t r1)
{
	if (!ns_dr_stack_transition_observe_enabled() || !RomCompatIsV0227())
		return;
	/* execute_rfi supplies only the compatibility-derived relocated NK RFI.
	 * The live-proven SRR0/LR relation is a scoped authority input, but this
	 * callback itself neither stages nor commits BoundaryState. */
	(void)rfi_pc;
	if (g_rac_scoped_active < 0) return;
	const unsigned slot=(unsigned)g_rac_scoped_active;
	if (slot>=kRacChildCapacity) return;
	RacChildLineage &l=g_rac_child[slot];
	if (!l.active || l.step!=5 || l.incarnation!=g_nk_context_incarnation)
		return;
	++g_rac_rfi_census.observed;
	if (l.rfi_disposition) { ++g_rac_rfi_census.replay; return; }
	if (g_rac_rfi_receipt.active) {
		++g_rac_rfi_census.mismatch;
		rac_rfi_censor(slot);
		return;
	}
	/* Nested RFI targets are exclusion traffic, not a contradictory return.
	 * Only the architectural transfer to e1a0 may seal this authority input. */
	if (target!=0x6806e1a0u) {
		++g_rac_rfi_census.nested;
		return;
	}
	if (!l.scheduler_save_sealed) {
		++g_rac_rfi_census.mismatch;
		rac_child_reject(slot);
		return;
	}
	if (lr!=0x6806e1a0u) {
		l.rfi_disposition=2;
		++g_rac_rfi_census.mismatch;
		return;
	}
	++g_rac_rfi_census.retained;
	g_rac_rfi_receipt.active=true;
	g_rac_rfi_receipt.child_slot=(uint8_t)slot;
	g_rac_rfi_receipt.dr_engine=l.engine;
	g_rac_rfi_receipt.nk_engine=l.nk_engine;
	g_rac_rfi_receipt.key=l.child_key;
	g_rac_rfi_receipt.target=target;
	g_rac_rfi_receipt.lr=lr;
	g_rac_rfi_receipt.rfi_r1=r1;
	g_rac_rfi_receipt.incarnation=l.incarnation;
	g_rac_rfi_receipt.direct_version=l.direct_version;
}

extern "C" void ns_dr_rac_rfi_census_committed(uint32_t rfi_pc,
	uint32_t target, uint32_t lr, uint32_t r1)
{
	if (!ns_dr_stack_transition_observe_enabled() || !RomCompatIsV0227() ||
	    g_rac_scoped_active < 0)
		return;
	const unsigned slot=(unsigned)g_rac_scoped_active;
	if (slot>=kRacChildCapacity) return;
	const RacChildLineage &l=g_rac_child[slot];
	/* The scheduler seal is the semantic scope. Recording every machine RFI
	 * globally would create a noisy address census; this narrow window answers
	 * whether the unmatched child used another transfer. LR/r1 remain residue:
	 * no numeric equality here can authorize a child, route, or restored value. */
	if (!l.active || l.step!=5 || !l.scheduler_save_sealed ||
	    l.incarnation!=g_nk_context_incarnation)
		return;
	RacRfiRouteCensus &c=g_rac_rfi_route_census;
	++c.observed;
	if (rfi_pc==0x00f24524u) ++c.known_source; else ++c.other_source;
	if (target==0x6806e1a0u) ++c.target_e1a0; else ++c.wrong_target;
	if (lr==0x6806e1a0u) ++c.lr_e1a0; else ++c.wrong_lr;
	for (unsigned i=0; i<c.route_count; ++i) {
		RacRfiRouteTuple &t=c.route[i];
		/* Route identity is the architectural transfer triple. r1 and lineage
		 * are first-sample context only: including per-child residue here makes
		 * ordinary repetitions exhaust the bound and hide a rare new source. */
		if (t.source==rfi_pc && t.target==target && t.lr==lr) {
			if (t.first_r1!=r1) ++t.r1_changed;
			if (t.first_key!=l.child_key ||
			    t.first_direct_version!=l.direct_version ||
			    t.first_incarnation!=l.incarnation ||
			    t.first_child_slot!=slot || t.first_dr_engine!=l.engine ||
			    t.first_nk_engine!=l.nk_engine)
				++t.lineage_changed;
			++t.count;
			return;
		}
	}
	if (c.route_count>=kRacRfiRouteCapacity) {
		++c.overflow;
		return;
	}
	RacRfiRouteTuple &t=c.route[c.route_count++];
	t.source=rfi_pc; t.target=target; t.lr=lr; t.first_r1=r1;
	t.first_key=l.child_key; t.first_direct_version=l.direct_version;
	t.first_incarnation=l.incarnation; t.first_dr_engine=l.engine;
	t.first_nk_engine=l.nk_engine; t.first_child_slot=(uint8_t)slot; t.count=1;
}

extern "C" void ns_dr_stack_transition_instruction(int engine, uint32_t pc,
	uint32_t opcode, uint32_t opa, uint32_t opb, uint32_t opc)
{
	if (!ns_dr_stack_transition_observe_enabled())
		return;
	if (g_stack_transition_gate == 2) {
		/* This mode exists solely to join the authenticated dynamic ptch/420
		 * frame to the normal native bridge.  Do not feed a sparse subset into
		 * the general stack ledger: that would let an evidence-only receipt mint
		 * transition authority. */
		ns_m18_vm_payload_return_stack_transition(engine, pc, opcode, opa, opb, opc);
		return;
	}
	rac_scheduler_save_intervening(pc);
	rac_rfi_intervening_instruction(engine,pc,opcode,opa);
	if (rac_scheduler_save_observe(engine,pc,opcode,opa,opb)) return;
	g_authority_current_pc = pc;
	g_authority_current_opcode = opcode;
	g_authority_current_engine = (uint8_t)engine;
	g_authority_current_a = opa;
	g_authority_current_b = opb;
	if (engine == NS_DR_STACK_ENGINE_JIT || engine == NS_DR_STACK_ENGINE_INTERP)
		++g_stack_census.engine_instructions[engine];
	if (!RomCompatIsV0227()) {
		const int rte_ei = ordinary_engine_index(engine);
		if (rte_ei >= 0 && g_rte_prelude[rte_ei]) {
			++g_rte.prelude_mismatch;
			g_rte_prelude[rte_ei] = false;
		}
		++g_stack_census.identity_mismatch;
		stack_epoch_invalidate();
		stack_transition_abandon_pending();
		if (g_movec_pending.active) {
			stack_transition_reject(g_movec_pending.adapter,
				g_movec_pending.a, g_movec_pending.b, g_movec_pending.c);
			g_movec_pending.active = false;
			++g_stack_census.movec_abandoned;
		}
		if (g_reset_step)
			stack_transition_reset_abandon();
		if (g_generic_step) {
			++g_stack_census.generic_abandoned;
			g_generic_step = 0;
		}
		if (g_fixed_kind) {
			++g_stack_census.fixed_abandoned;
			g_fixed_kind = g_fixed_step = 0;
		}
		return;
	}
	if (mixed_context_evidence_site(pc)) {
		mixed_context_evidence_observe(engine, pc, opcode, opa, opb);
		/* The envelope's non-context milestones are exact evidence hooks, not
		 * generic stack transitions.  Letting them fall through would make the
		 * shared native-call return at fa00 look like an unknown stack writer and
		 * destroy the typed snapshot that e1a4 is specifically meant to restore. */
		if (pc != 0x6806e190u && pc != 0x6806e194u &&
		    pc != 0x6806e1a0u && pc != 0x6806e1a4u) {
			++g_stack_census.exact_hits;
			++g_stack_census.semantic_hits;
			return;
		}
	}
	if (nk_context_observe(engine, pc, opcode, opa, opb)) {
		++g_stack_census.exact_hits;
		++g_stack_census.semantic_hits;
		return;
	}
	r1_base_observe(engine, pc, opcode, opa, opb);
	r1_relocation_observe(engine, pc, opcode, opa, opb);
	const bool activation_restore_consumed =
		activation_restore_observe(engine, pc, opcode, opa);
	const bool aline_consumed =
		aline_exception_observe(engine, pc, opcode, opa, opb, opc);
	if (!aline_consumed)
		ordinary_epoch_observe(engine, pc, opcode, opa, opb);
	if (context_receipt_observe(engine, pc, opcode, opa, opb)) {
		const bool exact_context =
			(pc == 0x6806e190u && opcode == 0x9023010cu) ||
			(pc == 0x6806e194u && opcode == 0x98030000u) ||
			(pc == 0x6806e1a0u && opcode == 0x8023010cu) ||
			(pc == 0x6806e1a4u && opcode == 0x807f0710u);
		if (exact_context) {
			++g_stack_census.exact_hits;
			++g_stack_census.semantic_hits;
		}
		return;
	}
	const bool a5_foreign = a5_foreign_writer_observe(pc, opcode);
	const bool a5_consumed = a5_transition_observe(engine, pc, opcode, opa, opb);
	const bool a6_foreign = activation_restore_consumed ? false :
		a6_foreign_writer_observe(pc, opcode);
	const bool activation_consumed =
		activation_observe(engine, pc, opcode, opa, opb);
	const bool a6_consumed = activation_consumed ||
		a6_transition_observe(engine, pc, opcode, opa, opb);

	const uint64_t generic_completed_before = g_stack_census.generic_completed;
	const bool generic_consumed = stack_transition_generic(engine, pc, opcode, opa, opb, opc);
	const bool fixed_consumed = stack_transition_fixed(engine, pc, opcode);
	/* Run correlation after the bank grammars: at c4c4 a route bit then denotes
	 * a completed typed receipt, not merely arrival at its final opcode. */
	rte_correlation_observe(engine, pc, opcode, opa, opb, opc,
		g_stack_census.generic_completed != generic_completed_before);
	rte_format0_prelude_observe(engine, pc, opcode, opa, opb);
	exception_retire_observe(engine, pc, opcode, opa,
		g_stack_census.generic_completed != generic_completed_before);
	if (pc == 0x6806d7ccu && opcode == 0xb481fff8u) {
		exception_shadow_stage(engine, pc, opcode, opa, opb, opc,
			g_exception_bank_receipt);
		exception_boundary_stage(engine, pc, opcode, opa, opb, opc);
	} else {
		exception_shadow_entry_observe(engine, pc, opcode, opa, opb, opc);
		exception_entry_observe(engine, pc, opcode, opa, opb, opc);
	}
	const bool movec_consumed = stack_transition_movec(pc, opcode, opa, opb, opc);
	const bool reset_consumed = stack_transition_reset(engine, pc, opcode, opa, opb, opc);
	if (g_stack_pending.active) {
		const StackTransitionAdapter &pending =
			kStackTransitionAdapters[g_stack_pending.adapter];
		/* A restartable storage fault re-enters the same pre-operation hook.
		 * Preserve the one staged compound instead of treating the replay as an
		 * intervening instruction or staging a second transaction. */
		if (pc == pending.pc && opcode == pending.opcode &&
		    opa == g_stack_pending.a && opb == g_stack_pending.b &&
		    opc == g_stack_pending.c)
			return;
		if (pc == pending.successor_pc && opcode == pending.successor_opcode) {
			++g_stack_census.completed;
			stack_transition_tuple(pending.pc, g_stack_pending.a,
			                      g_stack_pending.b, g_stack_pending.c);
			/* MOVE to USP writes an untyped r4 value. Completion proves the write,
			 * not its provenance, so any old typed USP reference is now stale. */
			if (pending.pc == 0x6806c6f4u)
				g_current_bank.ref[DR_BANK_USP] = StackRef::unknown();
			g_stack_pending.active = false;
		} else {
			stack_transition_abandon_pending();
		}
	}

	unsigned index = 0;
	const StackTransitionAdapter *adapter = stack_transition_find(pc, opcode, &index);
	/* 65970 remains an explicit reject: the evidence observer may see its
	 * candidate, but must not bypass rejection or preserve typed authority. */
	if (movec_consumed || reset_consumed ||
	    (a5_consumed && pc != 0x68065970u) || a5_foreign ||
	    a6_consumed || a6_foreign)
		return;
	if (!adapter) {
		if (stack_transition_pc_is_pinned(pc)) {
			++g_stack_census.opcode_mismatch;
			stack_epoch_invalidate();
		}
		return;
	}
	++g_stack_census.exact_hits;
	if (adapter->policy == 1)
		++g_stack_census.semantic_hits;
	else
		stack_transition_reject(index, opa, opb, opc);

	/* The generic save/load is one compound event completed only at c4c4; a
	 * second simple pending record would let c4bc falsely complete the save. */
	if (generic_consumed || fixed_consumed ||
	    pc == 0x6806c4b8u || pc == 0x6806c4c0u ||
	    pc == 0x6806c4c4u || adapter->kind == 3)
		return;
	++g_stack_census.started;
	g_stack_pending.active = true;
	g_stack_pending.adapter = index;
	g_stack_pending.a = opa;
	g_stack_pending.b = opb;
	g_stack_pending.c = opc;
}

extern "C" void ns_dr_boundary_report(void)
{
	stack_transition_report();
}
