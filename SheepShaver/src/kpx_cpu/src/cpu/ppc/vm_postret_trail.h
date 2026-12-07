/*
 *  CLAIM-REF: 1300-WALK-FINISHES-WHERE-THE-ORACLE-TURNS-AROUND status=PARTLY_WITHDRAWN
 *  vm_postret_trail.h -- #1300: what the guest DOES with a `$FE06` answer.
 *  Pure state: no I/O, no allocation, no emulator dependency, so the same
 *  accounting is unit-testable off-target.  Third companion to
 *  vm_walk_segments.h (the ARGUMENTS) and vm_return_values.h (the ANSWER).
 *
 *  WHY THIS EXISTS
 *  ---------------
 *  #1372 closed the answer question and closed a line with it.  `VMIsResident`
 *  answers a boolean; our arm answers `0` (not resident) for the last 34,742
 *  calls of the boot; and the oracle -- which DOES turn around and issue
 *  `VMMarkResident` -- also receives `0`. The oracle trail subsequently
 *  disproved the claimed shared caller: its final survey page and first new
 *  page query belong to different callers, although the a0-only walk census
 *  combines them into one contiguous segment. The observed zero answers stand;
 *  "same structural call" and "answer excluded as the difference" exceeded
 *  that observation boundary. Compare callers and code bytes before drawing
 *  a cross-engine conclusion from a page-number endpoint.
 *
 *  Every instrument in this campaign stops at the bridge.  This one steps over
 *  it: it records the 68k PC the bridge returns INTO, and the 68k trajectory the
 *  guest then executes.
 *
 *  THE DIFFERENTIAL IS INSIDE ONE ENGINE, WHICH IS WHY IT NEEDS NO ORACLE CLOCK
 *  --------------------------------------------------------------------------
 *  #1368 measured `ENDS 0000fffc:3` for selector 3: the call `(sel 3,
 *  a0=0x0000fffc)` happens exactly three times a boot, ending walk runs 1, 3
 *  and 4, and #1372 measured that all three sit inside `ans=0` segments.  After
 *  occurrence 1 the guest goes on to run the eviction pass.  After occurrence 2
 *  it goes on to run the final re-survey.  After occurrence 3 it never issues
 *  another `$FE06` call for the remaining ~128 s of the boot.
 *
 *  Same selector, same argument, same answer, three times.  Twice the guest
 *  continues; once it stops.  Whatever decides that is downstream of the
 *  return, and a trail retained per occurrence exhibits it with a perfect
 *  internal control -- no cross-engine anchor, no shared clock, no
 *  cross-engine arithmetic of the kind this branch forbids.
 *
 *  WHERE THE CALLER IS, AND WHY IT IS A HYPOTHESIS HERE AND NOT A FACT
 *  ------------------------------------------------------------------
 *  The census already records `r24` at the bridge and it is CONSTANT per
 *  selector (`sel 3 = 002d51b4`, `sel 8 = 002d51ee`, `sel 10 = 002d5214`, all
 *  inside 0x110 bytes).  That is the `$FE06 ; rts` selector STUB table, not the
 *  caller: every call to `VMIsResident` in the boot enters through one stub, so
 *  `r24` cannot distinguish call sites and cannot show where control goes next.
 *  The caller's return address is the longword the stub's `rts` will pop, i.e.
 *  `[A7]`, and `SheepShaver/docs/DIAGNOSTICS.md` states the DR 68k register map
 *  as `r1 = A7`, `r24 = 68k PC`.
 *
 *  That is a DOC claim, and this campaign has already been burned twice by a
 *  register named in prose (#1340's brief put the selector in `r3` when it was
 *  in `r8`).  So `r1 = A7` is treated as a hypothesis and CHECKED IN BAND, by
 *  prediction rather than assertion: the value read at `[r1]` on arrival is
 *  compared against the first 68k PC observed OUTSIDE THE STUB after the bridge
 *  returns.  If the map holds, the `rts` lands exactly there and
 *  `rts_match == rts_checked`.  If it does not, `rts_mismatch` is non-zero and
 *  every caller and trail in the run must be read as SUSPECTED.  The control
 *  lives INSIDE the lane it polices (a prediction the bridge itself has to
 *  satisfy), because a control outside the lane reports success by being
 *  absent -- which is the failure it was meant to catch.
 *
 *  AND IT FIRED, ON ITS FIRST RUN, AGAINST ITSELF.  w1 (2026-09-12) reported
 *  `match=0 mismatch=195,730` -- and the register map was RIGHT.  The stub is
 *  TWO words (`$FE06` at `002d51b4`, `rts` at `002d51b6`), the first draft
 *  skipped only the first of them, so the "first PC outside the stub" was the
 *  `rts` itself and never the caller.  The retained trails showed `[r1]`
 *  arriving one index later, which is how the predicate was caught.  Hence
 *  `stub_span`: the check is over a SPAN, not a word.  This is recorded here
 *  rather than quietly fixed because it is the useful half of the episode --
 *  a control that cannot fail loudly would have published a caller column that
 *  happened to be correct with no evidence that it was.
 *
 *  ADJACENCY, NOT PRESENCE.  A trail collapses only CONSECUTIVE identical PCs
 *  (and counts the collapse), exactly as `NS_DR_R24_STREAM` does, because the
 *  question is "what ran NEXT" and a loop suppressor makes that unanswerable.
 *  This deliberately reuses that instrument's rule rather than inventing one.
 *
 *  WHAT IT CANNOT DO.  It records the trajectory, never the reason for it: a
 *  trail that diverges names a branch, it does not explain the branch.  It sees
 *  only 68k PCs at arena block entries, so it cannot resolve two 68k
 *  instructions inside one arena block, and it says nothing about any decision
 *  taken off this path -- which, if all trails agree, is exactly the finding.
 */

