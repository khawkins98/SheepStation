/*
 *  CLAIM-REF: 1300-ISRESIDENT-ANSWERS-NOT-RESIDENT status=PARTLY_WITHDRAWN
 *  vm_return_values.h -- #1300: what the arena `$FE06` VM selectors ANSWER.
 *  Pure state: no I/O, no allocation, no emulator and no QEMU dependency, so
 *  the SAME accounting runs on both sides of the oracle differential and is
 *  unit-testable off-target.  Companion to vm_walk_segments.h, which records
 *  the same stream's ARGUMENTS.
 *
 *  WHY THIS EXISTS
 *  ---------------
 *  #1368 measured that our arm's POST-publish `VMIsResident` traffic is exactly
 *  four monotone runs over one page range, and that the last of them is a
 *  complete re-survey in which nothing moves.  It then named its own gap, in
 *  its own words:
 *
 *  ⛔ CORRECTED 2026-09-13 (#1402/#1408/#1436).  #1368 also concluded that the
 *  oracle issues its first `VMMarkResident` on the LAST CALL of its own second
 *  survey at distance 0, and that "both engines reach the same decision point".
 *  That is WITHDRAWN.  WHY, technically: this file's companion
 *  `vm_walk_segments.h` extends a run on `a0 == previous + 1` and records NO
 *  caller, so it silently merges calls issued from different callers -- the
 *  oracle's `a0=200fd` query returns to caller `+0094`, not the survey's
 *  `+1196`, with 20 other `$FE06` calls strictly between them.  WHY IT MATTERS,
 *  plainly: nothing here licenses the belief that the two engines diverge at one
 *  shared call, so do not use "same decision point" to exclude the answer as the
 *  difference.  The counts, endpoints and observed zero answers below are
 *  unaffected.  Owner: docs/newworld-boot/I1300-QEMU-POSTRET-TRAIL.md.
 *
 *      "This instrument records call arguments, never results.  It cannot see
 *       what `VMIsResident` returned on either engine."
 *
 *  Every instrument in this campaign has recorded arguments.  The guest's
 *  decision to mark a page resident is presumably a function of the ANSWER, and
 *  an answer is a small integer per page -- directly comparable content across
 *  two engines whose PCs, clocks and ROM families are not comparable at all.
 *
 *  WHAT A "PAIR" IS, AND WHY PAIRING CAN FAIL
 *  ------------------------------------------
 *  An answer is only meaningful attached to the call that asked.  The caller
 *  opens a pair at the bridge ARRIVAL (selector + a0 known, answer not yet) and
 *  closes it at the bridge RETURN (answer known).  Three things can go wrong and
 *  each is COUNTED rather than smoothed:
 *
 *    - `nested`: an arrival while a pair is still open.  The newer call wins and
 *      the older is abandoned; a non-zero count means the bridge re-entered and
 *      every attribution in the run is suspect.
 *    - `orphan`: a return with no open pair (e.g. the return of a call made
 *      before this window began).  Its answer is NOT filed against any selector.
 *    - `unpaired`: arrivals that never saw their return, derived at report time
 *      as `arrivals - paired - nested`.
 *
 *  A histogram whose `paired` is far below the selector's call count is a SAMPLE,
 *  not a distribution, and the report path is required to say so.  That is not
 *  hypothetical: the oracle plugin's pre-existing return capture pairs ~100% of
 *  store-result stubs and ~0.04% of `$FE06 ; rts` stubs, and reading its
 *  `first_ret`/`last_ret` as "the answer" would have published a 146-call sample
 *  of 375,888 calls as though it were the distribution.
 *
 *  WHAT IT CANNOT DO.  It records what the bridge returned, never whether that
 *  answer is CORRECT: there is no ground truth here, only two engines' content.
 *  It says nothing about why a guest acts or does not act on an answer.
 */

#ifndef NEWSHEEP_VM_RETURN_VALUES_H
#define NEWSHEEP_VM_RETURN_VALUES_H

#include <stdint.h>
#include <string.h>

/* Distinct answer values kept with their frequencies.  A boolean predicate has
 * two; 16 slots so a selector that answers a POINTER or a PTE word is visibly
 * "many distinct values + overflow" rather than being silently truncated to
 * look like a small vocabulary. */
enum { NS_VM_RET_VALUES = 16 };

/* Answer SEGMENTS: maximal sequences of consecutive paired calls of one tracked
 * selector that gave the SAME answer.  This is the shape that separates "we say
 * resident everywhere" from "we say resident below page X and not above it",
 * and it is what makes run 1 and run 4 of #1368's survey comparable without
 * retaining 33,245 answers per run.  Head AND tail for the reason #1368 gave:
 * a tail-only ring read its 1,021-call eviction tail as the final walk. */
