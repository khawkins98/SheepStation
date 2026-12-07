/*
 *  test_ns_wp3_trap_latch.cpp - #3116/#3220 NS_WP3=trap-latch state machine tests.
 *
 *  Verifies every invariant of ns_wp3_trap_latch.h:
 *   1. Default off / unlatched: fast_eligible is false for all SDR1 values.
 *   2. Completeness: every single one of the 12 NsWp3TrapLatchBit completion
 *      bits is necessary to seal; missing any single bit refuses sealing.
 *   3. SDR1 scoping & invalidation: fast_eligible matches only the latched
 *      SDR1; note_sdr1(other), invalidate(), and reset_boot() clear the latch
 *      and count invalidations once; re-sealing after re-completion succeeds.
 *   4. Diagnostic interlock: set_blocked() invalidates an active latch and
 *      prevents future sealing even with all 12 bits set.
 *   5. Low-memory word [0] watch: direct big-endian host-pointer check (S1a)
 *      and fallback big-endian word check match ROMBase+0x10000 and ignore
 *      canonical 0xFFC10000 / other guest writes.
 */
#include "ns_wp3_trap_latch.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

static const uint32_t kSdr1A = 0x1fc00003u;
static const uint32_t kSdr1B = 0x1fd00003u;
static const uint32_t kVecA  = 0x00f14700u;
static const uint32_t kVecB  = 0x00f24700u;
static const uint32_t kRomBase = 0x50000000u;

static void mark_all(NsWp3TrapLatchState &s, uint32_t sdr1)
{
	for (unsigned b = 0; b < 12; ++b)
		ns_wp3_trap_latch_mark(s, sdr1, 1u << b);
}