#ifndef NEWSHEEP_VM_POSTRET_TRAIL_H
#define NEWSHEEP_VM_POSTRET_TRAIL_H

#include <stdint.h>
#include <string.h>

/* Retained 68k PCs per occurrence.  The CAPACITY is large and the depth actually
 * used is a runtime field, because the first measurement (w1, 2026-09-12) showed
 * why: at depth 24 the trail after the LAST call of the boot was bit-identical to
 * the trail after the same call 10.5 s earlier -- and both reported `truncated`,
 * so "identical" meant only "identical as far as retained".  The divergence this
 * observer exists to find is deeper than a couple of dozen instructions, and a
 * depth that cannot reach it produces a confident-looking non-answer.
 * A trail that fills still reports `truncated`, so that failure can never be
 * silent at any depth. */
#define NS_TRAIL_DEPTH      8192
/* Occurrences retained per predicate.  The predicate this exists for fires 3
 * times a boot; 4 slots keeps one spare so a 4th occurrence is VISIBLE as an
 * overflow rather than silently replacing the interesting third. */
#define NS_TRAIL_SLOTS      4
#define NS_TRAIL_PREDS      4
/* Distinct caller return addresses kept per selector.  If a selector really has
 * one call site this is 1 and the overflow is 0; more than 8 is reported as
 * overflow rather than truncated into a misleadingly short list. */
#define NS_TRAIL_CALLERS    8
#define NS_TRAIL_SEL_SLOTS  32

struct NsTrailOcc {
	uint32_t sel;
	uint32_t a0;
	uint32_t ans;
	uint32_t caller;              /* [A7] read at arrival                    */
	uint32_t stub;                /* r24 at arrival (the $FE06 stub)         */
	uint64_t call;                /* the window's $FE06 call ordinal         */
	uint64_t ms;
	uint32_t pc[NS_TRAIL_DEPTH];
	uint32_t rep[NS_TRAIL_DEPTH]; /* consecutive-identical collapse count     */
	unsigned n;
	uint8_t  truncated;           /* the trail filled; it did not end         */
	uint8_t  used;
};

struct NsTrailPred {
	uint32_t sel;
	uint32_t a0;
	uint8_t  a0_any;
	uint64_t seen;                /* matches, including past the slots        */
	struct NsTrailOcc occ[NS_TRAIL_SLOTS];
};

struct NsTrailCallers {
	uint32_t v[NS_TRAIL_CALLERS];
	uint64_t c[NS_TRAIL_CALLERS];
	unsigned n;
	uint64_t overflow;
};

/* The landing check, PER SELECTOR, with the disagreeing PCs kept.
 *
 * WHY PER SELECTOR AND NOT ONE TOTAL.  w2 (depth 4096) measured 162,645 matches
 * against 33,085 mismatches over 195,730 calls.  A single 83% figure is
 * unpublishable: it is equally consistent with "the register map is right and
 * one selector's stub has a different shape" and with "the attribution is
 * 17% wrong everywhere".  Those have opposite consequences for every caller in
 * the table, and only a per-selector split with the actual landing PCs retained
 * can tell them apart.  An unattributed control residual is not a control. */
