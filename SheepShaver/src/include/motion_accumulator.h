/*
 *  motion_accumulator.h - sub-pixel-preserving accumulator for relative motion.
 *
 *  WHY THIS EXISTS
 *
 *  SDL3 reports relative mouse motion as FLOAT (SDL_MouseMotionEvent::xrel),
 *  but the ADB mouse sink -- ADBMouseMoved(int, int) -- takes int. Handing the
 *  float straight to it truncates each event independently and discards the
 *  fraction forever. A stream of sub-pixel deltas (what a trackpad or a
 *  high-report-rate mouse produces, especially during slow movement) then
 *  delivers close to nothing: the guest cursor crawls and, because the lost
 *  motion is gone rather than deferred, never catches up once the host stops.
 *
 *  SDL2's xrel was Sint16, so there was no fraction to lose and no need for
 *  this unit; the defect arrived with the SDL3 port.
 *
 *  THE CONTRACT: no motion is lost. Whatever is truncated off one event is
 *  carried into the next, so the delivered total tracks the true travel to
 *  within the un-flushed residue (always < 1 unit).
 *
 *  Deliberately free of SDL (and of every other emulator) type, so it can be
 *  unit-tested without a window, a renderer, or a running emulator.
 *  Tests: SheepShaver/src/machine/test_motion_accum.cpp
 */
#ifndef MOTION_ACCUMULATOR_H
#define MOTION_ACCUMULATOR_H

#include <cmath>

// Largest single delta accepted, in units. Anything beyond this is a bad event
// rather than real motion; clamping keeps the residue finite and the return
// value comfortably inside int.
const int MOTION_ACCUM_MAX_DELTA = 65536;

class MotionAccumulator {
public:
	MotionAccumulator() : residue(0.0) { }

	// Feed one event's delta; returns the whole units to deliver now.
	// The remaining fraction is kept for the next call.
	int accumulate(float delta)
	{
		// A non-finite delta must never reach the residue: a NaN there is
		// absorbing and would silently kill all subsequent motion.
		if (!std::isfinite(delta))
			return 0;

		if (delta >  (float)MOTION_ACCUM_MAX_DELTA) delta =  (float)MOTION_ACCUM_MAX_DELTA;
		if (delta < -(float)MOTION_ACCUM_MAX_DELTA) delta = -(float)MOTION_ACCUM_MAX_DELTA;

		residue += (double)delta;

		// trunc(), not floor(): truncation toward zero is symmetric, so a drag
		// left travels exactly as far as the same drag right. floor() would
		// bias every negative-going stream by one unit per flush.
		double whole = std::trunc(residue);
		residue -= whole;
		return (int)whole;
	}

	// Drop the residue. Wired to grab/ungrab and to video-mode changes, so a
	// stale fraction -- or one measured against a stale render scale -- cannot
	// leak across the transition as a phantom jump.
	void reset() { residue = 0.0; }

private:
	// double, not float: over a long drag a float residue accumulates rounding
	// drift, which is exactly the lost-motion class this unit exists to prevent.
	double residue;
};

#endif
