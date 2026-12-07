#ifndef NEWSHEEP_POST_MAKEREADY_JOIN_STATE_H
#define NEWSHEEP_POST_MAKEREADY_JOIN_STATE_H

#include <stdint.h>
#include <string.h>

enum NsPostMakeReadyStage {
	NS_POST_MR_IDLE = 0,
	NS_POST_MR_AWAIT_UNREADY,
	NS_POST_MR_AWAIT_UNREADY_RETURN,
	NS_POST_MR_AWAIT_READY,
	NS_POST_MR_AWAIT_READY_RETURN,
	NS_POST_MR_AWAIT_DISPATCH,
	NS_POST_MR_AWAIT_RFI,
	NS_POST_MR_AWAIT_RESUME,
	NS_POST_MR_AWAIT_CONSUMER,
	NS_POST_MR_COMPLETE,
	NS_POST_MR_FAILED
};

enum NsPostMakeReadyFamilyAdmission {
	NS_POST_MR_FAMILY_PENDING = 0,
	NS_POST_MR_FAMILY_ADMIT_V0227,
	NS_POST_MR_FAMILY_REFUSE
};

static inline NsPostMakeReadyFamilyAdmission ns_post_mr_family_admission(
	bool family_known, bool v0227, bool v0228, bool v0213)
{
	/* Exact means exactly one admitted identity.  Contradictory family flags are
	 * impossible under the current atomic ROM publication, but refusing them
	 * prevents a future partial publisher from borrowing v02.27's CB layout. */
	if (v0227 && !v0228 && !v0213)
		return NS_POST_MR_FAMILY_ADMIT_V0227;
	if (family_known || v0228 || v0213) return NS_POST_MR_FAMILY_REFUSE;
	return NS_POST_MR_FAMILY_PENDING;
}

static inline bool ns_post_mr_should_install_stop(uint32_t fetch_pc,
	                                              uint32_t target_pc)
{
	return target_pc != 0 && target_pc != fetch_pc;
}

static inline bool ns_post_mr_forward_session_stop(uint32_t fetch_pc,
	                                                uint32_t target_pc)
{
	/* A compiler stop is useful only inside the current sequential fetch page.
	 * An rfi normally resumes another realm, so let the next ordinary dispatch
	 * authenticate that target rather than making the compiler chase it. */
	return target_pc > fetch_pc && (target_pc & 3u) == 0 &&
	       (target_pc & ~0xfffu) == (fetch_pc & ~0xfffu);
}

static inline bool ns_post_mr_block_contains(uint32_t start,
	                                          uint32_t instruction_count,
	                                          uint32_t target)
{
	const uint64_t count = instruction_count ? instruction_count : 1u;
	const uint64_t end = (uint64_t)start + count * 4u;
	/* Refuse a wrapping decoded range. Without this bound, a high block could
	 * claim a low dynamic SRR0 and authenticate a resume before it executes. */
	return end <= 0x100000000ull && target >= start &&
	       (uint64_t)target < end;
}

struct NsPostMakeReadySnapshot {
	uint32_t tcb, context, state_word, flags, saved_pc, saved_msr;
};

enum { NS_POST_MR_PREDICATE_CAP = 9 };
enum {
	NS_POST_MR_PREDICATE_DIRECT_MASK = 0x07fu,
	NS_POST_MR_PREDICATE_GENERIC_MASK = 0x180u
};

static inline uint32_t ns_post_mr_predicate_pc(unsigned index)
{
	static const uint32_t pcs[NS_POST_MR_PREDICATE_CAP] = {
		0x00f1b598u, 0x00f1b5b4u, 0x00f1b5c4u,
		0x00f1b5dcu, 0x00f1b5e4u, 0x00f1b5ecu,
		0x00f1b5f8u, 0x00f232f8u, 0x00f23304u
	};
	return index < NS_POST_MR_PREDICATE_CAP ? pcs[index] : 0u;
}

struct NsPostMakeReadyPredicateRow {
	uint32_t pc, r3, r7, r31, current, priority, cb_cc;
	uint8_t priority_valid, cb_cc_valid;
};

enum { NS_POST_MR_SCHEDULE_POLL_CAP = 256,
	NS_POST_MR_SCHEDULE_LANDMARK_CAP = 16 };

struct NsPostMakeReadySchedulePollRow {
	uint64_t seq;
	uint32_t entry_pc, exit_pc, spcflags, msr;
	uint8_t ee;
};

struct NsPostMakeReadyScheduleLandmark {
	uint32_t pc;
	uint64_t first_seq, last_seq, count;
	uint32_t first_entry_pc, first_exit_pc, first_spcflags, first_msr;
	uint32_t last_entry_pc, last_exit_pc, last_spcflags, last_msr;
	uint8_t first_ee, last_ee;
};

struct NsPostMakeReadySchedulePoll {
	NsPostMakeReadySchedulePollRow rows[NS_POST_MR_SCHEDULE_POLL_CAP];
	NsPostMakeReadyScheduleLandmark landmarks[NS_POST_MR_SCHEDULE_LANDMARK_CAP];
	uint64_t total_polls, dropped;
	uint16_t count;
	uint32_t previous_spcflags;
	uint8_t initialized, previous_ee, previous_valid;

	void init()
	{
		if (initialized) return;
		static const uint32_t pcs[NS_POST_MR_SCHEDULE_LANDMARK_CAP] = {
			0x00f18a4cu, 0x00f18c28u, 0x00f2391cu,
			0x00f12cb0u, 0x00f242a8u, 0x00f242bcu,
			0x00f242c0u, 0x00f244ccu, 0x00f24524u,
			0x6806e8c0u, 0x00f132a4u, 0x00f23308u,
			0x00f25708u, 0x00f24394u, 0x6806da60u,
			0x6806e1a4u
		};
		for (unsigned i = 0; i < NS_POST_MR_SCHEDULE_LANDMARK_CAP; ++i)
			landmarks[i].pc = pcs[i];
		initialized = 1;
	}

	bool record(uint32_t entry_pc, uint32_t exit_pc, uint32_t flags, uint32_t msr)
	{
		init();
		const uint64_t seq = ++total_polls;
		const uint8_t ee = (msr & 0x8000u) ? 1u : 0u;
		/* Retain edges, not a persistent scheduling level. Full MSR remains row
		 * payload but only raw spcflags and architectural EE select transitions. */
		const bool transition = !previous_valid || flags != previous_spcflags ||
		                        ee != previous_ee;
		previous_spcflags = flags; previous_ee = ee; previous_valid = 1;
		bool landmark_first = false;
		for (unsigned i = 0; i < NS_POST_MR_SCHEDULE_LANDMARK_CAP; ++i) {
			if (entry_pc != landmarks[i].pc && exit_pc != landmarks[i].pc) continue;
			NsPostMakeReadyScheduleLandmark &landmark = landmarks[i];
			const bool first = landmark.count == 0;
			landmark_first = landmark_first || first;
			if (first) {
				landmark.first_seq = seq; landmark.first_entry_pc = entry_pc;
				landmark.first_exit_pc = exit_pc; landmark.first_spcflags = flags;
				landmark.first_msr = msr; landmark.first_ee = ee;
			}
			landmark.last_seq = seq; landmark.last_entry_pc = entry_pc;
			landmark.last_exit_pc = exit_pc; landmark.last_spcflags = flags;
			landmark.last_msr = msr; landmark.last_ee = ee; ++landmark.count;
		}
		if (!transition && !landmark_first) return true;
		if (count == NS_POST_MR_SCHEDULE_POLL_CAP) { ++dropped; return false; }
		NsPostMakeReadySchedulePollRow &row = rows[count++];
		row.seq = seq; row.entry_pc = entry_pc; row.exit_pc = exit_pc;
		row.spcflags = flags; row.msr = msr; row.ee = ee;
		return true;
	}
};

enum { NS_ASYNC_DELIVERY_CAPTURE_CAP = 256 };
enum NsAsyncDeliveryKind {
	NS_ASYNC_DELIVERY_PROMOTION = 1,
	NS_ASYNC_DELIVERY_ARBITRATION = 2
};
enum NsAsyncDeliveryChosen {
	NS_ASYNC_DELIVERY_NONE = 0,
	NS_ASYNC_DELIVERY_DEC = 1,
	NS_ASYNC_DELIVERY_EXT = 2,
	NS_ASYNC_DELIVERY_UNKNOWN = 3
};
struct NsAsyncDeliveryRow {
	uint64_t ordinal;
	uint32_t pc_before, pc_after, msr, raw_before, raw_after, depth;
	uint8_t kind, dec_before, ext_before, host_before;
	uint8_t chosen, dec_after, ext_after, host_after;
};
struct NsAsyncDeliveryCapture {
	NsAsyncDeliveryRow rows[NS_ASYNC_DELIVERY_CAPTURE_CAP];
	uint64_t polls, events, dropped, last_ordinal;
	uint16_t count;
	uint8_t configured, armed, overflow, monotonic;

