#include "jit_invalidation_profile.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main()
{
	const uint64_t ram_lo = 0x10000000ull;
	const uint64_t ram_hi = 0x18000000ull;
	JitInvalidationProfile profile;

	/* Armed-zero reporting is owned by the caller, but the callable state must
	 * distinguish a live empty observer from invented positive-control data. */
	JitInvalidationProfileSnapshot s = profile.snapshot();
	assert(s.ranges == 0 && s.arena_hits == 0 && s.arena_pages == 0);
	assert(s.ram_hits == 0 && s.first_ram_start == 0 && s.first_ram_end == 0);
	char report[512];
	profile.format_report(report, sizeof(report), ram_lo, ram_hi);
	assert(strcmp(report,
	       "[JIT-INVALIDATION-PROFILE] ranges=0 bytes=0 "
	       "arena=[68000000..68100000) hits=0 pages=0 bytes=0 "
	       "ram=[10000000..18000000) hits=0 bytes=0 first_ram=none\n") == 0);

	profile.record(0x0ffffff0ull, 0x10000020ull, ram_lo, ram_hi);
	profile.record(0x68000ff0ull, 0x68002010ull, ram_lo, ram_hi);
	profile.record(0x68001ff0ull, 0x68002020ull, ram_lo, ram_hi);
	profile.record(0x2000ull, 0x2000ull, ram_lo, ram_hi); /* empty: ignored */
	s = profile.snapshot();
	assert(s.ranges == 3 && s.bytes == 0x1080ull);
	assert(s.ram_hits == 1 && s.ram_bytes == 0x20ull);
	assert(s.first_ram_start == 0x0ffffff0ull && s.first_ram_end == 0x10000020ull);
	assert(s.arena_hits == 2 && s.arena_bytes == 0x1050ull);
	assert(s.arena_pages == 3); /* pages 0, 1 and 2; overlap must not double-count page 1 */
	profile.format_report(report, sizeof(report), ram_lo, ram_hi);
	assert(strcmp(report,
	       "[JIT-INVALIDATION-PROFILE] ranges=3 bytes=4224 "
	       "arena=[68000000..68100000) hits=2 pages=3 bytes=4176 "
	       "ram=[10000000..18000000) hits=1 bytes=32 "
	       "first_ram=[0ffffff0..10000020)\n") == 0);

	profile.reset();
	s = profile.snapshot();
	assert(s.ranges == 0 && s.bytes == 0);
	assert(s.arena_hits == 0 && s.arena_bytes == 0 && s.arena_pages == 0);
	assert(s.ram_hits == 0 && s.ram_bytes == 0);
	assert(s.first_ram_start == 0 && s.first_ram_end == 0);
	puts("jit-invalidation-profile: PASS");
	return 0;
}
