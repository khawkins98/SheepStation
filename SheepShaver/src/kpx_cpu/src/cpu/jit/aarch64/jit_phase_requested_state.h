#ifndef NEWSHEEP_JIT_PHASE_REQUESTED_STATE_H
#define NEWSHEEP_JIT_PHASE_REQUESTED_STATE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Sixteen captured words identify the short basic-block prologues used by the
 * phase diagnostics while bounding the 262144-slot side table at 16 MiB. Keep
 * this shared with capture and JSON: different widths would publish stale or
 * out-of-bounds words while still looking like a valid requested block. */
enum { JIT_PROF_WORDS = 16 };

struct jit_prof_slot {
	uint64_t count;          /* generated block-body entries: dispatched + chained */
	uint64_t dispatch_count; /* ABI/full-dispatch entries only; chains skip this */
	uint32_t pc;
	uint8_t mix;
	uint16_t n_insns;
	uint16_t a64_insns;
	uint16_t vr_state_q_loads;  /* emitted LDR Q reads of architectural VR slots */
	uint16_t vr_state_q_stores; /* emitted STR Q writes of architectural VR slots */
};

struct jit_phase_block {
	uint64_t count;
	uint64_t dispatch_count;
	uint32_t pc;
	uint8_t mix;
	uint16_t n_insns;
	uint16_t a64_insns;
	uint16_t vr_state_q_loads;
	uint16_t vr_state_q_stores;
	uint32_t words[JIT_PROF_WORDS];
};

static inline void jit_phase_copy_block(jit_phase_block *out,
	const jit_prof_slot *slot, const uint32_t words[JIT_PROF_WORDS])
{
	out->count = slot->count;
	out->dispatch_count = slot->dispatch_count;
	out->pc = slot->pc;
	out->mix = slot->mix;
	out->n_insns = slot->n_insns;
	out->a64_insns = slot->a64_insns;
	out->vr_state_q_loads = slot->vr_state_q_loads;
	out->vr_state_q_stores = slot->vr_state_q_stores;
	memcpy(out->words, words, sizeof(out->words));
}

/* Requested rows are semantic landmarks, not another hot-block ranking. Sixty-
 * four bounds configuration and frozen-report size while leaving ample room for
 * the handful of interval/span PCs used by one experiment. Silently retaining
 * the first 64 preserves the historical environment-variable contract. */
enum { JIT_PHASE_REQUEST_MAX = 64 };

struct JitPhaseRequestedState {
	uint32_t pcs[JIT_PHASE_REQUEST_MAX];
	uint32_t count;

	JitPhaseRequestedState() : pcs(), count(0) {}

	void add(uint32_t pc)
	{
		if (pc == 0)
			return;
		for (uint32_t i = 0; i < count; i++)
			if (pcs[i] == pc)
				return;
		if (count < JIT_PHASE_REQUEST_MAX)
			pcs[count++] = pc;
	}

	uint32_t freeze(const jit_prof_slot *slots,
		const uint32_t (*words)[JIT_PROF_WORDS], size_t slot_count,
		jit_phase_block out[JIT_PHASE_REQUEST_MAX]) const
	{
		for (uint32_t r = 0; r < count; r++) {
			/* A missing slot is evidence too: publish its requested PC with zero
			 * metrics instead of leaving bytes from an earlier phase behind. */
			memset(&out[r], 0, sizeof(out[r]));
			out[r].pc = pcs[r];
			for (size_t i = 0; i < slot_count; i++) {
				if (slots[i].pc != pcs[r])
					continue;
				jit_phase_copy_block(&out[r], &slots[i], words[i]);
				break;
			}
		}
		return count;
	}
};

#endif
