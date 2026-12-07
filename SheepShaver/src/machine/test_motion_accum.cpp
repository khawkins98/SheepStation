/*
 *  test_motion_accum.cpp - Unit tests for MotionAccumulator.
 *
 *  The unit exists because SDL3 reports relative mouse motion as FLOAT
 *  (SDL_MouseMotionEvent::xrel), while the ADB mouse sink takes int. Truncating
 *  each event independently discards its fraction forever, so a stream of
 *  sub-pixel deltas -- what a trackpad or a high-report-rate mouse produces --
 *  delivers close to nothing and the guest cursor never catches up.
 *  (SDL2's xrel was Sint16, so this could not happen before the SDL3 port.)
 *
 *  The contract under test: no motion is lost. Whatever is truncated off one
 *  event must be carried into the next.
 */
#include "../../../shared/include/motion_accumulator.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// A long stream of sub-pixel deltas must deliver its true total, not zero.
// This is the actual reported bug: slow movement produced almost no travel.
static void test_subpixel_stream_delivers_full_travel(void)
{
	MotionAccumulator acc;
	int total = 0;
	for (int i = 0; i < 100; i++)
		total += acc.accumulate(0.4f);

	// True travel is 40.0; at most the un-flushed residue (<1) may be missing.
	CHECK(total >= 39 && total <= 40);
}

// Truncation must not bias against either direction: a drag left must travel
// as far as the same drag right. (A floor()-based carry would fail this.)
static void test_sign_symmetry(void)
{
	MotionAccumulator pos, neg;
	int p = 0, n = 0;
	for (int i = 0; i < 100; i++) {
		p += pos.accumulate(0.3f);
		n += neg.accumulate(-0.3f);
	}
	CHECK(p == -n);
}

// Whole-pixel deltas must pass through untouched and immediately -- the
// accumulator must not add latency to normal motion.
static void test_whole_pixels_pass_through_immediately(void)
{
	MotionAccumulator acc;
	CHECK(acc.accumulate(5.0f) == 5);
	CHECK(acc.accumulate(-3.0f) == -3);
	CHECK(acc.accumulate(0.0f) == 0);
}

// Residue is bounded: it is a fraction, never an unbounded backlog. A drifting
// residue would show up as the cursor lurching long after the host stopped.
static void test_residue_stays_bounded(void)
{
	MotionAccumulator acc;
	double emitted = 0.0, fed = 0.0;
	// Deterministic pseudo-random-ish mix of sub- and supra-pixel deltas.
	for (int i = 0; i < 5000; i++) {
		float d = (float)(((i * 37) % 71) - 35) / 7.0f;
		fed += d;
		emitted += acc.accumulate(d);
		CHECK(fabs(fed - emitted) < 1.0);
	}
}

// Absolute path length is not the accumulator's contract: opposite sub-pixel
// moves can correctly cancel without emitting a pixel. The cumulative position
// error must nevertheless stay below one pixel through every reversal.
static void test_reversals_preserve_position_error(void)
{
	MotionAccumulator acc;
	double fed = 0.0, emitted = 0.0;
	const float deltas[] = { 0.6f, -0.6f, -0.7f, 0.2f, 1.4f, -1.1f,
	                         0.8f, -0.3f, -0.9f, 1.7f };
	for (size_t i = 0; i < sizeof(deltas) / sizeof(deltas[0]); i++) {
		fed += deltas[i];
		emitted += acc.accumulate(deltas[i]);
		CHECK(fabs(fed - emitted) < 1.0);
	}
}

// reset() drops the residue. Wired to grab/ungrab and video-mode changes so a
// stale fraction (or a fraction measured at a stale scale) cannot leak across.
static void test_reset_clears_residue(void)
{
	MotionAccumulator acc;
	acc.accumulate(0.9f);			// 0 delivered, 0.9 residue
	acc.reset();
	CHECK(acc.accumulate(0.9f) == 0);	// would be 1 if residue had survived
}

// A hostile or degenerate event must not poison the accumulator permanently.
// NaN residue would silently kill all subsequent motion.
static void test_non_finite_input_is_ignored(void)
{
	MotionAccumulator acc;
	CHECK(acc.accumulate((float)NAN) == 0);
	CHECK(acc.accumulate((float)INFINITY) == 0);
	CHECK(acc.accumulate((float)-INFINITY) == 0);
	// Still usable afterwards.
	CHECK(acc.accumulate(3.0f) == 3);
}

// An absurd magnitude is clamped rather than overflowing int.
static void test_huge_input_is_clamped(void)
{
	MotionAccumulator acc;
	int v = acc.accumulate(1.0e30f);
	CHECK(v > 0 && v <= MOTION_ACCUM_MAX_DELTA);
	CHECK(acc.accumulate(2.0f) == 2);	// still usable
}

int main(void)
{
	test_subpixel_stream_delivers_full_travel();
	test_sign_symmetry();
	test_whole_pixels_pass_through_immediately();
	test_residue_stays_bounded();
	test_reversals_preserve_position_error();
	test_reset_clears_residue();
	test_non_finite_input_is_ignored();
	test_huge_input_is_clamped();

	printf("test_motion_accum: %d checks passed\n", n_pass);
	return 0;
}
