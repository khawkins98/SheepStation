/*
 *  vm_return_values_test.cpp -- #1300 unit gate for the answer accounting
 *  behind NS_VM_RET_TRACE (the bridge's RETURN half).
 *
 *  WHAT A GREEN RESULT CERTIFIES: an answer is filed against the call that
 *  ASKED (selector and a0 from the arrival, value from the return, never mixed
 *  across a pair); a re-entrant arrival is counted as `nested` instead of
 *  silently re-attributing the older call's answer; a return with no open pair
 *  is an `orphan` and is filed NOWHERE, so an answer with no question can never
 *  enter a distribution; the value histogram counts values and not calls and
 *  overflows visibly; and the answer segmentation splits on a CHANGE of value,
 *  keeps head and tail, and files the still-open final segment at finish().
 *  Those are exactly the properties the verdict "run 1 and run 4 answer
 *  differently / identically" rests on.
 *
 *  WHAT IT DOES NOT CERTIFY: that `r3` at 0x6806da60 is the answer on any
 *  particular boot, that the observer runs at all, or that any answer is
 *  CORRECT.  The first is the live decode receipt's job; the last has no ground
 *  truth anywhere in this campaign.
 */

#include "vm_return_values.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	struct NsVmRetCensus c;
	const uint32_t sels[2] = { 3u, 8u };
	ns_vm_ret_init(&c, sels, 2);
	assert(c.trace_n == 2 && c.traces[0].sel == 3u && c.traces[0].armed);

	/* A pair: the answer is filed against the ARRIVAL's selector and a0. */
	ns_vm_ret_arrival(&c, 3u, 0x7e20u, 1000u);
	assert(ns_vm_ret_return(&c, 1u) == 1);
	assert(c.paired == 1 && c.nested == 0 && c.orphan == 0);
	assert(c.rows[3].paired == 1 && c.rows[3].first == 1u &&
	       c.rows[3].first_a0 == 0x7e20u);
	assert(ns_vm_ret_count_of(&c, 3u, 1u) == 1);

	/* A return with no open pair is an ORPHAN and enters NO distribution. */
	assert(ns_vm_ret_return(&c, 0u) == 0);
	assert(c.orphan == 1 && c.rows[3].paired == 1);
	assert(ns_vm_ret_count_of(&c, 3u, 0u) == 0);

	/* A second arrival while one is open is NESTED: counted, newer wins, and
	 * the abandoned older call contributes no answer. */
	ns_vm_ret_arrival(&c, 3u, 0x7e21u, 1001u);
	ns_vm_ret_arrival(&c, 8u, 0x7e21u, 1002u);
	assert(c.nested == 1);
	assert(ns_vm_ret_return(&c, 0u) == 1);
	assert(c.rows[8].paired == 1 && c.rows[8].first == 0u);
	assert(c.rows[3].paired == 1);   /* the displaced sel-3 call filed nothing */

	/* An answer of a DIFFERENT selector does not join sel 3's segment. */
	assert(c.traces[0].answers == 1 && c.traces[1].answers == 1);

	/* Segmentation: a run of equal answers is ONE segment; a change splits. */
	struct NsVmRetCensus s;
	const uint32_t one[1] = { 3u };
	ns_vm_ret_init(&s, one, 1);
	for (uint32_t a = 0x100u; a < 0x110u; ++a) {
		ns_vm_ret_arrival(&s, 3u, a, a);
		ns_vm_ret_return(&s, 1u);
	}
	assert(s.traces[0].segments == 0 && s.traces[0].open &&
	       s.traces[0].cur.calls == 16 && s.traces[0].cur.first_a0 == 0x100u &&
	       s.traces[0].cur.last_a0 == 0x10fu);
	for (uint32_t a = 0x110u; a < 0x118u; ++a) {
		ns_vm_ret_arrival(&s, 3u, a, a);
		ns_vm_ret_return(&s, 0u);
	}
	assert(s.traces[0].segments == 1);
	assert(s.traces[0].head_n == 1 && s.traces[0].head[0].value == 1u &&
	       s.traces[0].head[0].calls == 16 && s.traces[0].head[0].seq == 1);

	/* finish() files the still-open final segment -- the one that says what we
	 * answered at the TOP of the last survey.  Idempotent. */
	ns_vm_ret_finish(&s);
	assert(s.traces[0].segments == 2 && !s.traces[0].open);
	assert(s.traces[0].tail_writes == 2);
	assert(ns_vm_ret_tail_at(&s.traces[0], 1)->value == 0u);
	assert(ns_vm_ret_tail_at(&s.traces[0], 1)->calls == 8);
	ns_vm_ret_finish(&s);
	assert(s.traces[0].segments == 2);
	assert(s.traces[0].longest.calls == 16 && s.traces[0].longest.value == 1u);

	/* The histogram counts VALUES, not calls: two values, 16 and 8. */
	assert(s.rows[3].n == 2);
	assert(ns_vm_ret_count_of(&s, 3u, 1u) == 16);
	assert(ns_vm_ret_count_of(&s, 3u, 0u) == 8);
	assert(s.rows[3].min == 0u && s.rows[3].max == 1u);
	assert(s.rows[3].last == 0u && s.rows[3].last_a0 == 0x117u);

	/* Overflow is VISIBLE: a selector answering many distinct values must not
	 * be truncated into looking like a small vocabulary. */
	struct NsVmRetCensus o;
	ns_vm_ret_init(&o, one, 1);
	for (uint32_t v = 0; v < (uint32_t)NS_VM_RET_VALUES + 5u; ++v) {
		ns_vm_ret_arrival(&o, 19u, v, v);
		ns_vm_ret_return(&o, 0x1000u + v);
	}
	assert(o.rows[19].n == (unsigned)NS_VM_RET_VALUES);
	assert(o.rows[19].overflow == 5);
	assert(o.rows[19].paired == (uint64_t)NS_VM_RET_VALUES + 5u);

	/* abandon() is NOT nested(): a caller that knows the return was missed says
	 * so, and the abandoned call files no answer anywhere. */
	struct NsVmRetCensus ab;
	ns_vm_ret_init(&ab, one, 1);
	ns_vm_ret_arrival(&ab, 3u, 0x200u, 0u);
	ns_vm_ret_abandon(&ab);
	assert(ab.abandoned == 1 && ab.nested == 0 && ab.paired == 0);
	assert(ab.rows[3].paired == 0);
	ns_vm_ret_abandon(&ab);          /* idempotent with no open pair */
	assert(ab.abandoned == 1);
	ns_vm_ret_arrival(&ab, 3u, 0x201u, 1u);
	assert(ns_vm_ret_return(&ab, 1u) == 1 && ab.rows[3].first_a0 == 0x201u);

	/* An out-of-range selector is counted and files no row. */
	struct NsVmRetCensus x;
	ns_vm_ret_init(&x, one, 1);
	ns_vm_ret_arrival(&x, 99u, 0u, 0u);
	assert(ns_vm_ret_return(&x, 7u) == 1);
	assert(x.out_of_range == 1 && x.paired == 1);

	printf("vm_return_values_test: OK\n");
	return 0;
}
