/*
 * Standalone unit tests for classic_watch.h (10 s masked-DEC hang watchdog).
 */

#include "classic_watch.h"

#include <cassert>
#include <cstdio>

static void test_cadence_and_10s_threshold_with_recovery()
{
	ClassicWatchState w = {};
	bool changed = false;
	uint64_t t = 1000000000ull; /* 1.0 s */

	/* Initial sample arms stuck_start_ns = 1.0 s. */
	assert(!classic_watch_sample(&w, t, true, &changed));
	assert(!changed);
	assert(w.stuck_start_ns == t);

	/* < 250 ms cadence is ignored even if unmasked briefly. */
	assert(!classic_watch_sample(&w, t + 100000000ull, false, &changed));
	assert(!changed);
	assert(w.stuck_start_ns == t);

	/* Step at 250 ms cadence up to 9.75 s elapsed: must NOT trigger. */
	for (int step = 1; step <= 39; ++step) {
		const uint64_t now = t + (uint64_t)step * 250000000ull;
		assert(!classic_watch_sample(&w, now, true, &changed));
		assert(!changed);
	}
	/* 9.9 s boundary (150 ms after 9.75 s, ignored; also test 9.9 s directly). */
	ClassicWatchState w99 = {};
	assert(!classic_watch_sample(&w99, 1000000000ull, true, &changed));
	for (uint64_t now = 1250000000ull; now <= 10750000000ull; now += 250000000ull) {
		assert(!classic_watch_sample(&w99, now, true, &changed));
		assert(!changed);
	}
	/* Advance 150 ms to 9.9 s: still below 250 ms cadence and < 10 s. */
	assert(!classic_watch_sample(&w99, 10900000000ull, true, &changed));
	assert(!changed);

	/* At 10.0 s elapsed (step 40), transitions hanging false -> true. */
	assert(classic_watch_sample(&w, t + 10000000000ull, true, &changed));
	assert(changed);
	assert(w.hanging);

	/* Subsequent samples while still hung keep hanging=true, changed=false. */
	assert(classic_watch_sample(&w, t + 10250000000ull, true, &changed));
	assert(!changed);

	/* Immediate recovery when masked_dec clears (even < 250 ms after last sample). */
	assert(!classic_watch_sample(&w, t + 10300000000ull, false, &changed));
	assert(changed);
	assert(!w.hanging);
}

static void test_sleep_gap_over_1s_resets_accumulator()
{
	ClassicWatchState w = {};
	bool changed = false;
	uint64_t now = 1000000000ull;

	assert(!classic_watch_sample(&w, now, true, &changed));
	for (int i = 0; i < 36; ++i) { /* +9.0 s */
		now += 250000000ull;
		assert(!classic_watch_sample(&w, now, true, &changed));
		assert(!changed);
	}
	assert(w.stuck_start_ns == 1000000000ull);

	/* Jump by 1.5 s (> 1 s CLOCK_MONOTONIC host-sleep / debugger gap): resets accumulator. */
	now += 1500000000ull;
	assert(!classic_watch_sample(&w, now, true, &changed));
	assert(!changed);
	assert(w.stuck_start_ns == 0);
	assert(!w.hanging);

	/* Needs another full 10 s after resume to trigger. */
	now += 250000000ull;
	assert(!classic_watch_sample(&w, now, true, &changed));
	assert(w.stuck_start_ns == now);
	for (int i = 0; i < 39; ++i) {
		now += 250000000ull;
		assert(!classic_watch_sample(&w, now, true, &changed));
		assert(!changed);
	}
	now += 250000000ull;
	assert(classic_watch_sample(&w, now, true, &changed));
	assert(changed);
}

static void test_delivered_latch_blocks_and_clears()
{
	ClassicWatchState w = {};
	bool changed = false;
	uint64_t now = 1000000000ull;

	assert(!classic_watch_sample(&w, now, true, &changed));
	for (int i = 0; i < 38; ++i) { /* +9.5 s */
		now += 250000000ull;
		assert(!classic_watch_sample(&w, now, true, &changed));
	}

	/* A DEC delivery clears the stuck accumulator on the next sample. */
	classic_watch_note_dec_delivered(&w);
	now += 250000000ull; /* 9.75 s */
	assert(!classic_watch_sample(&w, now, true, &changed));
	assert(!changed);
	assert(w.stuck_start_ns == 0);
	assert(!w.delivered_latch);

	/* Even if masked again immediately, must wait full 10 s from new start. */
	for (int i = 0; i < 40; ++i) {
		now += 250000000ull;
		assert(!classic_watch_sample(&w, now, true, &changed));
	}
	now += 250000000ull;
	assert(classic_watch_sample(&w, now, true, &changed));
	assert(changed);

	/* When hanging, delivered_latch clears immediately even < 250 ms. */
	classic_watch_note_dec_delivered(&w);
	assert(!classic_watch_sample(&w, now + 10000000ull, true, &changed));
	assert(changed);
	assert(!w.hanging);

	/* Explicit reset returns true iff hanging was active. */
	assert(!classic_watch_reset(&w));
	w.hanging = true;
	assert(classic_watch_reset(&w));
	assert(!w.hanging);
	assert(w.last_sample_ns == 0);
	assert(w.stuck_start_ns == 0);
}

int main()
{
	test_cadence_and_10s_threshold_with_recovery();
	test_sleep_gap_over_1s_resets_accumulator();
	test_delivered_latch_blocks_and_clears();
	printf("test_classic_watch: PASS\n");
	return 0;
}
