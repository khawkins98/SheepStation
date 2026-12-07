#include "jit_phase_requested_state.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void assert_empty_except_pc(const jit_phase_block &block, uint32_t pc)
{
	assert(block.pc == pc);
	assert(block.count == 0 && block.dispatch_count == 0);
	assert(block.mix == 0 && block.n_insns == 0 && block.a64_insns == 0);
	assert(block.vr_state_q_loads == 0 && block.vr_state_q_stores == 0);
	for (uint32_t i = 0; i < JIT_PROF_WORDS; i++)
		assert(block.words[i] == 0);
}

int main()
{
	JitPhaseRequestedState requested;
	requested.add(0); /* PC zero is the profiler's empty-slot sentinel. */
	requested.add(0x1000);
	requested.add(0x1000);
	requested.add(0x2000);
	assert(requested.count == 2);

	/* More than TOP_MAX slots model a requested cold landmark that a hot-block
	 * report can omit. Requested lookup must search the complete slot set. */
	jit_prof_slot slots[101] = {};
	uint32_t words[101][JIT_PROF_WORDS] = {};
	for (uint32_t i = 0; i < 101; i++) {
		slots[i].pc = 0x3000 + i * 4;
		slots[i].count = 101 - i;
	}
	slots[100] = {9, 4, 0x1000, 5, 7, 13, 2, 3};
	for (uint32_t i = 0; i < JIT_PROF_WORDS; i++)
		words[100][i] = 0x60000000u + i;

	jit_phase_block frozen[JIT_PHASE_REQUEST_MAX];
	memset(frozen, 0xa5, sizeof(frozen));
	assert(requested.freeze(slots, words, 101, frozen) == 2);
	assert(frozen[0].pc == 0x1000 && frozen[0].count == 9);
	assert(frozen[0].dispatch_count == 4 && frozen[0].mix == 5);
	assert(frozen[0].n_insns == 7 && frozen[0].a64_insns == 13);
	assert(frozen[0].vr_state_q_loads == 2 && frozen[0].vr_state_q_stores == 3);
	for (uint32_t i = 0; i < JIT_PROF_WORDS; i++)
		assert(frozen[0].words[i] == 0x60000000u + i);
	assert_empty_except_pc(frozen[1], 0x2000);

	JitPhaseRequestedState bounded;
	for (uint32_t i = 0; i < JIT_PHASE_REQUEST_MAX + 3; i++)
		bounded.add(0x4000 + i * 4);
	assert(bounded.count == JIT_PHASE_REQUEST_MAX);
	assert(bounded.pcs[JIT_PHASE_REQUEST_MAX - 1] ==
	       0x4000 + (JIT_PHASE_REQUEST_MAX - 1) * 4);

	puts("jit-phase-requested-state: PASS");
	return 0;
}