int main()
{
	NsWp3TrapLatchState &g = ns_wp3_trap_latch_state();

	/* 1. Default off / unlatched. */
	CHECK(g.latched_sdr1 == 0);
	CHECK(!ns_wp3_trap_latch_fast_eligible(0));
	CHECK(!ns_wp3_trap_latch_fast_eligible(kSdr1A));

	/* 2. Every single one of the 12 bits is necessary to seal. */
	for (unsigned missing = 0; missing < 12; ++missing) {
		NsWp3TrapLatchState s = {};
		for (unsigned b = 0; b < 12; ++b) {
			if (b != missing)
				ns_wp3_trap_latch_mark(s, kSdr1A, 1u << b);
		}
		CHECK(!ns_wp3_trap_latch_try_seal(s, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(s.latched_sdr1 == 0 && s.seal_count == 0);
		ns_wp3_trap_latch_mark(s, kSdr1A, 1u << missing);
		CHECK(ns_wp3_trap_latch_try_seal(s, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(s.latched_sdr1 == kSdr1A && s.program_vec == kVecA && s.seal_count == 1);
	}

	/* 3. Zero sdr1, zero vector, or mismatched SDR1 cannot seal. */
	{
		NsWp3TrapLatchState s = {};
		mark_all(s, 0);
		CHECK(s.ready_bits == 0);
		mark_all(s, kSdr1A);
		CHECK(!ns_wp3_trap_latch_try_seal(s, 0, kVecA, kRomBase, nullptr));
		CHECK(!ns_wp3_trap_latch_try_seal(s, kSdr1A, 0, kRomBase, nullptr));
		CHECK(!ns_wp3_trap_latch_try_seal(s, kSdr1B, kVecA, kRomBase, nullptr));
		CHECK(s.latched_sdr1 == 0);
	}

	/* 4. Global fast-path eligibility, SDR1 change invalidation, re-seal, and boot reset. */
	{
		g = NsWp3TrapLatchState{};
		mark_all(g, kSdr1A);
		CHECK(ns_wp3_trap_latch_try_seal(g, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(ns_wp3_trap_latch_fast_eligible(kSdr1A));
		CHECK(!ns_wp3_trap_latch_fast_eligible(kSdr1B));
		CHECK(!ns_wp3_trap_latch_fast_eligible(0));

		/* Changing SDR1 via note_sdr1 invalidates and clears ready_bits. */
		ns_wp3_trap_latch_note_sdr1(g, kSdr1B);
		CHECK(!ns_wp3_trap_latch_fast_eligible(kSdr1A));
		CHECK(!ns_wp3_trap_latch_fast_eligible(kSdr1B));
		CHECK(g.ready_bits == 0 && g.program_vec == 0 && g.invalidations == 1);

		/* Re-marking for kSdr1B seals again cleanly. */
		mark_all(g, kSdr1B);
		CHECK(ns_wp3_trap_latch_try_seal(g, kSdr1B, kVecB, kRomBase, nullptr));
		CHECK(ns_wp3_trap_latch_fast_eligible(kSdr1B));
		CHECK(g.seal_count == 2 && g.program_vec == kVecB);

		/* Explicit invalidate increments once; repeated invalidate is idempotent. */
		ns_wp3_trap_latch_invalidate(g);
		CHECK(!ns_wp3_trap_latch_fast_eligible(kSdr1B));
		CHECK(g.invalidations == 2 && g.ready_bits == 0);
		ns_wp3_trap_latch_invalidate(g);
		CHECK(g.invalidations == 2);

		/* Boot reset clears active_sdr1 as well. */
		mark_all(g, kSdr1A);
		CHECK(ns_wp3_trap_latch_try_seal(g, kSdr1A, kVecA, kRomBase, nullptr));
		ns_wp3_trap_latch_reset_boot(g);
		CHECK(g.latched_sdr1 == 0 && g.active_sdr1 == 0 && g.invalidations == 3);
	}

	/* 5. Diagnostic interlock blocks sealing and invalidates any active latch. */
	{
		NsWp3TrapLatchState s = {};
		mark_all(s, kSdr1A);
		CHECK(ns_wp3_trap_latch_try_seal(s, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(s.latched_sdr1 == kSdr1A);
		ns_wp3_trap_latch_set_blocked(s, "NS_M18_DBAT_INJECT");
		CHECK(s.blocked && s.latched_sdr1 == 0 && s.invalidations == 1);
		CHECK(s.blocked_reason != nullptr && strcmp(s.blocked_reason, "NS_M18_DBAT_INJECT") == 0);
		mark_all(s, kSdr1A);
		CHECK(!ns_wp3_trap_latch_try_seal(s, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(s.latched_sdr1 == 0);
	}

	/* 6. Low-memory word [0] watch: direct S1a big-endian pointer + fallback path. */
	{
		NsWp3TrapLatchState s = {};
		uint32_t lowmem_word_be = ns_wp3_trap_bswap32(0xFFC10000u);
		mark_all(s, kSdr1A);
		CHECK(ns_wp3_trap_latch_try_seal(s, kSdr1A, kVecA, kRomBase, &lowmem_word_be));
		/* Direct pointer holds canonical 0xFFC10000: not ROM value (fallback ignored). */
		CHECK(!ns_wp3_trap_latch_lowmem0_is_rom(s, ns_wp3_trap_bswap32(0x50010000u)));
		/* Guest ROM producer writes ROMBase+0x10000 (big-endian 50 01 00 00). */
		lowmem_word_be = ns_wp3_trap_bswap32(0x50010000u);
		CHECK(ns_wp3_trap_latch_lowmem0_is_rom(s, 0u));
		/* Any other guest value (e.g. reset SSP 0x00100000) does not match. */
		lowmem_word_be = ns_wp3_trap_bswap32(0x00100000u);
		CHECK(!ns_wp3_trap_latch_lowmem0_is_rom(s, 0u));

		/* Fallback path (lowmem0_host == nullptr). */
		NsWp3TrapLatchState sf = {};
		mark_all(sf, kSdr1A);
		CHECK(ns_wp3_trap_latch_try_seal(sf, kSdr1A, kVecA, kRomBase, nullptr));
		CHECK(!ns_wp3_trap_latch_lowmem0_is_rom(sf, ns_wp3_trap_bswap32(0xFFC10000u)));
		CHECK(ns_wp3_trap_latch_lowmem0_is_rom(sf, ns_wp3_trap_bswap32(0x50010000u)));
		CHECK(!ns_wp3_trap_latch_lowmem0_is_rom(sf, ns_wp3_trap_bswap32(0x00100000u)));
	}

	if (g_fail) {
		fprintf(stderr, "test_ns_wp3_trap_latch: FAIL\n");
		return 1;
	}
	printf("test_ns_wp3_trap_latch: PASS\n");
	return 0;
}