	NsAsyncDeliveryCapture() { memset(this, 0, sizeof(*this)); monotonic = 1; }
	void configure() { configured = 1; }
	void authenticate(bool provider_owned) { if (configured && provider_owned) armed = 1; }
	uint64_t poll() { return armed ? ++polls : 0; }
	void record(uint64_t ordinal, uint8_t kind, uint32_t pc_before,
	            uint32_t pc_after, uint32_t msr, uint32_t depth,
	            uint32_t raw_before, uint32_t raw_after,
	            bool dec_before, bool ext_before, bool host_before,
	            uint8_t chosen, bool dec_after, bool ext_after, bool host_after)
	{
		if (!armed || !ordinal) return;
		++events;
		if (ordinal < last_ordinal) monotonic = 0;
		last_ordinal = ordinal;
		if (count == NS_ASYNC_DELIVERY_CAPTURE_CAP) {
			++dropped; overflow = 1; return;
		}
		NsAsyncDeliveryRow &r = rows[count++];
		r.ordinal = ordinal; r.kind = kind; r.pc_before = pc_before;
		r.pc_after = pc_after; r.msr = msr; r.depth = depth;
		r.raw_before = raw_before; r.raw_after = raw_after;
		r.dec_before = dec_before; r.ext_before = ext_before;
		r.host_before = host_before; r.chosen = chosen;
		r.dec_after = dec_after; r.ext_after = ext_after; r.host_after = host_after;
	}
};

enum { NS_POST_MR_SC_CAP = 16 };

enum NsPostMakeReadyScStage {
	NS_POST_MR_SC_CALLER = 1,
	NS_POST_MR_SC_DISPATCH,
	NS_POST_MR_SC_TARGET,
	NS_POST_MR_SC_COMPLETE,
	NS_POST_MR_SC_FAILED
};

enum NsPostMakeReadyScFailure {
	NS_POST_MR_SC_FAIL_NONE = 0,
	NS_POST_MR_SC_FAIL_SELECTOR,
	NS_POST_MR_SC_FAIL_SRR0,
	NS_POST_MR_SC_FAIL_SELECTOR_RANGE,
	NS_POST_MR_SC_FAIL_TARGET
};

/* The admitted v02.27 NanoKernel parcel is 105280 bytes and is relocated at
 * 0x00f10000. Dispatcher table targets must remain inside that exact image;
 * alignment alone would admit arbitrary guest data as executable authority. */
enum { NS_POST_MR_NK_EXEC_BEGIN = 0x00f10000u,
	NS_POST_MR_NK_EXEC_END = 0x00f29b40u };

static inline bool ns_post_mr_sc_target_admitted(uint32_t pc)
{
	return (pc & 3u) == 0 && pc >= NS_POST_MR_NK_EXEC_BEGIN &&
	       pc < NS_POST_MR_NK_EXEC_END;
}

struct NsPostMakeReadyScRow {
	uint64_t generation;
	uint32_t caller_pc, expected_srr0, caller_selector;
	uint32_t r3, r7, lr, r1, current;
	uint32_t dispatch_selector, dispatch_srr0, handler_target, actual_target;
	uint8_t stage, selector_match, srr0_match, failure;
};

struct NsPostMakeReadyScCensus {
	NsPostMakeReadyScRow rows[NS_POST_MR_SC_CAP]; /* active LIFO frames */
	NsPostMakeReadyScRow history[NS_POST_MR_SC_CAP];
	NsPostMakeReadyScRow special_samples[3];
	uint64_t next_generation, liveness, wrong_current, read_fail;
	uint64_t selector_mismatch, srr0_mismatch, selector_range_invalid;
	uint64_t target_invalid, dropped, evicted_incomplete, evicted_terminal;
	uint64_t unmatched_dispatch, order_violation, active_overflow;
	uint64_t special_minus3, special_minus2, special_minus1, invalid_caller_selector;
	uint64_t total_complete, total_failed;
	uint64_t next_special_generation;
	uint8_t count, history_count, unknown_depth, special_seen_mask;

	NsPostMakeReadyScCensus() { memset(this, 0, sizeof(*this)); }

	NsPostMakeReadyScRow *pending() { return count ? &rows[count - 1u] : 0; }
	const NsPostMakeReadyScRow *pending() const { return count ? &rows[count - 1u] : 0; }

	void archive_top()
	{
		if (!count) return;
		if (rows[count - 1u].stage == NS_POST_MR_SC_COMPLETE) ++total_complete;
		else ++total_failed;
		unsigned slot = history_count;
		if (history_count < NS_POST_MR_SC_CAP) ++history_count;
		else {
			slot = 0;
			for (unsigned i = 1; i < history_count; ++i)
				if (history[i].generation < history[slot].generation) slot = i;
			++evicted_terminal;
		}
		history[slot] = rows[count - 1u];
		--count;
	}

	bool caller(bool scope, bool current_valid, uint32_t provider_tcb,
	            uint32_t current_tcb, uint32_t caller_pc, uint32_t selector,
	            uint32_t r3, uint32_t r7, uint32_t lr, uint32_t r1)
	{
		if (!scope || !provider_tcb) return false;
		++liveness;
		if (!current_valid) { ++read_fail; return false; }
		if (current_tcb != provider_tcb) { ++wrong_current; return false; }
		if (selector >= 0xfffffffdu) {
			const unsigned si = (unsigned)(selector - 0xfffffffdu);
			if (si == 0) ++special_minus3;
			else if (si == 1) ++special_minus2;
			else ++special_minus1;
			NsPostMakeReadyScRow &sample = special_samples[si];
			memset(&sample, 0, sizeof(sample));
			sample.generation = ++next_special_generation;
			sample.caller_pc = caller_pc; sample.expected_srr0 = caller_pc + 4u;
			sample.caller_selector = selector; sample.r3 = r3; sample.r7 = r7;
			sample.lr = lr; sample.r1 = r1; sample.current = current_tcb;
			sample.stage = NS_POST_MR_SC_CALLER;
			special_seen_mask |= (uint8_t)(1u << si);
			return true;
		}
		if (selector >= 0x86u) { ++invalid_caller_selector; return true; }
		if (unknown_depth) { ++dropped; return false; }
		if (count == NS_POST_MR_SC_CAP) {
			++active_overflow; ++evicted_incomplete; unknown_depth = 1; return false;
		}
		NsPostMakeReadyScRow &row = rows[count++];
		memset(&row, 0, sizeof(row));
		row.generation = ++next_generation;
		row.caller_pc = caller_pc;
		row.expected_srr0 = caller_pc + 4u;
		row.caller_selector = selector;
		row.r3 = r3; row.r7 = r7; row.lr = lr; row.r1 = r1;
		row.current = current_tcb; row.stage = NS_POST_MR_SC_CALLER;
		return true;
	}

	bool instruction(uint32_t pc, bool current_valid, uint32_t provider_tcb,
	                 uint32_t current_tcb, uint32_t r15, uint32_t srr0)
	{
		if (!provider_tcb) return false;
		++liveness;
		if (!current_valid) { ++read_fail; return false; }
		if (current_tcb != provider_tcb) { ++wrong_current; return false; }
		if (unknown_depth) return false;
		if (pc == 0x00f1aed0u) {
			if (!count) { ++unmatched_dispatch; unknown_depth = 1; return false; }
			NsPostMakeReadyScRow *row = &rows[count - 1u];
			if (row->stage != NS_POST_MR_SC_CALLER ||
			    row->expected_srr0 != srr0 || row->caller_selector != r15) {
				bool deeper = false;
				for (unsigned i = 0; i + 1u < count; ++i)
					if (rows[i].stage == NS_POST_MR_SC_CALLER &&
					    rows[i].expected_srr0 == srr0 &&
					    rows[i].caller_selector == r15) deeper = true;
				if (deeper) ++order_violation; else ++unmatched_dispatch;
				unknown_depth = 1; return false;
			}
			row->dispatch_selector = r15;
			row->dispatch_srr0 = srr0;
			row->selector_match = r15 == row->caller_selector ? 1u : 0u;
			row->srr0_match = 1u;
			row->stage = NS_POST_MR_SC_DISPATCH;
			return true;
		}
		if (pc == 0x00f1af04u) {
			NsPostMakeReadyScRow *row = pending();
			if (!row || row->stage != NS_POST_MR_SC_DISPATCH) {
				++unmatched_dispatch; unknown_depth = 1; return false;
			}
			row->handler_target = r15;
			if (!ns_post_mr_sc_target_admitted(r15)) {
				++target_invalid; row->failure = NS_POST_MR_SC_FAIL_TARGET;
				row->stage = NS_POST_MR_SC_FAILED; archive_top();
			} else row->stage = NS_POST_MR_SC_TARGET;
			return true;
		}
		NsPostMakeReadyScRow *row = pending();
		if (row && row->stage == NS_POST_MR_SC_TARGET && row->handler_target == pc) {
			row->actual_target = pc;
			row->stage = NS_POST_MR_SC_COMPLETE;
			archive_top();
			return true;
		}
		return false;
	}