enum { NS_VM_RET_HEAD = 16, NS_VM_RET_TAIL = 16 };

struct NsVmRetHist {
	uint32_t value[NS_VM_RET_VALUES];
	uint64_t count[NS_VM_RET_VALUES];
	unsigned n;
	uint64_t overflow;      /* answers that found no slot (counted, not lost) */
	uint64_t paired;        /* answers filed here                            */
	uint32_t min, max;
	uint32_t first, last;   /* first and last answer, with the a0 that asked  */
	uint32_t first_a0, last_a0;
	uint8_t  seen;
};

struct NsVmRetSegment {
	uint32_t value;
	uint32_t first_a0, last_a0;
	uint64_t calls;
	uint64_t first_ms, last_ms;
	uint64_t seq;           /* 1-based segment index within this window       */
};

struct NsVmRetTrace {
	uint32_t sel;
	uint8_t  armed;
	uint8_t  open;
	uint64_t answers;       /* paired answers offered to this tracker         */
	uint64_t segments;      /* segments CLOSED (the open one is not one)      */
	struct NsVmRetSegment cur;
	struct NsVmRetSegment head[NS_VM_RET_HEAD];
	unsigned head_n;
	struct NsVmRetSegment tail[NS_VM_RET_TAIL];
	uint64_t tail_writes;
	struct NsVmRetSegment longest;
};

/* The whole window's accounting: one histogram per selector slot, the tracked
 * selectors' segment traces, and the pairing health counters that say whether
 * any of it may be read as a distribution. */
enum { NS_VM_RET_SLOTS = 32, NS_VM_RET_TRACKERS = 4 };

struct NsVmRetCensus {
	struct NsVmRetHist rows[NS_VM_RET_SLOTS];
	struct NsVmRetTrace traces[NS_VM_RET_TRACKERS];
	unsigned trace_n;
	/* pairing health */
	uint64_t arrivals;      /* pairs opened                                   */
	uint64_t paired;        /* pairs closed with an answer                    */
	uint64_t nested;        /* arrivals that displaced an open pair           */
	uint64_t orphan;        /* returns with no open pair                      */
	/* Pairs the CALLER gave up on because it knows the return was missed.  The
	 * oracle needs this: its sampler catches the post-trap edge for some stub
	 * shapes and not others, and without an explicit abandon an unpaired call
	 * would be displaced by the next arrival and counted as `nested`, i.e. as
	 * bridge re-entrancy.  Two different facts must not share one counter. */
	uint64_t abandoned;
	uint64_t out_of_range;  /* paired answers whose selector was >= SLOTS     */
	/* the open pair */
	uint8_t  pending;
	uint32_t pend_sel, pend_a0;
	uint64_t pend_ms;
};

static inline void ns_vm_ret_hist_add(struct NsVmRetHist *h, uint32_t v, uint32_t a0)
{
	unsigned i;
	if (!h->seen) { h->seen = 1; h->min = h->max = v; h->first = v; h->first_a0 = a0; }
	else { if (v < h->min) h->min = v; if (v > h->max) h->max = v; }
	h->last = v; h->last_a0 = a0;
	h->paired++;
	for (i = 0; i < h->n; ++i)
		if (h->value[i] == v) { h->count[i]++; return; }
	if (h->n >= (unsigned)NS_VM_RET_VALUES) { h->overflow++; return; }
	h->value[h->n] = v; h->count[h->n] = 1; h->n++;
}

static inline void ns_vm_ret_trace_init(struct NsVmRetTrace *t, uint32_t sel)
{
	memset(t, 0, sizeof(*t));
	t->sel = sel;
	t->armed = 1;
}

/* Close the open segment: file it in head/tail.  Called on every value change
 * AND once at report time, so the LAST segment -- the one that says what we
 * answered at the top of the final survey -- is never left unfiled. */
static inline void ns_vm_ret_trace_close(struct NsVmRetTrace *t)
{
	if (!t->open) return;
	t->open = 0;
	t->segments++;
	t->cur.seq = t->segments;
	if (t->head_n < (unsigned)NS_VM_RET_HEAD) t->head[t->head_n++] = t->cur;
	t->tail[t->tail_writes % (uint64_t)NS_VM_RET_TAIL] = t->cur;
	t->tail_writes++;
	if (t->cur.calls > t->longest.calls) t->longest = t->cur;
}