struct NsTrailLanding {
	uint64_t checked;
	uint64_t match;
	uint64_t mismatch;
	struct NsTrailCallers actual;   /* where the mismatches actually landed */
};

struct NsTrailCensus {
	struct NsTrailPred pred[NS_TRAIL_PREDS];
	unsigned pred_n;
	unsigned depth;               /* effective depth, <= NS_TRAIL_DEPTH        */
	/* Half-open span of the `$FE06 ; rts` stub, in 68k PC terms.  The `rts`
	 * executes at its own PC, so a PC inside the stub is not yet evidence about
	 * where control WENT.  w1 measured the stub as two words (`002d51b4`,
	 * `002d51b6`); a one-word span made the in-band landing check report
	 * 195,730 mismatches against a register map that was in fact correct. */
	uint32_t stub_span;
	struct NsTrailCallers caller[NS_TRAIL_SEL_SLOTS];
	uint64_t arrivals;            /* arrivals offered to this observer        */
	uint64_t caller_unreadable;   /* [A7] could not be read                   */
	/* The in-band register-map control, over EVERY call, not just armed ones. */
	uint64_t rts_checked;
	uint64_t rts_match;
	uint64_t rts_mismatch;
	uint32_t mismatch_expected;   /* the last disagreement, both halves kept  */
	uint32_t mismatch_actual;
	struct NsTrailLanding land[NS_TRAIL_SEL_SLOTS];
	/* Open state.  One pair at a time: the bridge is not re-entrant (#1372
	 * measured `nested = 0` over 195,730 arrivals), and an arrival while a
	 * trail is open abandons the old one and COUNTS it rather than merging two
	 * trajectories into one plausible-looking trail. */
	uint8_t  open;                /* 0 idle, 1 arrived, 2 collecting          */
	uint8_t  first_seen;          /* the first off-stub PC has been taken     */
	int8_t   open_slot;           /* -1 = checking only, else pred*16+slot    */
	uint32_t open_sel;
	uint32_t open_a0;
	uint32_t open_caller;
	uint32_t open_stub;
	uint32_t open_last;           /* last PC appended, for the collapse rule  */
	uint64_t abandoned;
};

static inline void ns_trail_init(struct NsTrailCensus *t,
                                 const uint32_t *sels, const uint32_t *a0s,
                                 const uint8_t *anys, unsigned n)
{
	unsigned i;
	memset(t, 0, sizeof(*t));
	t->open_slot = -1;
	t->depth = (unsigned)NS_TRAIL_DEPTH;
	t->stub_span = 4u;
	if (n > (unsigned)NS_TRAIL_PREDS) n = (unsigned)NS_TRAIL_PREDS;
	for (i = 0; i < n; ++i) {
		t->pred[i].sel = sels[i];
		t->pred[i].a0 = a0s[i];
		t->pred[i].a0_any = anys ? anys[i] : (uint8_t)0;
	}
	t->pred_n = n;
}

static inline void ns_trail_caller_record(struct NsTrailCallers *h, uint32_t v)
{
	unsigned i;
	for (i = 0; i < h->n; ++i)
		if (h->v[i] == v) { ++h->c[i]; return; }
	if (h->n < (unsigned)NS_TRAIL_CALLERS) {
		h->v[h->n] = v; h->c[h->n] = 1; ++h->n; return;
	}
	++h->overflow;
}

/* An arrival at the bridge.  `caller` is the value read at `[A7]`; pass
 * `caller_ok = 0` when that read failed, so an unreadable stack is counted and
 * never enters the histogram as address 0. */
static inline void ns_trail_arrival(struct NsTrailCensus *t, uint32_t sel,
                                    uint32_t a0, uint32_t stub,
                                    uint32_t caller, int caller_ok,
                                    uint64_t call, uint64_t ms)
{
	unsigned p;
	++t->arrivals;
	if (t->open) ++t->abandoned;
	if (caller_ok && sel < (uint32_t)NS_TRAIL_SEL_SLOTS)
		ns_trail_caller_record(&t->caller[sel], caller);
	if (!caller_ok) ++t->caller_unreadable;
	t->open = 1;
	t->first_seen = 0;
	t->open_slot = -1;
	t->open_sel = sel;
	t->open_a0 = a0;
	t->open_caller = caller_ok ? caller : 0u;
	t->open_stub = stub;
	t->open_last = 0u;
	for (p = 0; p < t->pred_n; ++p) {
		struct NsTrailPred *pr = &t->pred[p];
		unsigned s;
		if (pr->sel != sel) continue;
		if (!pr->a0_any && pr->a0 != a0) continue;
		++pr->seen;
		for (s = 0; s < (unsigned)NS_TRAIL_SLOTS; ++s) {
			if (pr->occ[s].used) continue;
			pr->occ[s].used = 1;
			pr->occ[s].sel = sel;
			pr->occ[s].a0 = a0;
			pr->occ[s].caller = caller_ok ? caller : 0u;
			pr->occ[s].stub = stub;
			pr->occ[s].call = call;
			pr->occ[s].ms = ms;
			t->open_slot = (int8_t)(p * NS_TRAIL_SLOTS + s);
			break;
		}
		break;
	}
	(void)caller_ok;
}

