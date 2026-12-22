/*
 *  overcap_policy.h - what happens to mouse motion an ADB report cannot carry.
 *
 *  One ADB Talk R0 mouse report carries at most +/-limit units per axis (511 for
 *  the Apple Extended mouse, handler 4; 63 for the classic 7-bit report). That is
 *  the authentic wire format. A modern high-cpi mouse routinely overruns it:
 *  measured live, a hand moving a fixed physical distance produced a peak arrival
 *  of 5163 units in a single ~11ms poll -- 10x the cap -- and 120532 units were
 *  discarded across 240 clamped polls in one session.
 *
 *  What to do with the surplus is a genuine fidelity/usability fork, and BOTH
 *  extremes were measured to fail, in opposite directions:
 *
 *    DROP   - faithful (a real ADB mouse cannot bank motion), zero drift, but fast
 *             motion under-travels. The user-visible form of this is stark: moving
 *             the mouse FASTER covers LESS on-screen distance, because the faster
 *             the hand, the larger the share of each poll's motion that exceeds the
 *             cap and is thrown away.
 *    CARRY  - recovers the travel, but an unbounded backlog drains for as long as it
 *             takes, so the cursor keeps moving after the hand stops. Measured at a
 *             2682-unit tail (~470ms) before it was removed.
 *
 *  BOUNDED CARRY is the middle: carry the remainder, but never more than N polls'
 *  worth, so the drain tail -- and therefore the drift -- is bounded by construction
 *  rather than by hoping gestures stay small. Drift is a function of TAIL LENGTH,
 *  not of carrying per se.
 *
 *  This is host-side input conditioning. It changes no emulated device: not the
 *  report cap, not the wire format, not the ~90.9Hz autopoll rate (R4/#124). It is
 *  bounded compensation for feeding a modern mouse into a bus built for a 100-200cpi
 *  one -- real ADB hardware could not physically emit 5163 counts in 11ms, so the
 *  surplus is an artifact of OUR input device rather than motion the guest was ever
 *  meant to see.
 *
 *  Header-only and dependency-free so it can be unit-tested off-target, following
 *  motion_accumulator.h. See #416.
 */

#ifndef OVERCAP_POLICY_H
#define OVERCAP_POLICY_H

/* Settle the accumulator after a report has been sent.
 *
 *   rem_x/rem_y  in/out: the motion accumulator. On entry it holds everything that
 *                had arrived; on return, whatever survives to the next poll.
 *   sent_x/sent_y the (already clamped) deltas actually placed in this report.
 *   limit        the per-axis report cap (511 extended, 63 classic).
 *   carry_polls  0  = DROP the surplus (faithful default)
 *                >0 = carry it, bounded to carry_polls * limit per axis
 *   full_carry   carry everything unbounded. This is the NS_ADB_CARRY_EXCESS escape
 *                hatch, and it takes precedence over carry_polls.
 *
 *                ⚠ It was ALSO used for absolute/ungrabbed mode, on the reasoning that
 *                the delta there encodes unconverged POSITION error rather than banked
 *                motion. #473 superseded that: Mac OS applies its own transform to the
 *                deltas, so the guest cursor is not a linear integral of the bytes sent
 *                and subtracting the wire delta is not convergence. Absolute mode is now
 *                CLOSED-LOOP upstream of this function (zero, then use RawMouse
 *                feedback) and no longer calls it. The flag is kept for the escape hatch
 *                and is still tested, but do not reintroduce the absolute-mode caller.
 *
 * Returns the number of units DROPPED (0 if none), so the caller can report the
 * true loss rather than leaving it uncounted -- which is exactly the blind spot
 * that let a 120532-unit loss read as `units_discarded=0`.
 */
static inline int overcap_settle(int &rem_x, int &rem_y,
                                 int sent_x, int sent_y,
                                 int limit, int carry_polls, bool full_carry)
{
	rem_x -= sent_x;
	rem_y -= sent_y;

	if (full_carry)
		return 0;

	if (carry_polls <= 0) {
		/* DROP: the hardware cannot bank motion. */
		const int dropped = (rem_x < 0 ? -rem_x : rem_x) +
		                    (rem_y < 0 ? -rem_y : rem_y);
		rem_x = 0;
		rem_y = 0;
		return dropped;
	}

	/* BOUNDED CARRY: keep at most carry_polls polls' worth per axis. Anything
	 * past the bound is dropped and reported, so the loss stays visible. */
	const int bound = carry_polls * limit;
	int dropped = 0;
	if (rem_x >  bound) { dropped += rem_x - bound;  rem_x =  bound; }
	if (rem_x < -bound) { dropped += -bound - rem_x; rem_x = -bound; }
	if (rem_y >  bound) { dropped += rem_y - bound;  rem_y =  bound; }
	if (rem_y < -bound) { dropped += -bound - rem_y; rem_y = -bound; }
	return dropped;
}

#endif /* OVERCAP_POLICY_H */
