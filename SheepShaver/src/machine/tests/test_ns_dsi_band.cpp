/*
 *  test_ns_dsi_band.cpp -- [DSI-BAND] band classification and first-N-distinct tables.
 *  ZERO RULE: each "not counted here" case is paired with a positive case on the same
 *  boundary, so a classifier that answers one band by construction fails.
 */
#include <stdio.h>
#include <assert.h>
#include "ns_dsi_band.h"

static int checks = 0;
#define CHECK(x) do { assert(x); ++checks; } while (0)

int main(void)
{
	const uint32_t ram = 0x10000000u;
	/* RAM boundary. */
	CHECK(ns_dsi_band_classify(0x0fffffffu, ram, false, 0, 0) == NS_DSI_BAND_RAM);
	CHECK(ns_dsi_band_classify(0x10000000u, ram, false, 0, 0) == NS_DSI_BAND_OTHER);
	CHECK(ns_dsi_band_classify(0x10000080u, ram, true, 0, 0) == NS_DSI_BAND_OTHER);
	/* Shadow window only post-publish and only when installed. */
	CHECK(ns_dsi_band_classify(0x30000000u, ram, true, 0x30000000u, 0x1000u) == NS_DSI_BAND_SHADOW);
	CHECK(ns_dsi_band_classify(0x30000fffu, ram, true, 0x30000000u, 0x1000u) == NS_DSI_BAND_SHADOW);
	CHECK(ns_dsi_band_classify(0x30001000u, ram, true, 0x30000000u, 0x1000u) == NS_DSI_BAND_OTHER);
	CHECK(ns_dsi_band_classify(0x2fffffffu, ram, true, 0x30000000u, 0x1000u) == NS_DSI_BAND_OTHER);
	CHECK(ns_dsi_band_classify(0x30000000u, ram, false, 0x30000000u, 0x1000u) == NS_DSI_BAND_OTHER);
	CHECK(ns_dsi_band_classify(0x30000000u, ram, true, 0x30000000u, 0u) == NS_DSI_BAND_OTHER);
	/* Shadow overlapping RAM wins. */
	CHECK(ns_dsi_band_classify(0x00100000u, ram, true, 0x00100000u, 0x1000u) == NS_DSI_BAND_SHADOW);
	CHECK(ns_dsi_band_classify(0x00100000u, ram, false, 0x00100000u, 0x1000u) == NS_DSI_BAND_RAM);

	/* Tables: repeats counted, first-distinct order kept, overflow counted not dropped. */
	enum { CAP = 4 };
	uint32_t keys[CAP] = {0}; uint64_t ns[CAP] = {0}; uint64_t overflow = 0;
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x10000000u);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x10000000u);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x00000000u);   /* key 0 is a real key */
	CHECK(keys[0] == 0x10000000u && ns[0] == 2);
	CHECK(keys[1] == 0x00000000u && ns[1] == 1);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x00000000u);
	CHECK(ns[1] == 2 && overflow == 0);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x1u);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x2u);
	CHECK(overflow == 0 && ns[3] == 1);
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x3u);          /* new key, table full */
	ns_dsi_top_bump(keys, ns, CAP, &overflow, 0x10000000u);   /* existing key still counts */
	CHECK(overflow == 1 && ns[0] == 3);

	printf("test_ns_dsi_band: PASS (%d checks)\n", checks);
	return 0;
}
