/*
 *  vm_walk_segments_test.cpp -- #1300 unit gate for the `a0` run-length
 *  segmentation behind NS_VM_WALK_TRACE.
 *
 *  WHAT A GREEN RESULT CERTIFIES: the SEGMENTATION is right -- a monotone +1
 *  walk is one run and not many, a gap/repeat/backstep breaks a run instead of
 *  being absorbed into it, other selectors are counted inside a run without
 *  breaking it, the last (still-open) run is filed when the report closes it,
 *  and the start/end frequency tables count runs rather than calls.  Those are
 *  exactly the properties the verdict "0xfffc is a terminus reached N times"
 *  rests on.
 *
 *  WHAT IT DOES NOT CERTIFY: that the live observer runs, that a0 is the 68k
 *  A0 on any particular boot, or that the tracked selector is the one that
 *  walks.  Those are the live receipt's job.
 */

#include "vm_walk_segments.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	struct NsVmWalkTrace w;
	ns_vm_walk_init(&w, 3);
	assert(w.armed && w.calls == 0 && w.runs == 0);

	/* A monotone walk 0x10..0x13 is ONE run, not four. */
	for (uint32_t a = 0x10u; a <= 0x13u; ++a)
		ns_vm_walk_record(&w, 3, 0xfffu, a, 100u + a, 0x2d51b4u);
	assert(w.calls == 4 && w.runs == 0 && w.open);

	/* Another selector inside the run is FOREIGN: counted, does not break it. */
	ns_vm_walk_record(&w, 8, 0xfa21u, 0xfa22u, 120u, 0x2d51b4u);
	ns_vm_walk_record(&w, 3, 0xfffu, 0x14u, 121u, 0x2d51b4u);
	assert(w.runs == 0 && w.cur.end_a0 == 0x14u && w.cur.calls == 5);
	assert(w.cur.foreign == 1);

	/* A GAP breaks the run.  A jump forward is not "still walking". */
	ns_vm_walk_record(&w, 3, 0xfffu, 0x20u, 130u, 0x2d51b4u);
	assert(w.runs == 1 && w.jumps == 1);
	assert(w.head_n == 1 && w.head[0].start_a0 == 0x10u && w.head[0].end_a0 == 0x14u);
	assert(w.head[0].calls == 5 && w.head[0].seq == 1);
	assert(w.head[0].first_ms == 116u && w.head[0].last_ms == 121u);

	/* A REPEAT breaks it too: a stuck poll must never read as a walk. */
	ns_vm_walk_record(&w, 3, 0xfffu, 0x20u, 131u, 0x2d51b4u);
	assert(w.runs == 2 && w.repeats == 1);
	/* ...and so does a BACKSTEP. */
	ns_vm_walk_record(&w, 3, 0xfffu, 0x1fu, 132u, 0x2d51b4u);
	assert(w.runs == 3 && w.backsteps == 1);

	/* 0x1f -> 0x20 is +1, so it EXTENDS the backstep's run rather than opening a
	 * new one: "walking" is defined by the step, never by the direction of the
	 * break that preceded it. */
	ns_vm_walk_record(&w, 3, 0xfffu, 0x20u, 133u, 0x2d51b4u);
	assert(w.runs == 3 && w.open && w.cur.calls == 2 && w.cur.start_a0 == 0x1fu);
	ns_vm_walk_close(&w);                                        /* the open run   */
	assert(w.runs == 4 && !w.open);
	/* Three runs end at 0x20 -- a terminus reached repeatedly, which is exactly
	 * the shape the live verdict for a0=0xfffc turns on. */
	assert(ns_vm_walk_ends_at(&w, 0x20u) == 3);
	assert(ns_vm_walk_ends_at(&w, 0x14u) == 1);
	assert(ns_vm_walk_ends_at(&w, 0xfffcu) == 0);
	assert(w.a0_min == 0x10u && w.a0_max == 0x20u);
	assert(w.calls == 9);
	/* Closing twice must not double-file: report paths call close() defensively. */
	ns_vm_walk_close(&w);
	assert(w.runs == 4 && ns_vm_walk_ends_at(&w, 0x20u) == 3);

	/* An unarmed tracker is inert -- the default-OFF contract in struct form. */
	struct NsVmWalkTrace off;
	memset(&off, 0, sizeof(off));
	ns_vm_walk_record(&off, 3, 0u, 1u, 0u, 0u);
	assert(off.calls == 0 && off.runs == 0);

	/* The tail ring keeps the LAST NS_VM_WALK_TAIL runs, oldest first, while the
	 * head keeps the first ones -- the two blindnesses that motivated it. */
	struct NsVmWalkTrace r;
	ns_vm_walk_init(&r, 3);
	for (unsigned k = 0; k < (unsigned)NS_VM_WALK_TAIL + 10u; ++k) {
		/* Each run is two calls at 0x1000*k, deliberately non-adjacent. */
		ns_vm_walk_record(&r, 3, 0u, 0x1000u * (k + 1u), k, 0u);
		ns_vm_walk_record(&r, 3, 0u, 0x1000u * (k + 1u) + 1u, k, 0u);
	}
	ns_vm_walk_close(&r);
	assert(r.runs == (uint64_t)NS_VM_WALK_TAIL + 10u);
	assert(r.head_n == (unsigned)NS_VM_WALK_HEAD);
	assert(r.head[0].start_a0 == 0x1000u);
	assert(ns_vm_walk_tail_count(&r) == (unsigned)NS_VM_WALK_TAIL);
	assert(ns_vm_walk_tail_at(&r, (unsigned)NS_VM_WALK_TAIL - 1u)->seq == r.runs);
	assert(ns_vm_walk_tail_at(&r, 0)->seq == r.runs - (uint64_t)NS_VM_WALK_TAIL + 1u);
	/* More distinct values than the table holds: overflow is COUNTED, and the
	 * rings still carry those runs, so nothing is silently lost. */
	assert(r.ends.n == (unsigned)NS_VM_WALK_VALUES);
	assert(r.ends.overflow == r.runs - (uint64_t)NS_VM_WALK_VALUES);
	assert(r.longest.calls == 2);

	printf("vm_walk_segments_test: OK\n");
	return 0;
}
