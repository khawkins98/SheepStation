#ifndef NEWSHEEP_JIT_PHASE_SPAN_STATE_H
#define NEWSHEEP_JIT_PHASE_SPAN_STATE_H

#include <stdint.h>
#include <string.h>

enum { JIT_PHASE_SPAN_STACK_MAX = 32, JIT_PHASE_SPAN_ARG_COUNT = 7 };

/* Inclusive host-monotonic ownership state for one configured ENTRY/RETURN
 * pair. Nanoseconds are supplied by the production wrapper so this policy is
 * deterministic and callable without a clock or emulator. The 32-frame stack
 * is deliberately bounded: deeper entries remain in depth accounting but are
 * reported overflowed and never assigned an invented duration. */
struct JitPhaseSpanState {
	uint64_t starts[JIT_PHASE_SPAN_STACK_MAX];
	uint64_t ordinals[JIT_PHASE_SPAN_STACK_MAX];
	uint32_t gprs[JIT_PHASE_SPAN_STACK_MAX][JIT_PHASE_SPAN_ARG_COUNT];
	uint32_t depth;
	uint64_t total_ns;
	uint64_t min_ns;
	uint64_t max_ns;
	uint64_t entries;
	uint64_t completed;
	uint64_t unmatched_returns;
	uint64_t nested_entries;
	uint64_t stack_overflow;
	uint64_t union_start_ns;
	uint64_t union_ns;
	uint32_t clipped_start_depth;
	uint32_t clipped_end_depth;
	uint64_t max_entry_ordinal;
	uint32_t max_entry_gprs[JIT_PHASE_SPAN_ARG_COUNT];

	JitPhaseSpanState() { memset(this, 0, sizeof(*this)); }

	void observe_before_start(bool entry, const uint32_t args[JIT_PHASE_SPAN_ARG_COUNT])
	{
		if (entry) {
			if (depth < JIT_PHASE_SPAN_STACK_MAX) {
				ordinals[depth] = 0;
				memcpy(gprs[depth], args, sizeof(gprs[depth]));
			}
			depth++;
		} else if (depth != 0) {
			depth--;
		}
	}

	void begin(uint64_t now_ns)
	{
		total_ns = 0;
		min_ns = UINT64_MAX;
		max_ns = 0;
		entries = 0;
		completed = 0;
		unmatched_returns = 0;
		nested_entries = 0;
		stack_overflow = 0;
		max_entry_ordinal = 0;
		memset(max_entry_gprs, 0, sizeof(max_entry_gprs));
		clipped_start_depth = depth;
		clipped_end_depth = 0;
		union_ns = 0;
		if (depth != 0)
			union_start_ns = now_ns;
		for (uint32_t i = 0; i < depth && i < JIT_PHASE_SPAN_STACK_MAX; i++)
			starts[i] = now_ns;
	}

	void end(uint64_t now_ns)
	{
		clipped_end_depth = depth;
		if (depth != 0 && now_ns > union_start_ns)
			union_ns += now_ns - union_start_ns;
	}

	void enter(uint64_t now_ns, const uint32_t args[JIT_PHASE_SPAN_ARG_COUNT])
	{
		if (depth == 0)
			union_start_ns = now_ns;
		else
			nested_entries++;
		entries++;
		if (depth < JIT_PHASE_SPAN_STACK_MAX) {
			starts[depth] = now_ns;
			ordinals[depth] = entries;
			memcpy(gprs[depth], args, sizeof(gprs[depth]));
		} else {
			stack_overflow++;
		}
		depth++;
	}

	void leave(uint64_t now_ns)
	{
		if (depth == 0) {
			unmatched_returns++;
			return;
		}
		depth--;
		if (depth >= JIT_PHASE_SPAN_STACK_MAX)
			return;
		const uint64_t ns = now_ns > starts[depth] ? now_ns - starts[depth] : 0;
		total_ns += ns;
		if (ns < min_ns) min_ns = ns;
		if (ns > max_ns) {
			max_ns = ns;
			max_entry_ordinal = ordinals[depth];
			memcpy(max_entry_gprs, gprs[depth], sizeof(max_entry_gprs));
		}
		completed++;
		if (depth == 0 && now_ns > union_start_ns)
			union_ns += now_ns - union_start_ns;
	}
};

#endif
