#include "jit_phase_span_state.h"

#include <assert.h>
#include <stdio.h>

static void assert_args(const uint32_t actual[JIT_PHASE_SPAN_ARG_COUNT], uint32_t first)
{
	for (uint32_t i = 0; i < JIT_PHASE_SPAN_ARG_COUNT; i++)
		assert(actual[i] == first + i);
}

static void assert_zero_args(const uint32_t actual[JIT_PHASE_SPAN_ARG_COUNT])
{
	for (uint32_t i = 0; i < JIT_PHASE_SPAN_ARG_COUNT; i++)
		assert(actual[i] == 0);
}

int main()
{
	const uint32_t outer[JIT_PHASE_SPAN_ARG_COUNT] = {10, 11, 12, 13, 14, 15, 16};
	const uint32_t inner[JIT_PHASE_SPAN_ARG_COUNT] = {20, 21, 22, 23, 24, 25, 26};
	JitPhaseSpanState span;

	/* A frame opened before START is clipped to START and remains ordinal zero. */
	span.observe_before_start(true, outer);
	span.begin(100);
	assert(span.depth == 1 && span.clipped_start_depth == 1);
	span.enter(120, inner);
	span.leave(150); /* inner: 30 ns */
	span.leave(180); /* clipped outer: 80 ns */
	span.end(200);
	assert(span.entries == 1 && span.nested_entries == 1 && span.completed == 2);
	assert(span.total_ns == 110 && span.min_ns == 30 && span.max_ns == 80);
	assert(span.union_ns == 80 && span.depth == 0 && span.clipped_end_depth == 0);
	assert(span.max_entry_ordinal == 0);
	assert_args(span.max_entry_gprs, 10);

	/* Unmatched returns are explicit, and an open frame is clipped at STOP. */
	span.begin(300);
	assert(span.depth == 0 && span.clipped_start_depth == 0);
	assert(span.entries == 0 && span.completed == 0 && span.total_ns == 0);
	assert(span.min_ns == UINT64_MAX && span.max_ns == 0);
	assert(span.unmatched_returns == 0 && span.nested_entries == 0);
	assert(span.stack_overflow == 0 && span.union_ns == 0);
	assert(span.clipped_end_depth == 0 && span.max_entry_ordinal == 0);
	assert_zero_args(span.max_entry_gprs);
	span.leave(310);
	span.enter(320, inner);
	span.end(370);
	assert(span.unmatched_returns == 1 && span.depth == 1);
	assert(span.clipped_end_depth == 1 && span.union_ns == 50);

	/* Separate top-level spans contribute to union once each; the longest
	 * active-phase entry retains its one-based ordinal and argument sample. */
	JitPhaseSpanState regular;
	regular.begin(400);
	regular.enter(410, outer);
	regular.leave(440);
	regular.enter(450, inner);
	regular.leave(460);
	regular.end(470);
	assert(regular.entries == 2 && regular.completed == 2);
	assert(regular.total_ns == 40 && regular.union_ns == 40);
	assert(regular.min_ns == 10 && regular.max_ns == 30);
	assert(regular.max_entry_ordinal == 1);
	assert_args(regular.max_entry_gprs, 10);
	regular.enter(480, inner);
	regular.leave(510); /* equal maximum must retain the first entry identity */
	assert(regular.max_ns == 30 && regular.max_entry_ordinal == 1);
	assert_args(regular.max_entry_gprs, 10);

	/* A non-increasing supplied timestamp is zero duration, never underflow. */
	JitPhaseSpanState non_monotonic;
	non_monotonic.begin(500);
	non_monotonic.enter(520, outer);
	non_monotonic.leave(510);
	assert(non_monotonic.completed == 1 && non_monotonic.total_ns == 0);
	assert(non_monotonic.min_ns == 0 && non_monotonic.max_ns == 0);
	non_monotonic.enter(530, outer);
	non_monotonic.end(525);
	assert(non_monotonic.union_ns == 0 && non_monotonic.clipped_end_depth == 1);

	JitPhaseSpanState pre_start_unwind;
	pre_start_unwind.observe_before_start(true, outer);
	pre_start_unwind.observe_before_start(false, outer);
	assert(pre_start_unwind.depth == 0 && pre_start_unwind.entries == 0);

	/* Overflowed frames affect depth/diagnostics but receive no fake duration. */
	JitPhaseSpanState overflow;
	overflow.begin(0);
	for (uint32_t i = 0; i < JIT_PHASE_SPAN_STACK_MAX + 1; i++)
		overflow.enter(10 + i, outer);
	assert(overflow.depth == JIT_PHASE_SPAN_STACK_MAX + 1);
	assert(overflow.stack_overflow == 1);
	overflow.leave(100); /* closes the unrecorded overflow frame */
	assert(overflow.completed == 0 && overflow.depth == JIT_PHASE_SPAN_STACK_MAX);
	overflow.leave(110);
	assert(overflow.completed == 1 && overflow.max_entry_ordinal == JIT_PHASE_SPAN_STACK_MAX);

	puts("jit-phase-span-state: PASS");
	return 0;
}