	unsigned complete_count() const
	{
		return (unsigned)total_complete;
	}
	unsigned mismatch_count() const
	{
		unsigned n = 0; for (unsigned i = 0; i < history_count; ++i)
			if (history[i].failure == NS_POST_MR_SC_FAIL_SELECTOR ||
			    history[i].failure == NS_POST_MR_SC_FAIL_SRR0) ++n; return n;
	}
	unsigned invalid_count() const
	{
		unsigned n = 0; for (unsigned i = 0; i < history_count; ++i)
			if (history[i].failure == NS_POST_MR_SC_FAIL_TARGET ||
			    history[i].failure == NS_POST_MR_SC_FAIL_SELECTOR_RANGE) ++n;
		return n;
	}
	unsigned incomplete_count() const
	{
		unsigned n = 0; for (unsigned i = 0; i < count; ++i)
			if (rows[i].stage != NS_POST_MR_SC_COMPLETE &&
			    rows[i].stage != NS_POST_MR_SC_FAILED) ++n; return n;
	}

	uint32_t next_exact_pc() const
	{
		if (unknown_depth || !count) return 0;
		const NsPostMakeReadyScRow &row = rows[count - 1u];
		if (row.stage == NS_POST_MR_SC_CALLER) return 0x00f1aed0u;
		if (row.stage == NS_POST_MR_SC_DISPATCH) return 0x00f1af04u;
		if (row.stage == NS_POST_MR_SC_TARGET) return row.handler_target;
		return 0;
	}
};

static inline int ns_post_mr_predicate_index(uint32_t pc)
{
	for (unsigned i = 0; i < NS_POST_MR_PREDICATE_CAP; ++i)
		if (ns_post_mr_predicate_pc(i) == pc) return (int)i;
	return -1;
}

static inline uint32_t ns_post_mr_next_predicate_pc(uint32_t fetch_pc,
	                                                  uint16_t seen_mask)
{
	uint32_t next = 0;
	for (unsigned i = 0; i < NS_POST_MR_PREDICATE_CAP; ++i) {
		if (seen_mask & (uint16_t)(1u << i)) continue;
		const uint32_t pc = ns_post_mr_predicate_pc(i);
		if (pc > fetch_pc && (pc & ~0xfffu) == (fetch_pc & ~0xfffu) &&
		    (!next || pc < next)) next = pc;
	}
	return next;
}

static inline const char *ns_post_mr_predicate_class(uint64_t provider_seen,
	                                                   uint16_t seen_mask,
	                                                   bool closed,
	                                                   uint64_t close_liveness,
	                                                   bool at_exit)
{
	if (!provider_seen) return "UNMEASURED-PRE-BIND";
	if (seen_mask & NS_POST_MR_PREDICATE_DIRECT_MASK)
		return "MEASURED-DIRECT";
	if (at_exit &&
	    (seen_mask & NS_POST_MR_PREDICATE_GENERIC_MASK) ==
	        NS_POST_MR_PREDICATE_GENERIC_MASK)
		return "MEASURED-GENERIC-NO-DIRECT";
	(void)closed; (void)close_liveness;
	return "UNMEASURED-NO-WINDOW";
}

struct NsPostMrFe01Row {
	uint64_t generation, candidate_proxy_count;
	uint32_t tcb, context, fe01_pc, native_pc, return_pc;
	uint32_t source_r24, parked_r24, post_r24;
	uint64_t scheduler_generation, rac_token, dispatch_token;
	uint32_t dispatch_outgoing_tcb, dispatch_selected_tcb, dispatch_selected_context;
	uint32_t dispatch_saved_pc, dispatch_saved_msr;
	uint16_t source_word, parked_word, post_word;
	uint8_t return_mode, complete;
};

struct NsPostMrFe01WindowConfig {
	uint64_t skip;
	uint8_t take;
};

struct NsPostMrFinalSelection {
	struct Landmark { uint32_t pc, word; uint8_t stage, route, read_valid; };
	struct CommonFailure {
		uint32_t mask, pc, word, r6, kdp_current, kdp_cb;
		uint32_t expected_tcb, expected_cb;
		uint8_t stage, word_valid, kdp_current_valid, kdp_context_valid;
	};
	enum Stage { OFF, FINAL, CMP, BRANCH, SUCCESSOR, SAME_BRANCH, SAME_SUCCESSOR,
	             FULL_CB_LOAD, FULL_RETIRE, FULL_STORE, FULL_READBACK,
	             FULL_BRANCH, COMMON0, COMMON1, COMMON2, COMMON3, COMMON4,
	             RAW_RFI, ACTUAL_SUCCESSOR, COMPLETE, FAILED };
	/* A full-path attempt consumes at most 16 landmarks. Three attempts plus the
	 * cap-rejecting fourth decision fit completely in the retained 64 rows. */
	enum { DECISION_CAP = 32, PROVIDER_ATTEMPT_CAP = 3, LANDMARK_CAP = 64 };
	enum CommonFailureBit {
		COMMON_FAIL_WORD_READ = 1u << 0, COMMON_FAIL_PC = 1u << 1,
		COMMON_FAIL_WORD = 1u << 2, COMMON_FAIL_KDP_CURRENT_READ = 1u << 3,
		COMMON_FAIL_KDP_CONTEXT_READ = 1u << 4, COMMON_FAIL_CURRENT = 1u << 5,
		COMMON_FAIL_CONTEXT = 1u << 6, COMMON_FAIL_R6 = 1u << 7
	};
	Stage stage;
	uint32_t selected_tcb, selected_cb, current_tcb, r25, target, restorable_msr;
	uint32_t next_pc;
	uint64_t generation, occurrence, attempts, provider_attempts, inert_attempts, landmarks;
	uint8_t full_path, censored, overflow, next_pending;
	Landmark retained[LANDMARK_CAP];
	CommonFailure common_failure;

