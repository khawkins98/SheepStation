#ifndef NS_C5_INNER_JSR_LATCH_H
#define NS_C5_INNER_JSR_LATCH_H

#include <stdint.h>

/* Inner provider-jsr entry/return latch (epic #1151, S2).
 *
 * The OUTER C5 payload frame is proven to ENTER-NEVER-RETURN (it reaches the
 * payload-return `+0x2242` but never the caller continuation `+0x1fc0`).  The
 * INNER provider call inside that payload is, so far, only *fetch*-proven: the
 * landmark census sees the DR fetch pointer reach the `jsr (a0)` word at
 * body-relative `+0x76ec`, but a fetch is not an execution.  This latch decides
 * whether that inner `jsr (a0)` actually RETIRED (pushed a stack frame and
 * transferred control) and whether it RETURNED to its saved continuation.
 *
 * 68k `jsr (a0)` semantics, both arms:
 *   - Non-NIL: `jsr` at body+0x76ec, saved return = body+0x76ee.
 *   - NIL:     `jsr` at body+0x76fc, saved return = body+0x76fe.
 *   a0 = [a2+0x4c], sole stack arg = [a4+0x12a].  a0 is a dynamic pointer, so it
 *   is NOT an identity — the latch never keys on the target address.
 *
 * ENTRY authentication (fetch != execution): after the jsr instruction FETCH is
 * observed (pre-push SP captured as pre_sp), the call has retired only once a
 * later DR callback shows SP == pre_sp-4 AND the 32-bit word at [SP] == the
 * saved return (body+return_offset).  That SP-4 + pushed-return pair is the sole
 * proof the jsr executed; it is the target's first-instruction frame, whatever
 * a0 is.  A callback with any other SP/[SP] is inert noise, never a false entry.
 *
 * RETURN detection: after entry, execution reaching the exact saved continuation
 * (body+return_offset) is the return.  frame_balanced records whether SP came
 * back to pre_sp there (rts popped its 4 bytes); it is reported, not required,
 * so an unexpected stack adjustment reports REACHED-with-detail rather than a
 * false PENDING.
 *
 * The struct is pure logic: it discovers no address and reads no guest memory.
 * The owner supplies one frozen generation + owner-authenticated body cell
 * (handle/hash) and, per callback, the already-fetched SP and [SP] word.  Every
 * guest read happens in the caller via the LAW-1 be16 fetch primitive.
 */

enum NsC5InnerJsrArm {
	NS_C5_INNER_ARM_NONE = 0,
	NS_C5_INNER_ARM_NONNIL,
	NS_C5_INNER_ARM_NIL
};

enum NsC5InnerJsrStage {
	NS_C5_INNER_IDLE = 0,
	NS_C5_INNER_ARMED,       /* body cell owned; awaiting the jsr fetch */
	NS_C5_INNER_PRE_ENTRY,   /* jsr fetch seen; pre_sp captured; awaiting retired frame */
	NS_C5_INNER_ENTERED,     /* SP-4 + pushed-return authenticated */
	NS_C5_INNER_RETURNED,    /* reached the saved continuation */
	NS_C5_INNER_REFUSED = 9
};

static inline uint32_t NsC5InnerJsrJsrOffset(NsC5InnerJsrArm arm)
{
	return arm == NS_C5_INNER_ARM_NONNIL ? 0x76ecu :
	       arm == NS_C5_INNER_ARM_NIL    ? 0x76fcu : 0u;
}

static inline uint32_t NsC5InnerJsrReturnOffset(NsC5InnerJsrArm arm)
{
	return arm == NS_C5_INNER_ARM_NONNIL ? 0x76eeu :
	       arm == NS_C5_INNER_ARM_NIL    ? 0x76feu : 0u;
}

/* Classify a body-relative offset as one of the two authenticated jsr sites. */
static inline NsC5InnerJsrArm NsC5InnerJsrArmForJsrOffset(uint32_t offset)
{
	if (offset == 0x76ecu) return NS_C5_INNER_ARM_NONNIL;
	if (offset == 0x76fcu) return NS_C5_INNER_ARM_NIL;
	return NS_C5_INNER_ARM_NONE;
}

static inline const char *NsC5InnerJsrArmName(NsC5InnerJsrArm arm)
{
	switch (arm) {
	case NS_C5_INNER_ARM_NONNIL: return "NON-NIL";
	case NS_C5_INNER_ARM_NIL:    return "NIL";
	default:                     return "NONE";
	}
}

static inline const char *NsC5InnerJsrStageName(NsC5InnerJsrStage stage)
{
	switch (stage) {
	case NS_C5_INNER_IDLE:      return "IDLE";
	case NS_C5_INNER_ARMED:     return "ARMED";
	case NS_C5_INNER_PRE_ENTRY: return "PRE-ENTRY";
	case NS_C5_INNER_ENTERED:   return "ENTERED";
	case NS_C5_INNER_RETURNED:  return "RETURNED";
	case NS_C5_INNER_REFUSED:   return "REFUSED";
	}
	return "INVALID";
}

