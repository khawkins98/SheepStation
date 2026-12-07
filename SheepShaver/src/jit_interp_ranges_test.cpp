#include "jit_interp_ranges.h"

#include <assert.h>
#include <initializer_list>
#include <stdio.h>

static void require_invalid(const char *text)
{
	JitInterpRanges set = {{{1, 2}}, 1};
	const char *error_at = NULL;
	assert(!jit_interp_ranges_parse(text, &set, &error_at));
	assert(error_at != NULL);
	assert(set.count == 0);
}

int main()
{
	JitInterpRanges set = {};
	const char *error_at = NULL;
	assert(jit_interp_ranges_parse("1ee00000-1ee20000", &set, &error_at));
	assert(error_at == NULL && set.count == 1);
	assert(jit_interp_ranges_contains(set, 0x1ee00000));
	assert(jit_interp_ranges_contains(set, 0x1ee1fffc));
	assert(!jit_interp_ranges_contains(set, 0x1ee20000));

	assert(jit_interp_ranges_parse(
		"1ee00000-1ee20000,14fc8378-14fc8380", &set, &error_at));
	assert(set.count == 2);
	assert(jit_interp_ranges_contains(set, 0x1ee05b38));
	assert(jit_interp_ranges_contains(set, 0x14fc8378));
	assert(!jit_interp_ranges_contains(set, 0x14fc8380));

	assert(jit_interp_ranges_parse(
		"0x1000-0x2000,3000-4000,5000-6000,7000-8000", &set, &error_at));
	assert(set.count == JIT_INTERP_RANGE_MAX);

	for (const char *bad : {
		"", "1ee00000", "1ee00000-", "-1ee20000", "1ee20000-1ee00000",
		"1ee00000-1ee20000,", "1ee00000-1ee20000,bogus",
		"1ee00000-1ee20000 trailing", "100000000-100000004",
		"1000-2000,3000-4000,5000-6000,7000-8000,9000-a000"
	})
		require_invalid(bad);

	puts("jit-interp-ranges: PASS");
	return 0;
}