/* The bridge returned; `ans` is the value in the answer register.  From here
 * until the trail closes, every 68k PC is offered to ns_trail_step(). */
static inline void ns_trail_return(struct NsTrailCensus *t, uint32_t ans)
{
	if (t->open != 1) return;   /* a return with no arrival open: not ours */
	t->open = 2;
	if (t->open_slot >= 0) {
		struct NsTrailOcc *o = &t->pred[t->open_slot / NS_TRAIL_SLOTS]
		                        .occ[t->open_slot % NS_TRAIL_SLOTS];
		o->ans = ans;
	}
}

/* One 68k PC observed while a trail is open.  Returns non-zero while still
 * collecting, so the caller can cheaply stop offering PCs. */
static inline int ns_trail_step(struct NsTrailCensus *t, uint32_t pc)
{
	struct NsTrailOcc *o;
	if (t->open == 0) return 0;
	/* `open == 1` is the window between the ARRIVAL and the RETURN: the NanoKernel
	 * call itself is running and its arena blocks are not the guest's answer
	 * trajectory, so nothing is recorded -- but the pair must stay open, or the
	 * return has nothing to close and every trail in the boot is empty. */
	if (t->open == 1) return 1;
	/* The in-band register-map check fires on the FIRST PC that is not the stub
	 * itself: the `rts` executes at the stub, so the stub's own PC is not yet
	 * evidence about where control went. */
	if (!t->first_seen) {
		if (pc >= t->open_stub && pc < t->open_stub + t->stub_span) {
			/* still inside the stub: the `rts` has not retired yet */
		} else {
			t->first_seen = 1;
			++t->rts_checked;
			struct NsTrailLanding *L = t->open_sel < (uint32_t)NS_TRAIL_SEL_SLOTS
			        ? &t->land[t->open_sel] : (struct NsTrailLanding *)0;
			if (L) ++L->checked;
			if (pc == t->open_caller) {
				++t->rts_match;
				if (L) ++L->match;
			} else {
				++t->rts_mismatch;
				t->mismatch_expected = t->open_caller;
				t->mismatch_actual = pc;
				if (L) { ++L->mismatch; ns_trail_caller_record(&L->actual, pc); }
			}
		}
	}
	if (t->open_slot < 0) {
		/* Checking only.  Close as soon as the check is done so the hot path
		 * stops being offered PCs after a handful of arena blocks. */
		if (t->first_seen) { t->open = 0; return 0; }
		return 1;
	}
	o = &t->pred[t->open_slot / NS_TRAIL_SLOTS].occ[t->open_slot % NS_TRAIL_SLOTS];
	if (o->n && t->open_last == pc) { ++o->rep[o->n - 1]; return 1; }
	if (o->n >= t->depth) { o->truncated = 1; t->open = 0; return 0; }
	o->pc[o->n] = pc;
	o->rep[o->n] = 1;
	++o->n;
	t->open_last = pc;
	return 1;
}

/* Close any trail still open at the end of a window, so a boot that is SIGTERM'd
 * mid-trail reports a short trail rather than a missing one. */
static inline void ns_trail_finish(struct NsTrailCensus *t)
{
	t->open = 0;
	t->open_slot = -1;
}

/* Do two occurrences agree, and if not, at which retained index do they first
 * differ?  Returns -1 when the retained prefixes are identical (which, if either
 * is `truncated`, means "identical AS FAR AS RETAINED" and nothing more). */
static inline int ns_trail_first_diff(const struct NsTrailOcc *a,
                                      const struct NsTrailOcc *b)
{
	unsigned i;
	const unsigned n = a->n < b->n ? a->n : b->n;
	for (i = 0; i < n; ++i)
		if (a->pc[i] != b->pc[i] || a->rep[i] != b->rep[i]) return (int)i;
	if (a->n != b->n) return (int)n;
	return -1;
}

#endif /* NEWSHEEP_VM_POSTRET_TRAIL_H */