	NsPostMrFinalSelection() { memset(this, 0, sizeof(*this)); }
	void arm(uint64_t gen, uint64_t token = 0) { generation = gen; occurrence = token; stage = FINAL; }
	bool bind_occurrence(uint64_t gen, uint64_t token) {
		if (generation != gen || !token || (occurrence && occurrence != token)) return reject();
		occurrence = token; return true;
	}
	bool pending() const { return stage >= FINAL && stage <= ACTUAL_SUCCESSOR; }
	bool count()
	{
		if (++landmarks <= LANDMARK_CAP) return true;
		overflow = censored = 1; stage = FAILED; return false;
	}
	bool reject() { censored = 1; stage = FAILED; return false; }
	/* The same-task join must NOT require r6 == selected_cb. Measured
	 * 2026-09-02 (run 20260902-080431.27061, mask=0x80 sole bit) with every
	 * other predicate passing, then explained by disassembly: nothing between
	 * f24460 and f244cc writes r6 on the same-task path, so r6 still holds the
	 * exception prologue's [KDP-0x14] "current context" value, which is the
	 * Alternate ContextBlock (0x68fff400) during a native excursion. The full
	 * path differs by construction -- f2462c does lwz r6,0x88(r30) -- so it
	 * keeps the check here and its independent retirement proof at FULL_RETIRE.
	 * Imposing the full-path invariant on the same path censored a correct
	 * NanoKernel and hid the rest of the receipt behind a false rejection. */
	uint32_t common_failure_mask(Stage at, uint32_t pc, uint32_t word, bool word_valid,
	                             uint32_t r6, bool kdp_current_valid,
	                             bool kdp_context_valid,
	                             uint32_t kdp_current, uint32_t kdp_cb) const
	{
		uint32_t mask = 0;
		if (!word_valid) mask |= COMMON_FAIL_WORD_READ;
		if (pc != 0x00f244ccu) mask |= COMMON_FAIL_PC;
		if (word_valid && word != 0x81010edcu) mask |= COMMON_FAIL_WORD;
		if (!kdp_current_valid) mask |= COMMON_FAIL_KDP_CURRENT_READ;
		if (!kdp_context_valid) mask |= COMMON_FAIL_KDP_CONTEXT_READ;
		if (kdp_current_valid && kdp_current != selected_tcb) mask |= COMMON_FAIL_CURRENT;
		if (kdp_context_valid && kdp_cb != selected_cb) mask |= COMMON_FAIL_CONTEXT;
		if (at != SAME_SUCCESSOR && r6 != selected_cb) mask |= COMMON_FAIL_R6;
		return mask;
	}
	bool record_common_failure(uint32_t pc, uint32_t word, bool word_valid,
	                           uint32_t r6, bool kdp_current_valid,
	                           bool kdp_context_valid,
	                           uint32_t kdp_current, uint32_t kdp_cb)
	{
		const uint32_t mask = common_failure_mask(stage, pc, word, word_valid, r6,
		                                          kdp_current_valid, kdp_context_valid,
		                                          kdp_current, kdp_cb);
		if (!mask) return false;
		common_failure.mask = mask; common_failure.pc = pc; common_failure.word = word;
		common_failure.r6 = r6; common_failure.kdp_current = kdp_current;
		common_failure.kdp_cb = kdp_cb; common_failure.expected_tcb = selected_tcb;
		common_failure.expected_cb = selected_cb; common_failure.stage = (uint8_t)stage;
		common_failure.word_valid = word_valid ? 1u : 0u;
		common_failure.kdp_current_valid = kdp_current_valid ? 1u : 0u;
		common_failure.kdp_context_valid = kdp_context_valid ? 1u : 0u;
		return true;
	}
	bool observe(uint32_t pc, uint32_t word, bool read_valid,
	             uint8_t route,
	             uint32_t provider_tcb, uint32_t provider_cb,
	             bool selected_valid, uint32_t r30, uint32_t selected_cb_value,
	             uint32_t r31, uint32_t live_r25, uint32_t r6,
	             bool kdp_current_valid, bool kdp_context_valid,
	             uint32_t kdp_current, uint32_t kdp_cb,
	             uint32_t srr0, uint32_t srr1, uint32_t r10, uint32_t r11)
	{
		if (!pending()) return reject();
		/* The common-entry predicate is deliberately fail-closed. Preserve its
		 * individual inputs so a clean run can distinguish a stale carried r6
		 * from a failed raw-KDP read without adding another guest-memory access. */
		if ((stage == SAME_SUCCESSOR || stage == COMMON0) &&
		    record_common_failure(pc, word, read_valid, r6, kdp_current_valid,
		                          kdp_context_valid,
		                          kdp_current, kdp_cb))
			return reject();
		/* This is consumed by the first instruction callback after the branch.
		 * It proves the actual successor; a later visit to the expected PC cannot
		 * repair a wrong edge. */
		if (next_pending) {
			next_pending = 0;
			if (pc != next_pc) return reject();
		}
		if (stage == FINAL) {
			if (!read_valid || pc != 0x00f24460u || word != 0x7d9ef800u ||
			    !kdp_current_valid || r31 != kdp_current) return reject();
			if (++attempts > DECISION_CAP) { overflow = 1; return reject(); }
			if (r30 != provider_tcb) { ++inert_attempts; return true; }
			if (!selected_valid || selected_cb_value != provider_cb) return reject();
			if (++provider_attempts > PROVIDER_ATTEMPT_CAP) { overflow = 1; return reject(); }
		}
		if (!count()) return reject();
		Landmark &mark = retained[landmarks - 1u];
		mark.pc = pc; mark.word = word; mark.stage = (uint8_t)stage;
		mark.route = route; mark.read_valid = read_valid ? 1u : 0u;
		if (!read_valid) return reject();
		switch (stage) {
		case FINAL:
			full_path = 0; target = 0;
			selected_tcb = r30; selected_cb = selected_cb_value;
			current_tcb = r31; r25 = live_r25; stage = CMP; return true;
		case CMP:
			if (pc != 0x00f24464u || word != 0x572806f7u) return reject();
			stage = BRANCH; return true;
		case BRANCH:
			if (pc != 0x00f24468u || word != 0x408e00e0u) return reject();
			next_pc = selected_tcb != current_tcb ? 0x00f24548u : 0x00f2446cu;
			next_pending = 1;
			stage = SUCCESSOR; return true;
		case SUCCESSOR:
			if (selected_tcb != current_tcb) {
				if (pc != 0x00f24548u || word != 0x821f0064u) return reject();
				full_path = 1; stage = FULL_CB_LOAD; return true;
			}
			if (pc != 0x00f2446cu || word != 0x408200dcu) return reject();
			next_pc = (r25 & 0x10u) ? 0x00f24548u : 0x00f24470u;
			next_pending = 1;
			stage = SAME_BRANCH; return true;
		case SAME_BRANCH:
			if (r25 & 0x10u) {
				if (pc != 0x00f24548u || word != 0x821f0064u) return reject();
				full_path = 1; stage = FULL_CB_LOAD; return true;
			}
			if (pc != 0x00f24470u || word != 0x4bfff2e1u) return reject();
			stage = SAME_SUCCESSOR; return true;
		case SAME_SUCCESSOR:
			stage = COMMON1; return true;
		case FULL_CB_LOAD:
			if (pc != 0x00f2462cu || word != 0x80de0088u) return reject();
			stage = FULL_RETIRE; return true;
		case FULL_RETIRE:
			if (pc != 0x00f24630u || word != 0x8393fcc0u || r6 != selected_cb) return reject();
			stage = FULL_STORE; return true;
		case FULL_STORE:
			if (pc != 0x00f2463cu || word != 0x93d3fff8u) return reject();
			stage = FULL_READBACK; return true;
		case FULL_READBACK:
			if (pc != 0x00f24640u || word != 0x90d3ffecu || !kdp_current_valid ||
			    !kdp_context_valid ||
			    kdp_current != selected_tcb || kdp_cb != selected_cb) return reject();
			stage = FULL_BRANCH; return true;
		case FULL_BRANCH:
			if (pc != 0x00f248e8u || word != 0x4bfffbe4u) return reject();
			next_pc = 0x00f244ccu; next_pending = 1;
			stage = COMMON0; return true;
		case COMMON0:
			stage = COMMON1; return true;
		case COMMON1:
			if (pc != 0x00f244d0u || word != 0x7c3042a6u) return reject();
			stage = COMMON2; return true;
		case COMMON2:
			if (pc != 0x00f244d4u || word != 0x7d8803a6u) return reject();
			stage = COMMON3; return true;
		case COMMON3:
			/* The live relocated MacOS.elf is not the separately patched static
			 * ROM image.  This raw tail publishes r10 to SRR0 before RFI. */
			if (pc != 0x00f244d8u || word != 0x7d5a03a6u) return reject();
			target = r10; stage = COMMON4; return true;
		case COMMON4:
			/* Pre-execution SRR0 proves the preceding mtsrr0 retired.  Capture
			 * the raw mtsrr1 source, then prove both SPR publications at RFI. */
			if (pc != 0x00f244dcu || word != 0x7d7b03a6u || srr0 != target)
				return reject();
			restorable_msr = r11; stage = RAW_RFI; return true;
		case RAW_RFI:
			if (pc != 0x00f24524u || word != 0x4c000064u ||
			    srr0 != target || srr1 != restorable_msr)
				return reject();
			next_pc = target; next_pending = 1;
			stage = ACTUAL_SUCCESSOR; return true;
		case ACTUAL_SUCCESSOR:
			if (pc != target || !kdp_current_valid || !kdp_context_valid ||
			    kdp_current != selected_tcb || kdp_cb != selected_cb)
				return reject();
			if (selected_tcb != provider_tcb || selected_cb != provider_cb ||
			    (pc != 0x6806e1a0u && pc != 0x6806e1a4u && pc != 0x6806e1a8u)) {
				++inert_attempts; stage = FINAL; return true;
			}
			if ((pc == 0x6806e1a0u && word != 0x8023010cu) ||
			     (pc == 0x6806e1a4u && word != 0x807f0710u) ||
			     (pc == 0x6806e1a8u && word != 0x88c30000u))
				return reject();
			stage = COMPLETE; return true;
		default: return reject();
		}
	}
};

struct NsPostMrSchedulerEvent {
	uint32_t site, opcode, current, current_context;
	uint32_t selected, selected_context, saved_pc, saved_msr, srr0, srr1;
	uint64_t generation, rac_token, scheduler_generation, dispatch_token;
	uint8_t type, stage_before, route, read_valid, outcome;
};