struct NsC5InnerJsrLatch {
	NsC5InnerJsrStage stage;
	NsC5InnerJsrArm arm_kind;
	uint64_t generation;
	uint32_t handle, body, body_hash;   /* owner-authenticated cell identity */
	uint32_t jsr_offset, return_offset; /* selected when the arm is chosen */
	uint32_t pre_sp;                    /* SP at the jsr fetch (pre-push) */
	bool pre_sp_valid;
	uint32_t authed_sp;                 /* == pre_sp-4 when ENTERED */
	uint32_t authed_return;             /* [authed_sp] == body+return_offset */
	uint32_t return_sp;                 /* SP at the saved continuation */
	bool frame_balanced;                /* return_sp == pre_sp (rts popped 4) */
	uint64_t jsr_fetches, entry_checks, rejects;
	uint64_t return_site_hits;          /* pc==+return_offset reached, UNGATED by
	                                     * entry auth: a DR latch is blind to a
	                                     * native provider entry, so this counts
	                                     * whether the payload reaches the return
	                                     * continuation at all (>0 => the provider
	                                     * returned, e.g. a retry loop). */

	NsC5InnerJsrLatch() { reset(); }
	void reset() {
		stage = NS_C5_INNER_IDLE; arm_kind = NS_C5_INNER_ARM_NONE;
		generation = 0; handle = body = body_hash = 0;
		jsr_offset = return_offset = 0;
		pre_sp = 0; pre_sp_valid = false;
		authed_sp = authed_return = return_sp = 0; frame_balanced = false;
		jsr_fetches = entry_checks = rejects = 0;
		return_site_hits = 0;
	}
	/* Ungated return-site tally: call on every owned callback once an arm is
	 * chosen; increments when pc == saved_return(), independent of entry auth. */
	void note_pc(uint32_t pc) {
		if (arm_kind != NS_C5_INNER_ARM_NONE && return_offset &&
		    pc == saved_return())
			++return_site_hits;
	}
	bool refuse() { ++rejects; stage = NS_C5_INNER_REFUSED; return false; }

	/* Own one frozen generation + authenticated body cell.  The arm is not yet
	 * chosen; the first authenticated jsr fetch selects it. */
	bool arm(uint64_t g, uint32_t h, uint32_t b, uint32_t hash) {
		if (stage != NS_C5_INNER_IDLE || !g || !h || !b) return refuse();
		generation = g; handle = h; body = b; body_hash = hash;
		stage = NS_C5_INNER_ARMED; return true;
	}
	bool owner(uint64_t g, uint32_t h, uint32_t b, uint32_t hash) const {
		return stage != NS_C5_INNER_IDLE && stage != NS_C5_INNER_REFUSED &&
		       g == generation && h == handle && b == body && hash == body_hash;
	}
	uint32_t saved_return() const { return body + return_offset; }
	bool awaiting_entry() const { return stage == NS_C5_INNER_PRE_ENTRY; }
	bool entered() const {
		return stage == NS_C5_INNER_ENTERED || stage == NS_C5_INNER_RETURNED;
	}
	bool returned() const { return stage == NS_C5_INNER_RETURNED; }

	/* The jsr instruction was fetched (pre-push).  arm chosen from the offset;
	 * pre_sp captured/refreshed.  Repeated fetches before retirement are benign
	 * (same SP).  Once ENTERED, a re-fetch is ignored (the call already retired). */
	bool jsr_fetch(uint64_t g, NsC5InnerJsrArm arm, uint32_t sp) {
		if (g != generation || arm == NS_C5_INNER_ARM_NONE) return false;
		if (stage == NS_C5_INNER_ARMED) {
			arm_kind = arm;
			jsr_offset = NsC5InnerJsrJsrOffset(arm);
			return_offset = NsC5InnerJsrReturnOffset(arm);
			pre_sp = sp; pre_sp_valid = true;
			stage = NS_C5_INNER_PRE_ENTRY;
			++jsr_fetches; return true;
		}
		if (stage == NS_C5_INNER_PRE_ENTRY) {
			if (arm != arm_kind) return false; /* arm must not switch mid-call */
			pre_sp = sp; ++jsr_fetches; return true;
		}
		return false;
	}

	/* Candidate retired-call frame.  Authenticate ENTRY only on the SP-4 +
	 * pushed-return pair; any other frame is inert (returns false, no refuse). */
	bool entry_frame(uint64_t g, uint32_t sp, uint32_t sp_mem) {
		if (stage != NS_C5_INNER_PRE_ENTRY || g != generation || !pre_sp_valid)
			return false;
		++entry_checks;
		if (sp != (uint32_t)(pre_sp - 4u)) return false;
		if (sp_mem != saved_return()) return false;
		authed_sp = sp; authed_return = sp_mem;
		stage = NS_C5_INNER_ENTERED; return true;
	}

	/* Execution reached the exact saved continuation. */
	bool return_reached(uint64_t g, uint32_t sp) {
		if (stage == NS_C5_INNER_RETURNED && g == generation && sp == return_sp)
			return false; /* dedup */
		if (stage != NS_C5_INNER_ENTERED || g != generation) return false;
		return_sp = sp; frame_balanced = (sp == pre_sp);
		stage = NS_C5_INNER_RETURNED; return true;
	}

	const char *entry_verdict() const {
		return stage == NS_C5_INNER_REFUSED ? "REFUSED" :
		       entered() ? "AUTHENTICATED" : "PENDING";
	}
	const char *return_verdict() const {
		return stage == NS_C5_INNER_REFUSED ? "REFUSED" :
		       returned() ? "REACHED" : "PENDING";
	}
};

#endif
