#ifndef NEWSHEEP_JIT_INTERP_RANGES_H
#define NEWSHEEP_JIT_INTERP_RANGES_H

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

enum { JIT_INTERP_RANGE_MAX = 4 };

struct JitInterpRange {
	uint32_t lo;
	uint32_t hi;
};

struct JitInterpRanges {
	JitInterpRange ranges[JIT_INTERP_RANGE_MAX];
	unsigned count;
};

/* Parse the diagnostic's complete value before admitting any interval. A
 * partially valid list would make a typo look like a successful discriminator,
 * while the fixed cap keeps the compile-path membership check predictably small. */
static inline bool jit_interp_ranges_parse(const char *text, JitInterpRanges *out,
	const char **error_at)
{
	JitInterpRanges parsed = {};
	const char *p = text;
	*out = parsed;
	if (error_at)
		*error_at = text;
	if (!text || !*text)
		return false;

	while (*p) {
		if (parsed.count == JIT_INTERP_RANGE_MAX) {
			if (error_at) *error_at = p;
			return false;
		}
		const char *range_start = p;
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
		      (*p >= 'A' && *p <= 'F'))) {
			if (error_at) *error_at = p;
			return false;
		}
		errno = 0;
		char *tail = NULL;
		const unsigned long lo = strtoul(p, &tail, 16);
		if (errno == ERANGE || tail == p || lo > UINT32_MAX || *tail != '-') {
			if (error_at) *error_at = range_start;
			return false;
		}

		p = tail + 1;
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
		      (*p >= 'A' && *p <= 'F'))) {
			if (error_at) *error_at = range_start;
			return false;
		}
		errno = 0;
		const unsigned long hi = strtoul(p, &tail, 16);
		if (errno == ERANGE || tail == p || hi > UINT32_MAX || lo >= hi ||
		    (*tail != '\0' && *tail != ',')) {
			if (error_at) *error_at = range_start;
			return false;
		}

		parsed.ranges[parsed.count].lo = (uint32_t)lo;
		parsed.ranges[parsed.count].hi = (uint32_t)hi;
		parsed.count++;
		if (*tail == '\0')
			break;
		p = tail + 1;
		if (!*p) {
			if (error_at) *error_at = tail;
			return false;
		}
	}

	*out = parsed;
	if (error_at)
		*error_at = NULL;
	return true;
}

static inline bool jit_interp_ranges_contains(const JitInterpRanges &set, uint32_t pc)
{
	for (unsigned i = 0; i < set.count; i++) {
		if (pc >= set.ranges[i].lo && pc < set.ranges[i].hi)
			return true;
	}
	return false;
}

#endif