static inline bool ns_post_mr_fe01_window_parse(const char *text,
	                                             NsPostMrFe01WindowConfig *out)
{
	/* A bounded decimal grammar keeps a typo from silently turning a diagnostic
	 * into an unbounded hot observer. Four retained rows are enough to compare
	 * late occurrences without pretending to be a trace database. */
	if (!text || !*text || !out) return false;
	uint64_t skip = 0, take = 0; const char *p = text;
	if (*p < '0' || *p > '9') return false;
	while (*p >= '0' && *p <= '9') {
		if (skip > 1000000000ull / 10ull) return false;
		skip = skip * 10ull + (uint64_t)(*p++ - '0');
		if (skip > 1000000000ull) return false;
	}
	if (*p++ != ':' || *p < '0' || *p > '9') return false;
	while (*p >= '0' && *p <= '9') {
		take = take * 10ull + (uint64_t)(*p++ - '0');
		if (take > 4u) return false;
	}
	if (*p || take == 0) return false;
	out->skip = skip; out->take = (uint8_t)take; return true;
}

struct NsPostMrFe01Lifecycle {
	enum Stage { IDLE, CURSOR, CURSOR_RETIRED, BRANCH, BRANCH_SUCCESSOR,
	             NATIVE_DISPATCH, NATIVE_RFI, RETURN_ENTRY,
	             RESTORE_SOURCE, RESTORE_LOADED, RESTORE_FETCHED,
	             RESTORE_BRANCH, RESTORE_TARGET, POSTRETURN, COMPLETE,
	             FAILED, SATURATED };
	enum { CAP = 16, WINDOW_CAP = 4, SCHED_CAP = 32 };
	enum { SCHED_DISPATCH = 1, SCHED_RFI = 2, SCHED_OBSERVER_FAILURE = 3 };
	enum { ROUTE_DECODE = 1, ROUTE_CANONICAL = 2, ROUTE_RAW = 3 };
	enum { OBS_OWNER = 16, OBS_INSN_WORD = 17, OBS_PARKED_WORD = 18,
	       OBS_RESTORE_SOURCE = 19, OBS_RESTORE_FETCH = 20,
	       OBS_RESTORE_WORD = 21 };
	enum { OUT_ACCEPT = 1, OUT_PRETOKEN = 2, OUT_IDENTITY = 3,
	       OUT_EXTRA_DISPATCH = 4, OUT_READ_RETRY = 5, OUT_STALE = 6 };
	Stage stage;
	uint64_t started, completed, mismatch, replay, overflow, owner_loss;
	uint64_t foreign_dispatch, stale_dispatch, foreign_rfi, stale_generation;
	uint64_t next_rac_token, next_dispatch_generation;
	NsPostMrFe01Row active, first, last;
	NsPostMrFe01Row window[WINDOW_CAP];
	NsPostMrSchedulerEvent scheduler_events[SCHED_CAP];
	uint8_t scheduler_event_count, scheduler_event_overflow;
	uint64_t pretoken_rfi, postdispatch_extra_dispatch;
	uint64_t selected_rfi_identity_mismatch, observer_read_retry;
	uint32_t observer_read_retry_site;
	uint64_t authenticated_starts, candidate_count, window_skip;
	uint64_t active_window_noise;
	uint8_t window_take, window_selected_started, window_selected_completed;
	uint8_t active_selected, capture_next, native_ever, tail_suppressed, window_censored, window_frozen;
	uint8_t config_error;
	uint32_t restore_r5, restore_saved_r24;

