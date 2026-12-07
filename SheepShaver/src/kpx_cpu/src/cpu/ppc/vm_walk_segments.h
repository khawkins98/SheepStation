/*
 *  vm_walk_segments.h -- #1300: run-length segmentation of a VM selector's
 *  `a0` (68k A0) argument stream.  Pure state: no I/O, no allocation, no
 *  emulator and no QEMU dependency, so the SAME accounting runs on both sides
 *  of the oracle differential and is unit-testable off-target.
 *
 *  WHY THIS EXISTS
 *  ---------------
 *  #1352 measured that our arm's last `$FE06` activity is a monotone
 *  page-by-page `VMIsResident` (selector 3) walk -- `a0` +1 per call -- that
 *  simply CEASES after `a0 = 0x0000fffc`, with no refusal, no out-of-range
 *  selector and no argument anomaly, byte-identical across 3/3 boots.  Its
 *  instrument is a 16-entry ring over 99,734 calls, so it can see the END of
 *  that walk and nothing else.  Three different endings produce that same tail:
 *
 *    - the walk COMPLETED a range whose top is 0xfffc (a boundary the ROM
 *      chose), and the guest then had nothing further to ask;
 *    - the walk was CUT at 0xfffc by something else (an event);
 *    - 0xfffc is where THIS walk happened to be and earlier walks ended
 *      elsewhere (no boundary at all).
 *
 *  Telling them apart needs the walk's SHAPE over the whole boot: where each
 *  run starts, how long it is, and whether 0xfffc is a terminus the guest
 *  reaches repeatedly or exactly once.  Retaining 99,734 arrivals to get that
 *  would cost megabytes and perturb an arm already known to be sensitive to
 *  instrument cost (#1351/#1359: the selector census is run-level BIMODAL).
 *  Run-length encoding is the compression the data invites: a monotone walk of
 *  N calls is ONE row.
 *
 *  WHAT A RUN IS, AND WHY `+1` EXACTLY
 *  -----------------------------------
 *  A run is a maximal sequence of calls of the tracked selector whose `a0`
 *  advances by EXACTLY 1 per call.  Not "increases": a jump forward is a new
 *  run, because the question is whether the guest is walking a contiguous
 *  range, and a gap means it is not.  A REPEAT (`a0` unchanged) also breaks the
 *  run and is counted separately, so a stuck poll can never be laundered into
 *  a walk.  Calls of OTHER selectors do not break a run -- they are counted as
 *  `foreign` inside it, which is what says whether the walk is exclusive or
 *  interleaved with page-moving work.
 *
 *  WHAT IT CANNOT DO.  It records the ORDER and CONTIGUITY of arguments, not
 *  their meaning: it cannot say what `a0` addresses, nor why a run ended.  A
 *  run's end is where the guest stopped asking, which is the observation --
 *  never an inferred refusal.
 */

#ifndef NEWSHEEP_VM_WALK_SEGMENTS_H
#define NEWSHEEP_VM_WALK_SEGMENTS_H

#include <stdint.h>
#include <string.h>

/* Head and tail are BOTH retained because they answer different halves of the
 * question: the head says where the walking begins in the boot (and whether the
 * first run already covers the whole range), the tail says how it ends.  A ring
 * alone would have the same blindness #1352 hit from the other side. */
enum { NS_VM_WALK_HEAD = 24, NS_VM_WALK_TAIL = 24 };
/* Distinct start/end values kept with their frequencies.  This is the table
 * that separates "a boundary the ROM chose" (few distinct ends, one of them hit
 * many times) from "wherever it happened to stop" (many distinct ends), without
 * retaining every run.  Overflow is counted, never silently dropped. */
enum { NS_VM_WALK_VALUES = 24 };

struct NsVmWalkSegment {
	uint32_t start_a0, end_a0;
	uint64_t calls;          /* tracked-selector calls in this run (>= 1)      */
	uint64_t first_ms, last_ms;
	uint32_t first_d1, last_d1;
	uint32_t r24;            /* 68k PC AS READ at the run's last call (PC+2)   */
	uint64_t foreign;        /* other-selector $FE06 calls inside the run      */
	uint64_t seq;            /* 1-based run index within this window           */
};

/* A value/count pair table with a stated capacity and an overflow counter. */
struct NsVmWalkValueTable {
	uint32_t value[NS_VM_WALK_VALUES];
	uint64_t count[NS_VM_WALK_VALUES];
	unsigned n;
	uint64_t overflow;       /* runs whose value found no slot (NOT lost data: */
	                         /* the head/tail rings still carry the runs)      */
};