/* One PAIRED answer.  Unlike the walk tracker, calls of other selectors are not
 * offered here at all: an answer belongs to exactly one selector, and counting a
 * foreign answer inside a segment would merge two different questions' replies
 * into one run. */
static inline void ns_vm_ret_trace_record(struct NsVmRetTrace *t, uint32_t sel,
                                          uint32_t value, uint32_t a0, uint64_t ms)
{
	if (!t->armed || sel != t->sel) return;
	t->answers++;
	if (t->open && t->cur.value == value) {
		t->cur.last_a0 = a0;
		t->cur.last_ms = ms;
		t->cur.calls++;
		return;
	}
	ns_vm_ret_trace_close(t);
	memset(&t->cur, 0, sizeof(t->cur));
	t->cur.value = value;
	t->cur.first_a0 = t->cur.last_a0 = a0;
	t->cur.first_ms = t->cur.last_ms = ms;
	t->cur.calls = 1;
	t->open = 1;
}

static inline unsigned ns_vm_ret_tail_count(const struct NsVmRetTrace *t)
{
	return t->tail_writes < (uint64_t)NS_VM_RET_TAIL
	        ? (unsigned)t->tail_writes : (unsigned)NS_VM_RET_TAIL;
}
static inline const struct NsVmRetSegment *ns_vm_ret_tail_at(const struct NsVmRetTrace *t,
                                                             unsigned i)
{
	const uint64_t base = t->tail_writes < (uint64_t)NS_VM_RET_TAIL
	        ? 0u : t->tail_writes - (uint64_t)NS_VM_RET_TAIL;
	return &t->tail[(base + i) % (uint64_t)NS_VM_RET_TAIL];
}

static inline void ns_vm_ret_init(struct NsVmRetCensus *c, const uint32_t *sels,
                                  unsigned n)
{
	unsigned i;
	memset(c, 0, sizeof(*c));
	if (n > (unsigned)NS_VM_RET_TRACKERS) n = (unsigned)NS_VM_RET_TRACKERS;
	for (i = 0; i < n; ++i) ns_vm_ret_trace_init(&c->traces[i], sels[i]);
	c->trace_n = n;
}

/* A bridge ARRIVAL: open a pair.  `a0` is the page the call is asking about. */
static inline void ns_vm_ret_arrival(struct NsVmRetCensus *c, uint32_t sel,
                                     uint32_t a0, uint64_t ms)
{
	c->arrivals++;
	if (c->pending) c->nested++;
	c->pending = 1;
	c->pend_sel = sel;
	c->pend_a0 = a0;
	c->pend_ms = ms;
}

/* A bridge RETURN carrying `value`.  Returns 1 if it was filed against an open
 * pair, 0 if it was an orphan (in which case nothing is filed anywhere -- an
 * answer with no question is not a data point). */
static inline int ns_vm_ret_return(struct NsVmRetCensus *c, uint32_t value)
{
	unsigned i;
	if (!c->pending) { c->orphan++; return 0; }
	c->pending = 0;
	c->paired++;
	if (c->pend_sel >= (uint32_t)NS_VM_RET_SLOTS) { c->out_of_range++; return 1; }
	ns_vm_ret_hist_add(&c->rows[c->pend_sel], value, c->pend_a0);
	for (i = 0; i < c->trace_n; ++i)
		ns_vm_ret_trace_record(&c->traces[i], c->pend_sel, value, c->pend_a0,
		                       c->pend_ms);
	return 1;
}

/* Give up on the open pair: its return was missed and will never arrive.  Kept
 * distinct from `nested` so a sampler's blind spot never reads as re-entrancy. */
static inline void ns_vm_ret_abandon(struct NsVmRetCensus *c)
{
	if (!c->pending) return;
	c->pending = 0;
	c->abandoned++;
}

/* Close every open segment.  Idempotent; call once before reporting. */
static inline void ns_vm_ret_finish(struct NsVmRetCensus *c)
{
	unsigned i;
	for (i = 0; i < c->trace_n; ++i) ns_vm_ret_trace_close(&c->traces[i]);
}

/* How many paired answers of `sel` had value `v`.  0 is also the answer for a
 * selector never paired -- callers must read `rows[sel].paired` first. */
static inline uint64_t ns_vm_ret_count_of(const struct NsVmRetCensus *c,
                                          unsigned sel, uint32_t v)
{
	unsigned i;
	if (sel >= (unsigned)NS_VM_RET_SLOTS) return 0;
	for (i = 0; i < c->rows[sel].n; ++i)
		if (c->rows[sel].value[i] == v) return c->rows[sel].count[i];
	return 0;
}

#endif /* NEWSHEEP_VM_RETURN_VALUES_H */