	NsPostMrFe01Lifecycle() { memset(this, 0, sizeof(*this)); }
	void configure_window(uint64_t skip, uint8_t take)
	{
		window_skip = skip; window_take = take; capture_next = skip == 0;
	}
	bool window_enabled() const { return window_take != 0; }
	bool window_requested() const { return window_enabled() || config_error; }
	void refuse_window() { config_error = 1; window_frozen = 1; }
	void candidate(uint32_t opcode)
	{
		/* This is an already-natural PROGRAM/KCall event. It deliberately has no
		 * register or guest-memory inputs and therefore grants no owner authority. */
		if (!window_enabled() || config_error || window_frozen || capture_next ||
		    opcode != 0x0fff0001u) return;
		++candidate_count;
		if ((window_selected_started == 0 && candidate_count >= window_skip) ||
		    (window_selected_started != 0 && window_selected_started < window_take))
			capture_next = 1;
	}
	bool should_observe_arm() const
	{
		if (config_error || window_frozen) return false;
		return !window_enabled() || capture_next;
	}
	uint64_t window_noise() const
	{
		return mismatch + replay + overflow + owner_loss + foreign_dispatch +
		       foreign_rfi + stale_dispatch + stale_generation;
	}
	const char *window_status() const
	{
		if (config_error) return "CONFIG-ERROR";
		if (!window_enabled()) return "OFF";
		if (window_selected_completed == window_take && !window_censored)
			return "COMPLETE";
		if (window_censored || stage == FAILED) return "CENSORED";
		if (active_selected && pending()) return "PENDING";
		if (window_selected_completed) return "PARTIAL";
		return "NOT-REACHED";
	}
	bool pending() const
	{
		return stage != IDLE && stage != COMPLETE && stage != FAILED && stage != SATURATED;
	}
	void fail()
	{
		stage = FAILED;
		if (active_selected) window_censored = 1;
	}
	void scheduler_record(uint8_t type, uint32_t site, uint8_t before, uint8_t route,
	                      bool read_valid, uint32_t opcode, uint32_t current,
	                      uint32_t current_context, uint32_t selected,
	                      uint32_t selected_context, uint32_t saved_pc,
	                      uint32_t saved_msr, uint32_t srr0, uint32_t srr1,
	                      uint8_t outcome)
	{
		if (!active_selected) return;
		if (scheduler_event_count == SCHED_CAP) {
			scheduler_event_overflow = 1; window_censored = 1; return;
		}
		NsPostMrSchedulerEvent &e = scheduler_events[scheduler_event_count++];
		memset(&e, 0, sizeof(e)); e.type = type; e.site = site;
		e.stage_before = before; e.route = route; e.read_valid = read_valid; e.opcode = opcode;
		e.current = current; e.current_context = current_context;
		e.selected = selected; e.selected_context = selected_context;
		e.saved_pc = saved_pc; e.saved_msr = saved_msr; e.srr0 = srr0; e.srr1 = srr1;
		e.generation = active.generation; e.rac_token = active.rac_token;
		e.scheduler_generation = active.scheduler_generation;
		e.dispatch_token = active.dispatch_token; e.outcome = outcome;
	}
	void integration_failure(uint8_t route, uint32_t site, uint8_t reason,
	                         uint32_t current = 0, bool read_valid = false)
	{
		if (!active_selected) return;
		scheduler_record(SCHED_OBSERVER_FAILURE, site, (uint8_t)stage, route, read_valid, 0,
		                 current, 0, 0, 0, 0, 0, 0, 0, reason);
		window_censored = 1;
	}
	void scheduler_read_retry(uint8_t route, uint32_t site, uint32_t current,
	                          uint32_t selected)
	{
		/* Preserve dispatch()'s original stage precedence even when integration
		 * cannot read the selected snapshot/opcode: after an accepted dispatch this
		 * was stale_dispatch regardless of validity; before it, foreign_dispatch. */
		if (stage == NATIVE_RFI) {
			++stale_dispatch;
			if (active_selected) ++postdispatch_extra_dispatch;
		} else {
			++foreign_dispatch;
		}
		if (!active_selected) return;
		++observer_read_retry; if (!observer_read_retry_site) observer_read_retry_site = site;
		scheduler_record(SCHED_DISPATCH, site, (uint8_t)stage, route, false, 0, current,
		                 0, selected, 0, 0, 0, 0, 0, OUT_READ_RETRY);
		window_censored = 1;
	}
	bool native_active() const
	{
		return stage == NATIVE_DISPATCH || stage == NATIVE_RFI || stage == RETURN_ENTRY;
	}
	bool suppress_hot_tail() const
	{
		/* Once RAC enters native code, r24 has no 68k execution authority until
		 * completion. A failed receipt is uncertainty, not permission to resume
		 * the old hot sampler. */
		return tail_suppressed || native_ever || stage == SATURATED ||
		       (active.native_pc != 0 && stage != COMPLETE);
	}
	bool owner(bool valid, uint32_t current, uint32_t tcb, uint32_t context)
	{
		if (valid && current == tcb && context == active.context) return true;
		if (pending()) { ++owner_loss; ++mismatch; fail(); }
		return false;
	}
	bool arm(uint64_t generation, uint32_t tcb, uint32_t context,
	         uint32_t bpc, uint32_t r24, uint32_t ppc_word, uint16_t source)
	{
		if (stage == SATURATED || window_frozen) return false;
		if (window_enabled() && !capture_next) return false;
		if (window_enabled() && stage == FAILED) {
			window_censored = window_frozen = 1; return false;
		}
		if (stage == COMPLETE || stage == FAILED) stage = IDLE;
		if (stage != IDLE) { ++replay; return false; }
		if (!window_enabled() && started == CAP) {
			overflow = 1; stage = SATURATED; return false;
		}
		if (bpc != 0x68069740u || ppc_word != 0xab780000u || source != 0xfe01u) {
			++mismatch; return false;
		}
		++authenticated_starts;
		/* r24 loses 68k execution authority once an authenticated FE01 arm begins.
		 * Count-only skipped rows have no safe return observation, so suppression is
		 * deliberately permanent for the remainder of this diagnostic. */
		tail_suppressed = 1;
		active_selected = window_enabled() &&
		                  window_selected_started < window_take;
		if (active_selected) {
			capture_next = 0;
			++window_selected_started; active_window_noise = window_noise();
		}
		memset(&active, 0, sizeof(active)); active.generation = generation;
		active.tcb = tcb; active.context = context; active.fe01_pc = r24;
		active.candidate_proxy_count = candidate_count;
		active.source_r24 = r24; active.source_word = source;
		++started; stage = CURSOR; return true;
	}
	bool cursor(uint32_t pc, uint32_t word)
	{
		if (stage != CURSOR) { ++replay; return false; }
		if (pc != 0x68069754u || word != 0xaf780002u) {
			++mismatch; fail(); return false;
		}
		stage = CURSOR_RETIRED; return true;
	}
	bool cursor_retired(uint32_t pc, uint32_t word, uint32_t retired_r24,
	                    uint16_t parked_word)
	{
		if (stage != CURSOR_RETIRED) { ++replay; return false; }
		if (pc != 0x68069758u || word != 0x9481fffcu ||
		    active.source_r24 > 0xfffffffdu ||
		    retired_r24 != active.source_r24 + 2u) {
			++mismatch; fail(); return false;
		}
		active.parked_r24 = retired_r24; active.parked_word = parked_word;
		stage = BRANCH; return true;
	}
	bool branch(uint32_t pc, uint32_t word)
	{
		if (stage != BRANCH) { ++replay; return false; }
		if (pc != 0x6806e19cu || word != 0x408a0729u) {
			++mismatch; fail(); return false;
		}
		stage = BRANCH_SUCCESSOR; return true;
	}
	bool branch_successor(uint32_t pc, uint32_t word)
	{
		if (stage != BRANCH_SUCCESSOR) { ++replay; return false; }
		if (pc == 0x6806e8c4u && word == 0x0fff0001u) {
			active.native_pc = pc;
			native_ever = 1;
			active.rac_token = ++next_rac_token;
			stage = NATIVE_DISPATCH; return true;
		}
		if (pc == 0x6806e1a0u && word == 0x8023010cu) {
			active.return_pc = pc; active.return_mode = 1;
			stage = RESTORE_SOURCE; return true;
		}
		++mismatch; fail(); return false;
	}
	bool legacy_census_dispatch(bool valid, uint32_t pc, uint32_t word, uint32_t outgoing,
	              uint32_t selected,
	              uint32_t context, uint32_t saved_pc, uint32_t saved_msr,
	              uint32_t current_context = 0, uint8_t route = 0)
	{
		const uint8_t before = (uint8_t)stage;
		if (stage == NATIVE_RFI) {
			++stale_dispatch; ++postdispatch_extra_dispatch;
			if (active_selected) window_censored = 1;
			scheduler_record(SCHED_DISPATCH, pc, before, route, valid, word, outgoing, current_context,
			                 selected, context, saved_pc, saved_msr, 0, 0,
			                 OUT_EXTRA_DISPATCH); return false;
		}
		if (stage != NATIVE_DISPATCH || !valid || pc != 0x00f24394u ||
		    word != 0x8b3f0018u || selected != active.tcb || context != active.context ||
		    (saved_pc != 0x6806e1a0u && saved_pc != 0x6806e1a4u &&
		     saved_pc != 0x6806e1a8u)) {
			++foreign_dispatch;
			if (active_selected) window_censored = 1;
			scheduler_record(SCHED_DISPATCH, pc, before, route, valid, word, outgoing, current_context,
			                 selected, context, saved_pc, saved_msr, 0, 0,
			                 OUT_IDENTITY); return false;
		}
		active.scheduler_generation = ++next_dispatch_generation;
		active.dispatch_token = active.rac_token;
		active.dispatch_outgoing_tcb = outgoing;
		active.dispatch_selected_tcb = selected;
		active.dispatch_selected_context = context;
		active.dispatch_saved_pc = saved_pc; active.dispatch_saved_msr = saved_msr;
		stage = NATIVE_RFI;
		scheduler_record(SCHED_DISPATCH, pc, before, route, valid, word, outgoing, current_context,
		                 selected, context, saved_pc, saved_msr, 0, 0, OUT_ACCEPT);
		return true;
	}
	bool legacy_census_rfi(bool valid, uint32_t current, uint32_t context,
	         uint32_t srr0, uint32_t srr1, uint8_t route = 0)
	{
		const uint8_t before = (uint8_t)stage;
		if (stage != NATIVE_RFI || !valid ||
		    current != active.dispatch_selected_tcb ||
		    context != active.dispatch_selected_context) {
			++foreign_rfi;
			if (stage == NATIVE_DISPATCH) ++pretoken_rfi;
			else ++selected_rfi_identity_mismatch;
			if (active_selected) window_censored = 1;
			scheduler_record(SCHED_RFI, 0x00f24524u, before, route, valid, 0, current,
			                 context, 0, 0, 0, 0, srr0, srr1,
			                 stage == NATIVE_DISPATCH ? OUT_PRETOKEN : OUT_IDENTITY);
			return false;
		}
		if (!active.scheduler_generation || !active.dispatch_token ||
		    active.dispatch_token != active.rac_token) {
			++stale_generation;
			if (active_selected) window_censored = 1;
			scheduler_record(SCHED_RFI, 0x00f24524u, before, route, valid, 0, current,
			                 context, 0, 0, 0, 0, srr0, srr1, OUT_STALE);
			return false;
		}
		if (srr0 != active.dispatch_saved_pc || srr1 != active.dispatch_saved_msr) {
			++foreign_rfi; ++selected_rfi_identity_mismatch;
			if (active_selected) window_censored = 1;
			scheduler_record(SCHED_RFI, 0x00f24524u, before, route, valid, 0, current,
			                 context, 0, 0, 0, 0, srr0, srr1, OUT_IDENTITY);
			return false;
		}
		active.return_pc = srr0; stage = RETURN_ENTRY;
		scheduler_record(SCHED_RFI, 0x00f24524u, before, route, valid, 0, current,
		                 context, 0, 0, 0, 0, srr0, srr1, OUT_ACCEPT);
		return true;
	}
	bool returned(uint32_t current, uint32_t pc, uint32_t word, uint8_t mode)
	{
		if (stage != RETURN_ENTRY) { ++replay; return false; }
		if (current != active.tcb || pc != active.return_pc || mode == 0) {
			++mismatch; fail(); return false;
		}
		const uint32_t expected = pc == 0x6806e1a0u ? 0x8023010cu :
		                          pc == 0x6806e1a4u ? 0x807f0710u : 0x88c30000u;
		if (word != expected) { ++mismatch; fail(); return false; }
		active.return_mode = mode; stage = RESTORE_SOURCE; return true;
	}
	bool selection_returned(uint64_t generation, uint64_t occurrence, uint32_t current,
	                        uint32_t context, uint32_t pc, uint32_t word,
	                        uint8_t mode)
	{
		/* Final-selection owns the transition that the retired f24524 RFI
		 * approximation used to provide. Consume it once, with the same selected
		 * FE generation and Blue owner, before authenticating the return entry. */
		if ((stage != NATIVE_DISPATCH && stage != NATIVE_RFI) ||
		    generation != active.generation || occurrence != active.rac_token ||
		    current != active.tcb ||
		    context != active.context || active.return_pc) {
			++mismatch; fail(); return false;
		}
		active.return_pc = pc; stage = RETURN_ENTRY;
		return returned(current, pc, word, mode);
	}
	bool source(uint32_t current, uint32_t r5, uint32_t saved)
	{
		if (stage != RESTORE_SOURCE || current != active.tcb || !r5) {
			++mismatch; fail(); return false;
		}
		restore_r5 = r5; restore_saved_r24 = saved; stage = RESTORE_LOADED; return true;
	}
	bool loaded(uint32_t current, uint32_t r24)
	{
		if (stage != RESTORE_LOADED || current != active.tcb || r24 != restore_saved_r24) {
			++mismatch; fail(); return false;
		}
		stage = RESTORE_FETCHED; return true;
	}
	bool fetched(uint32_t current, uint16_t word)
	{
		if (stage != RESTORE_FETCHED || current != active.tcb) {
			++mismatch; fail(); return false;
		}
		active.post_word = word; stage = RESTORE_BRANCH; return true;
	}
	bool branched(uint32_t current)
	{
		if (stage != RESTORE_BRANCH || current != active.tcb) {
			++mismatch; fail(); return false;
		}
		stage = RESTORE_TARGET; return true;
	}
	bool restore_target(uint32_t current, uint32_t pc)
	{
		if (stage != RESTORE_TARGET || current != active.tcb || pc != 0x6806cdd8u) {
			++mismatch; fail(); return false;
		}
		stage = POSTRETURN; return true;
	}
	bool postfetch(uint32_t current, uint32_t r24, uint16_t word)
	{
		if (stage != POSTRETURN || current != active.tcb) return false;
		active.post_r24 = r24; active.post_word = word; active.complete = 1;
		if (!completed) first = active; last = active; ++completed;
		if (active_selected) {
			if (window_noise() != active_window_noise) window_censored = 1;
			if (window_selected_completed < WINDOW_CAP)
				window[window_selected_completed] = active;
			++window_selected_completed;
		}
		stage = COMPLETE;
		if (window_enabled() && window_selected_completed == window_take)
			window_frozen = 1;
		active_selected = 0;
		return true;
	}
};

