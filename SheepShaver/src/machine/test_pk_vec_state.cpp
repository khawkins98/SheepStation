/*
 * test_pk_vec_state.cpp - Standalone unit tests for New Classic AltiVec
 * context save/restore state (#2851).
 */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "pk_vec_state.h"

static void fill_pattern(uint64_t vr[32][2], uint64_t seed)
{
	for (int i = 0; i < 32; i++) {
		vr[i][0] = seed ^ ((uint64_t)(i + 1) * 0x0102030405060708ull);
		vr[i][1] = (~seed) ^ ((uint64_t)(i + 33) * 0x1112131415161718ull);
	}
}

static bool vr_all_zero(const uint64_t vr[32][2])
{
	for (int i = 0; i < 32; i++) {
		if (vr[i][0] != 0 || vr[i][1] != 0)
			return false;
	}
	return true;
}

static void test_env_parse()
{
	assert(pk_vec_save_env_enabled(NULL));
	assert(pk_vec_save_env_enabled(""));
	assert(pk_vec_save_env_enabled("1"));
	assert(pk_vec_save_env_enabled("yes"));
	assert(!pk_vec_save_env_enabled("0"));
}

static void test_cb_isolation_and_miss_zeroing()
{
	const uint32_t ecb = 0x68fff100u;
	const uint32_t cb1 = 0x01001000u;
	const uint32_t cb2 = 0x01002000u;

	PkCbVecStore store;
	PkVecStats stats = {};

	uint64_t live_vr[32][2];
	uint64_t expect_ecb[32][2];
	uint64_t expect_cb1[32][2];
	uint32_t vscr = 0, vrsave = 0;

	fill_pattern(expect_ecb, 0x1111222233334444ull);
	std::memcpy(live_vr, expect_ecb, sizeof live_vr);
	store.save(ecb, ecb, ecb, live_vr, 0x00010000u, 0x80000001u, &stats);
	assert(stats.cb_saves == 1);
	assert(stats.nonzero_vrsave == 1);
	assert(stats.nonzero_vr == 1);

	/* First load of a brand-new CB must zero live vector state (no leak). */
	assert(!store.load(cb1, live_vr, &vscr, &vrsave, &stats));
	assert(vr_all_zero(live_vr));
	assert(vscr == 0 && vrsave == 0);
	assert(stats.cb_misses == 1);

	/* cb1 writes distinct vector state, gets preempted back to ecb. */
	fill_pattern(expect_cb1, 0xabcdef0123456789ull);
	std::memcpy(live_vr, expect_cb1, sizeof live_vr);
	store.save(cb1, ecb, cb1, live_vr, 0x00000001u, 0x00ff00ffu, &stats);
	assert(store.load(ecb, live_vr, &vscr, &vrsave, &stats));
	assert(std::memcmp(live_vr, expect_ecb, sizeof live_vr) == 0);
	assert(vscr == 0x00010000u && vrsave == 0x80000001u);

	/* Resuming cb1 restores cb1's exact v0-v31, vscr, vrsave. */
	assert(store.load(cb1, live_vr, &vscr, &vrsave, &stats));
	assert(std::memcmp(live_vr, expect_cb1, sizeof live_vr) == 0);
	assert(vscr == 0x00000001u && vrsave == 0x00ff00ffu);

	/* Unseen cb2 also gets clean zero state, not cb1's registers. */
	assert(!store.load(cb2, live_vr, &vscr, &vrsave, &stats));
	assert(vr_all_zero(live_vr));
	assert(vscr == 0 && vrsave == 0);
	assert(stats.cb_saves == 2);
	assert(stats.cb_restores == 2);
	assert(stats.cb_misses == 2);
}

static void test_cb_bounded_eviction_preserves_active_and_ecb()
{
	const uint32_t ecb = 0x68fff100u;
	const uint32_t active = 0x02000000u;
	PkCbVecStore store(3);
	PkVecStats stats = {};
	uint64_t zero_vr[32][2] = {};

	store.save(ecb, ecb, ecb, zero_vr, 0, 0, &stats);
	store.save(0x01000000u, ecb, active, zero_vr, 0, 0, &stats);
	store.save(active, ecb, active, zero_vr, 0, 0, &stats);
	assert(store.size() == 3);

	/* Inserting a 4th distinct CB evicts the inactive entry (0x01000000),
	 * keeping ecb, active, and the newly saved CB. */
	store.save(0x03000000u, ecb, active, zero_vr, 0, 0, &stats);
	assert(store.size() == 3);
	assert(stats.cb_evictions == 1);
	assert(store.contains(ecb));
	assert(store.contains(active));
	assert(store.contains(0x03000000u));
	assert(!store.contains(0x01000000u));

	/* Zero-only saves must not increment nonzero_vrsave or nonzero_vr. */
	assert(stats.nonzero_vrsave == 0);
	assert(stats.nonzero_vr == 0);
}

static void test_task_save_restore_roundtrip()
{
	PkVecState blue = {}, mp = {};
	PkVecStats stats = {};
	uint64_t live_vr[32][2], expect_blue[32][2], expect_mp[32][2];
	uint32_t vscr = 0, vrsave = 0;

	fill_pattern(expect_blue, 0x0123456789abcdefull);
	fill_pattern(expect_mp, 0xfedcba9876543210ull);

	pk_vec_capture_raw(blue, expect_blue, 0x00010001u, 0xffffffffu, &stats);
	pk_vec_capture_raw(mp, expect_mp, 0x00000000u, 0x00000000u, &stats);
	assert(stats.nonzero_vrsave == 1);
	assert(stats.nonzero_vr == 2);

	pk_vec_restore_raw(blue, live_vr, &vscr, &vrsave);
	assert(std::memcmp(live_vr, expect_blue, sizeof live_vr) == 0);
	assert(vscr == 0x00010001u && vrsave == 0xffffffffu);

	pk_vec_restore_raw(mp, live_vr, &vscr, &vrsave);
	assert(std::memcmp(live_vr, expect_mp, sizeof live_vr) == 0);
	assert(vscr == 0 && vrsave == 0);
}

int main()
{
	test_env_parse();
	test_cb_isolation_and_miss_zeroing();
	test_cb_bounded_eviction_preserves_active_and_ecb();
	test_task_save_restore_roundtrip();
	std::printf("test_pk_vec_state: PASS\n");
	return 0;
}