struct NsVmWalkTrace {
	uint32_t sel;            /* the tracked selector                           */
	uint8_t  armed;          /* 0 => this tracker is inert                     */
	uint8_t  open;           /* a run is currently open                        */
	uint64_t calls;          /* tracked-selector $FE06 calls seen              */
	uint64_t runs;           /* runs CLOSED so far (the open one is not one)   */
	uint64_t repeats;        /* calls whose a0 equalled the previous one       */
	uint64_t backsteps;      /* calls whose a0 went DOWN                       */
	uint64_t jumps;          /* calls whose a0 went up by more than 1          */
	uint32_t a0_min, a0_max;
	uint64_t foreign_pending;/* other-selector calls since the last tracked one*/
	struct NsVmWalkSegment cur;
	struct NsVmWalkSegment head[NS_VM_WALK_HEAD];
	unsigned head_n;
	struct NsVmWalkSegment tail[NS_VM_WALK_TAIL];
	uint64_t tail_writes;
	struct NsVmWalkValueTable starts, ends;
	struct NsVmWalkSegment longest;
};

static inline void ns_vm_walk_value_add(struct NsVmWalkValueTable *t, uint32_t v)
{
	unsigned i;
	for (i = 0; i < t->n; ++i)
		if (t->value[i] == v) { t->count[i]++; return; }
	if (t->n >= (unsigned)NS_VM_WALK_VALUES) { t->overflow++; return; }
	t->value[t->n] = v; t->count[t->n] = 1; t->n++;
}

static inline void ns_vm_walk_init(struct NsVmWalkTrace *w, uint32_t sel)
{
	memset(w, 0, sizeof(*w));
	w->sel = sel;
	w->armed = 1;
}

/* Close the open run: file it in head/tail and in the start/end tables.  Called
 * on every run break AND once at report time, so the LAST run -- the one #1352
 * could see and this header exists to place -- is never left unfiled. */
static inline void ns_vm_walk_close(struct NsVmWalkTrace *w)
{
	if (!w->open) return;
	w->open = 0;
	w->runs++;
	w->cur.seq = w->runs;
	if (w->head_n < (unsigned)NS_VM_WALK_HEAD) w->head[w->head_n++] = w->cur;
	w->tail[w->tail_writes % (uint64_t)NS_VM_WALK_TAIL] = w->cur;
	w->tail_writes++;
	ns_vm_walk_value_add(&w->starts, w->cur.start_a0);
	ns_vm_walk_value_add(&w->ends, w->cur.end_a0);
	if (w->cur.calls > w->longest.calls) w->longest = w->cur;
}

/* One $FE06 arrival.  `sel` is the arriving selector -- calls of any OTHER
 * selector are counted as foreign and MUST still be offered here, because
 * "was this walk exclusive?" is part of the shape. */
static inline void ns_vm_walk_record(struct NsVmWalkTrace *w, uint32_t sel, uint32_t d1,
                              uint32_t a0, uint64_t ms, uint32_t r24)
{
	if (!w->armed) return;
	if (sel != w->sel) { w->foreign_pending++; return; }
	if (!w->calls || a0 < w->a0_min) w->a0_min = a0;
	if (!w->calls || a0 > w->a0_max) w->a0_max = a0;
	w->calls++;
	if (w->open) {
		if (a0 == w->cur.end_a0 + 1u) {
			w->cur.end_a0 = a0;
			w->cur.calls++;
			w->cur.last_ms = ms;
			w->cur.last_d1 = d1;
			w->cur.r24 = r24;
			w->cur.foreign += w->foreign_pending;
			w->foreign_pending = 0;
			return;
		}
		if (a0 == w->cur.end_a0)      w->repeats++;
		else if (a0 < w->cur.end_a0)  w->backsteps++;
		else                          w->jumps++;
		ns_vm_walk_close(w);
	}
	memset(&w->cur, 0, sizeof(w->cur));
	w->cur.start_a0 = w->cur.end_a0 = a0;
	w->cur.calls = 1;
	w->cur.first_ms = w->cur.last_ms = ms;
	w->cur.first_d1 = w->cur.last_d1 = d1;
	w->cur.r24 = r24;
	w->open = 1;
	w->foreign_pending = 0;
}

/* Runs retained in the tail ring, oldest first. */
static inline unsigned ns_vm_walk_tail_count(const struct NsVmWalkTrace *w)
{
	return w->tail_writes < (uint64_t)NS_VM_WALK_TAIL
	        ? (unsigned)w->tail_writes : (unsigned)NS_VM_WALK_TAIL;
}
static inline const struct NsVmWalkSegment *ns_vm_walk_tail_at(const struct NsVmWalkTrace *w,
                                                        unsigned i)
{
	const uint64_t base = w->tail_writes < (uint64_t)NS_VM_WALK_TAIL
	        ? 0u : w->tail_writes - (uint64_t)NS_VM_WALK_TAIL;
	return &w->tail[(base + i) % (uint64_t)NS_VM_WALK_TAIL];
}

/* How many runs ended at exactly `v`.  THE question #1352 left open ("is
 * 0xfffc a boundary the ROM chose?") reduces to this number being > 1. */
static inline uint64_t ns_vm_walk_ends_at(const struct NsVmWalkTrace *w, uint32_t v)
{
	unsigned i;
	for (i = 0; i < w->ends.n; ++i)
		if (w->ends.value[i] == v) return w->ends.count[i];
	return 0;
}

#endif /* NEWSHEEP_VM_WALK_SEGMENTS_H */
