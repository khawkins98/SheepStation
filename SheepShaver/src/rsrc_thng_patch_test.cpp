// Offline unit test for rsrc_thng_patch.h (#1897). Build/run: make -C SheepShaver rsrc-thng-patch-test
#include "rsrc_thng_patch.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace rsrc_thng;

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }

int main()
{
	uint8_t t[96];
	// 1. A sing sound component with a platform-specific sifter: patched, two sifters.
	memset(t, 0, sizeof(t));
	put32(t, 0x73646576u); put32(t + 4, 0x73696e67u);
	put32(t + kResType, 0x70726f63u); put16(t + kResID, (uint16_t)-16000);
	put32(t + kPFCount, 1); put32(t + kPFResType, 0x70726f63u); put16(t + kPFResID, (uint16_t)-16001);
	Result r = patch(t, sizeof(t));
	assert(r.patched && r.sifters == 2);
	assert(memcmp(t + 4, "awgc", 4) == 0);
	assert(r.sifter[0].type == 0x70726f63u && r.sifter[0].id == -16000);
	assert(r.sifter[1].id == -16001);
	// 2. No platform list: one sifter.
	put32(t + 4, 0x73696e67u); put32(t + kPFCount, 0);
	r = patch(t, sizeof(t));
	assert(r.patched && r.sifters == 1);
	// 3. Not a sing sound component: untouched.
	put32(t + 4, 0x6d697865u);
	r = patch(t, sizeof(t));
	assert(!r.patched && r.sifters == 0 && memcmp(t + 4, "mixe", 4) == 0);
	// 4. Too short to hold the platform fields: untouched, no read past size.
	put32(t + 4, 0x73696e67u);
	r = patch(t, kMinSize - 1);
	assert(!r.patched && memcmp(t + 4, "sing", 4) == 0);
	// 5. Null pointer: no-op.
	assert(!patch(nullptr, 100).patched);
	printf("rsrc_thng_patch_test: PASS\n");
	return 0;
}
