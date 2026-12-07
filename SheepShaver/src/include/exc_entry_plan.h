#ifndef EXC_ENTRY_PLAN_H
#define EXC_ENTRY_PLAN_H

#include "exc_core.h"

// The caller has already admitted delivery, resolved the handler and composed
// SRR0/1 (including the SC successor or fault restart PC). Optional writes are
// explicit because zero and same-value writes are valid.
struct ExcEntryPlan {
	enum Write : unsigned {
		SaveSprg1 = 1u << 0,
		SaveSprg2 = 1u << 1,
		WriteDarDsisr = 1u << 2,
		WriteStubR1Lr = 1u << 3,
	};

	explicit ExcEntryPlan(ExcTransition entry, unsigned writes = 0)
		: entry(entry), writes(writes) {}

	static ExcEntryPlan with_sprg_save(ExcTransition entry, uint32_t r1, uint32_t lr)
	{
		ExcEntryPlan plan(entry, SaveSprg1 | SaveSprg2);
		plan.sprg1 = r1;
		plan.sprg2 = lr;
		return plan;
	}

	ExcTransition entry;
	unsigned writes;
	uint32_t sprg1 = 0;
	uint32_t sprg2 = 0;
	uint32_t dar = 0;
	uint32_t dsisr = 0;
	uint32_t r1 = 0;
	uint32_t lr = 0;
};

#endif