struct NsPostMakeReadyJoin {
	enum { NS_POST_MR_TAIL_CAP = 64 };
	enum RestoreMode {
		NS_POST_MR_RESTORE_NONE = 0,
		NS_POST_MR_RESTORE_FULL_CONTEXT = 1,
		NS_POST_MR_RESTORE_POST_R1 = 2,
		NS_POST_MR_RESTORE_POST_R3 = 3
	};
	struct Next68kReceipt {
		uint64_t generation;
		uint32_t tcb, context, bpc, r24, a7;
		uint16_t opcode, selector;
		uint8_t valid, aline;
	};
	struct TailRow {
		uint64_t generation, repeats;
		uint32_t current, bpc, r24;
		uint16_t opcode, selector;
		uint8_t aline;
	};
	NsPostMakeReadyStage stage;
	NsPostMakeReadySnapshot provider, unready_before, unready_after;
	NsPostMakeReadySnapshot ready_before, ready_after, dispatch, rfi_snapshot;
	uint32_t unready_caller_pc, ready_caller_pc, ready_producer_tcb, dispatch_pc;
	uint32_t rfi_pc, rfi_srr0, rfi_srr1;
	uint32_t resume_pc, consumer_pc, consumer_r24;
	uint16_t trap_word, trap_selector;
	uint64_t scope_live, provider_seen, make_unready_seen, unready_returns;
	uint64_t make_ready_seen, ready_returns, dispatch_seen, rfis, resumes, consumers;
	uint64_t scope_misses, snapshot_misses, nonmatches, drops;
	uint64_t generation;
	uint32_t restore_r5, restore_saved_r24, restore_loaded_r24;
	uint32_t restore_entry_pc, restore_entry_opcode;
	uint16_t restore_opcode;
	uint8_t restore_stage, restore_mode, restore_read_fail, restore_mismatch;
	Next68kReceipt next68k;
	TailRow tail[NS_POST_MR_TAIL_CAP];
	uint64_t tail_seen, tail_wraps, tail_drops, switch_outs, switch_ins;
	uint8_t owner_away;
	NsPostMrFinalSelection selection;
	NsPostMrFe01Lifecycle fe01;
	NsPostMakeReadyPredicateRow predicate[NS_POST_MR_PREDICATE_CAP];
	uint16_t predicate_seen_mask;
	uint8_t predicate_closed;
	uint64_t predicate_liveness, predicate_wrong_current;
	uint64_t predicate_read_fail, predicate_identity_mismatch, predicate_drops;
	uint64_t predicate_close_liveness;
	NsPostMakeReadyScCensus sc_census;
	NsPostMakeReadySchedulePoll schedule_poll;

	NsPostMakeReadyJoin() { memset(this, 0, sizeof(*this)); }
	bool general_receipt_open() const { return !next68k.valid; }

	bool oracle_direct() const
	{
		/* PPC `bl` publishes LR=callsite+4.  The QEMU direct handler calls
		 * MakeUnready at f1b5ec and MakeReady at f1b5f8, hence these retained
		 * return PCs.  Other producers remain useful divergence census rows. */
		return unready_caller_pc == 0x00f1b5f0u &&
		       ready_caller_pc == 0x00f1b5fcu &&
		       ready_producer_tcb == provider.tcb;
	}

	bool bind_provider(bool scope, const NsPostMakeReadySnapshot &s)
	{
		if (!scope || !s.tcb || !s.context) { ++nonmatches; return false; }
		++scope_live; ++provider_seen;
		/* Bind before the task suspends.  A later scheduler occurrence cannot
		 * replace the provider identity and manufacture a cross-task wake join. */
		if (stage != NS_POST_MR_IDLE) { ++drops; return false; }
		provider = s; stage = NS_POST_MR_AWAIT_UNREADY;
		++generation;
		return true;
	}

	bool predicate_record(uint32_t pc, bool current_valid, uint32_t current_tcb,
	                      uint32_t r3, uint32_t r7, uint32_t r31,
	                      uint32_t priority, bool priority_valid,
	                      uint32_t cb_cc, bool cb_cc_valid)
	{
		const int index = ns_post_mr_predicate_index(pc);
		if (index < 0 || provider_seen == 0 || predicate_closed) return false;
		++predicate_liveness;
		if (!current_valid) {
			/* A failed KDP/current read is missing authority, not evidence that a
			 * different task owned this instruction. */
			++predicate_read_fail; return false;
		}
		if (current_tcb != provider.tcb) {
			++predicate_wrong_current; return false;
		}
		const uint16_t bit = (uint16_t)(1u << (unsigned)index);
		if (predicate_seen_mask & bit) {
			++predicate_drops; return false;
		}
		/* The direct path reaches f1b5f8 only after its f1b5ec MakeUnready
		 * returns.  Keep this side ledger independent of the conservation
		 * stage; provider/current ownership, not a use-time selector, admits it. */
		NsPostMakeReadyPredicateRow &row = predicate[index];
		row.pc = pc; row.r3 = r3; row.r7 = r7; row.r31 = r31;
		row.current = current_tcb; row.priority = priority;
		row.cb_cc = cb_cc; row.priority_valid = priority_valid ? 1u : 0u;
		row.cb_cc_valid = cb_cc_valid ? 1u : 0u;
		if (r31 != provider.tcb) ++predicate_identity_mismatch;
		if (!priority_valid || !cb_cc_valid) ++predicate_read_fail;
		predicate_seen_mask |= bit;
		if (pc == 0x00f1b5f8u) {
			/* QEMU can suspend the provider many times before this direct requeue.
			 * Only its owned final callsite closes the side-ledger window. */
			predicate_closed = 1u;
			++predicate_close_liveness;
		}
		return true;
	}

	bool predicate_active() const
	{
		return provider_seen != 0 && !predicate_closed &&
		       predicate_seen_mask != (uint16_t)((1u << NS_POST_MR_PREDICATE_CAP) - 1u);
	}

	bool unready(uint32_t current_tcb, const NsPostMakeReadySnapshot &s,
	             uint32_t caller)
	{
		++make_unready_seen;
		if (stage != NS_POST_MR_AWAIT_UNREADY || !caller ||
		    current_tcb != provider.tcb || s.tcb != provider.tcb ||
		    s.context != provider.context) {
			++nonmatches; return false;
		}
		unready_before = s; unready_caller_pc = caller;
		/* Generic suspension is alternate-path liveness, not an ownership end:
		 * the oracle later directly requeues this same provider transaction. */
		stage = NS_POST_MR_AWAIT_UNREADY_RETURN; return true;
	}

	bool unready_returned(uint32_t pc, const NsPostMakeReadySnapshot &s)
	{
		if (stage != NS_POST_MR_AWAIT_UNREADY_RETURN ||
		    pc != unready_caller_pc || s.tcb != provider.tcb ||
		    s.context != provider.context) {
			++nonmatches; return false;
		}
		unready_after = s; ++unready_returns;
		stage = NS_POST_MR_AWAIT_READY; return true;
	}

	bool ready(uint32_t current_tcb, const NsPostMakeReadySnapshot &s,
	           uint32_t caller)
	{
		++make_ready_seen;
		if (stage != NS_POST_MR_AWAIT_READY || !caller ||
		    s.tcb != provider.tcb ||
		    s.context != provider.context) {
			++nonmatches; return false;
		}
		/* Retain the producer without requiring a particular task or callsite.
		 * The oracle supplies the direct positive-control shape; a different
		 * producer remains useful divergence evidence, never a direct match. */
		ready_before = s; ready_caller_pc = caller; ready_producer_tcb = current_tcb;
		stage = NS_POST_MR_AWAIT_READY_RETURN; return true;
	}

	bool ready_returned(uint32_t pc, const NsPostMakeReadySnapshot &s)
	{
		if (stage != NS_POST_MR_AWAIT_READY_RETURN || pc != ready_caller_pc ||
		    s.tcb != provider.tcb || s.context != provider.context) {
			++nonmatches; return false;
		}
		ready_after = s; ++ready_returns;
		selection.arm(generation);
		stage = NS_POST_MR_AWAIT_DISPATCH; return true;
	}

	bool legacy_census_dispatched(uint32_t pc, const NsPostMakeReadySnapshot &s)
	{
		if (stage != NS_POST_MR_AWAIT_DISPATCH || pc != 0x00f24394u ||
		    s.tcb != provider.tcb || s.context != provider.context) {
			++nonmatches; return false;
		}
		dispatch = s; dispatch_pc = pc; ++dispatch_seen;
		stage = NS_POST_MR_AWAIT_RFI; return true;
	}

	bool legacy_census_rfi(uint32_t pc, uint32_t current_tcb,
	         const NsPostMakeReadySnapshot &s, uint32_t srr0, uint32_t srr1)
	{
		if (stage != NS_POST_MR_AWAIT_RFI || pc != 0x00f24524u ||
		    current_tcb != provider.tcb || s.tcb != provider.tcb ||
		    s.context != provider.context || !srr0 || (srr0 & 3u) != 0) {
			++nonmatches; return false;
		}
		rfi_snapshot = s; rfi_pc = pc; rfi_srr0 = srr0; rfi_srr1 = srr1; ++rfis;
		stage = NS_POST_MR_AWAIT_RESUME; return true;
	}

	bool legacy_census_resumed(uint32_t pc, uint32_t current_tcb)
	{
		if (stage != NS_POST_MR_AWAIT_RESUME || pc != rfi_srr0 ||
		    current_tcb != provider.tcb) {
			++nonmatches; stage = NS_POST_MR_FAILED; return false;
		}
		resume_pc = pc; ++resumes; stage = NS_POST_MR_AWAIT_CONSUMER;
		return true;
	}

	bool restore_arm(uint32_t current_tcb, uint32_t pc, uint32_t opcode)
	{
		if (stage != NS_POST_MR_AWAIT_CONSUMER || current_tcb != provider.tcb ||
		    pc != resume_pc || restore_mode != NS_POST_MR_RESTORE_NONE ||
		    restore_stage != 0) {
			++nonmatches; return false;
		}
		RestoreMode mode = NS_POST_MR_RESTORE_NONE;
		switch (pc) {
		case 0x6806e1a0u:
			if (opcode == 0x8023010cu) mode = NS_POST_MR_RESTORE_FULL_CONTEXT;
			break;
		case 0x6806e1a4u:
			if (opcode == 0x807f0710u) mode = NS_POST_MR_RESTORE_POST_R1;
			break;
		case 0x6806e1a8u:
			if (opcode == 0x88c30000u) mode = NS_POST_MR_RESTORE_POST_R3;
			break;
		default: break;
		}
		if (mode == NS_POST_MR_RESTORE_NONE) { ++restore_mismatch; return false; }
		restore_entry_pc = pc; restore_entry_opcode = opcode;
		restore_mode = (uint8_t)mode; restore_stage = 1; return true;
	}

	bool restore_bind(uint32_t current_tcb, uint32_t r5, uint32_t saved_r24)
	{
		if (stage != NS_POST_MR_AWAIT_CONSUMER || restore_stage != 1 ||
		    restore_mode == NS_POST_MR_RESTORE_NONE ||
		    current_tcb != provider.tcb || !r5) {
			++nonmatches; return false;
		}
		restore_r5 = r5; restore_saved_r24 = saved_r24; restore_stage = 6; return true;
	}

	bool restore_loaded(uint32_t current_tcb, uint32_t r24)
	{
		if (restore_stage != 6 || current_tcb != provider.tcb) {
			++nonmatches; return false;
		}
		restore_loaded_r24 = r24;
		if (r24 != restore_saved_r24) { restore_mismatch = 1; return false; }
		restore_stage = 2; return true;
	}

	bool restore_fetched(uint32_t current_tcb, uint16_t opcode)
	{
		if (restore_stage != 2 || current_tcb != provider.tcb) {
			++nonmatches; return false;
		}
		restore_opcode = opcode; restore_stage = 3; return true;
	}

	bool restore_branched(uint32_t current_tcb)
	{
		if (restore_stage != 3 || current_tcb != provider.tcb) {
			++nonmatches; return false;
		}
		restore_stage = 4; return true;
	}

	bool restore_target(uint32_t current_tcb)
	{
		if (restore_stage != 4 || current_tcb != provider.tcb) {
			++nonmatches; return false;
		}
		restore_stage = 5; return true;
	}

	bool boundary(bool current_valid, uint32_t current_tcb, uint32_t bpc,
	              uint32_t r24, uint32_t a7, uint16_t opcode)
	{
		if (stage != NS_POST_MR_AWAIT_CONSUMER || restore_stage != 5) return false;
		if (!current_valid) { ++tail_drops; return false; }
		if (current_tcb != provider.tcb) {
			++scope_misses;
			if (!owner_away) { owner_away = 1; ++switch_outs; }
			return false;
		}
		if (owner_away) { owner_away = 0; ++switch_ins; }
		const bool aline = (opcode & 0xf000u) == 0xa000u;
		const uint16_t selector = aline ? (uint16_t)(opcode & 0x0fffu) : 0;
		if (!next68k.valid) {
			next68k.generation = generation; next68k.tcb = provider.tcb;
			next68k.context = provider.context; next68k.bpc = bpc;
			next68k.r24 = r24; next68k.a7 = a7; next68k.opcode = opcode;
			next68k.selector = selector; next68k.aline = aline ? 1u : 0u;
			next68k.valid = 1;
		}
		if (tail_seen) {
			TailRow &last = tail[(tail_seen - 1u) % NS_POST_MR_TAIL_CAP];
			if (last.bpc == bpc && last.r24 == r24 && last.opcode == opcode) {
				++last.repeats; return true;
			}
		}
		TailRow &row = tail[tail_seen % NS_POST_MR_TAIL_CAP];
		if (tail_seen >= NS_POST_MR_TAIL_CAP) ++tail_wraps;
		memset(&row, 0, sizeof(row)); row.generation = generation;
		row.current = current_tcb; row.bpc = bpc; row.r24 = r24;
		row.opcode = opcode; row.selector = selector; row.aline = aline ? 1u : 0u;
		row.repeats = 1; ++tail_seen; return true;
	}

	bool consumed(uint32_t current_tcb, uint32_t ppc_pc, uint32_t r24,
	              uint16_t opcode, uint16_t selector)
	{
		if (stage != NS_POST_MR_AWAIT_CONSUMER || current_tcb != provider.tcb) {
			++nonmatches; return false;
		}
		consumer_pc = ppc_pc; consumer_r24 = r24;
		trap_word = opcode; trap_selector = selector; ++consumers;
		if (!predicate_closed) {
			predicate_closed = 1u;
			++predicate_close_liveness;
		}
		stage = NS_POST_MR_COMPLETE; return true;
	}
};

static inline const char *ns_post_mr_restore_mode_label(uint8_t mode)
{
	switch ((NsPostMakeReadyJoin::RestoreMode)mode) {
	case NsPostMakeReadyJoin::NS_POST_MR_RESTORE_FULL_CONTEXT: return "full-context";
	case NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R1: return "post-r1";
	case NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R3: return "post-r3";
	default: return "none";
	}
}

static inline bool ns_post_mr_read_span_admissible(uint32_t address,
	                                                uint32_t width)
{
	if ((width != 1u && width != 2u && width != 4u) ||
	    address > 0xffffffffu - (width - 1u))
		return false;
	/* The runtime reader deliberately refuses cross-page values. Proving two
	 * independent translations and stitching bytes would create a second MMU
	 * transaction model inside a diagnostic observer. */
	return (address & 0xfffu) <= 0x1000u - width;
}

static inline bool ns_post_mr_physical_span_admissible(uint32_t first_pa,
	                                                    uint32_t width)
{
	/* Keep the physical proof explicit: an effective span can be in-page while
	 * its translated endpoint wraps or crosses a non-contiguous physical page. */
	return ns_post_mr_read_span_admissible(first_pa, width);
}

#endif
