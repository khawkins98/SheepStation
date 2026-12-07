/*
 *  edge_release.h - release captured input by pushing the pointer off the screen edge.
 *
 *  WHY THIS EXISTS
 *
 *  While the mouse is captured, the only way back to the host desktop is the
 *  Ctrl-F5 hotkey. On a Mac that is the wrong idiom: every other VM front end
 *  lets you take the pointer out the way you take it out of any other window,
 *  by moving it there (#430).
 *
 *  THE ERGONOMIC CONTRACT -- READ THIS BEFORE CHANGING ANY CONSTANT
 *
 *  Everything below serves one feeling, and every number here is a point chosen
 *  on a tension between two halves of it that pull in opposite directions:
 *
 *    "It must not fight me."      A deliberate shove outward gets through in a
 *                                 fraction of a second, without a hotkey and
 *                                 without needing to be learned.
 *    "It must never surprise me." Nothing done while WORKING at an edge gets
 *                                 through -- at any duration, however long the
 *                                 hand rests there.
 *
 *  THE TWO ARE NOT EQUAL, and the asymmetry is the design. Failing to release
 *  is a minor annoyance: Ctrl-F5 is still there, and the user tries again.
 *  Releasing when the user did not ask takes control away mid-task and drops
 *  their pointer onto the host desktop. So when the two conflict, DO NOT
 *  RELEASE. Every constant below is set on the safe side of its own evidence,
 *  and a change that makes the gesture easier to trigger is a change that needs
 *  a hand test, not a unit test.
 *
 *  This has been judged by hand, which is the only way it can be judged -- a
 *  gesture has no instrument. Verified 2026-08-01 on Mac OS 9.2.1: six releases
 *  across all four edges, all at true edge contact, with no unintended release
 *  during ordinary Finder and menu-bar work. The measurements quoted throughout
 *  are what the numbers were set FROM; that session is what they were confirmed
 *  BY.
 *
 *  THE MODEL IS PARALLELS'. Parallels Desktop does not use a "push the edge to
 *  release" gesture in the naive sense -- its windowed mode offers "mouse
 *  pointer sticks at window edges", which makes the pointer PAUSE at the edge
 *  so you do not leave by accident, and requires deliberate continued (or
 *  fast) movement to pass through. That is the behaviour reproduced here, in
 *  two stages:
 *
 *    1. DWELL. When the pointer first pins against an edge, the overflow of
 *       that very event is DISCARDED and a timer starts. This is what makes
 *       slamming up to the Mac OS menu bar safe: all the excess travel of the
 *       slam lands in the discarded event, and stopping there never releases.
 *    2. PUSH. Only after the dwell elapses does continued outward motion
 *       accumulate as pressure. Crossing the pressure threshold breaks
 *       through and releases capture.
 *
 *  Any inward motion unpins and clears that edge's pressure, and pressure
 *  DRAINS continuously (EDGE_RELEASE_DRAIN_MS), so the threshold is a speed
 *  rather than a running total and can only ever represent one deliberate
 *  continuous push -- never an accumulation of jitter.
 *
 *  BUTTONS HELD = NEVER RELEASE. Dragging a window into a corner, or a
 *  selection rubber-band out to the edge, must not hand the pointer back to
 *  the host mid-gesture. Note this includes the click that ENGAGED capture: a
 *  user who clicks into the window and keeps holding is dragging, and the
 *  event watch consumes that click before the normal button path sees it, so
 *  the driver feeds it in explicitly.
 *
 *  At an unheld CORNER, the two axes never pool pressure: each edge must reach
 *  the full threshold on its own. If a diagonal event takes both over the
 *  threshold simultaneously, the stable scan order chooses the horizontal
 *  edge (left/right before top/bottom) and returns once. This is deliberate:
 *  corners remain available without inventing a second threshold or allowing
 *  two releases/warps from one physical gesture.
 *
 *  WHAT EACH CONSTANT MEANS IN THE HAND
 *
 *  Stated as behaviour rather than units, because units are what a future
 *  maintainer will read and behaviour is what they will break:
 *
 *    dwell (mouseedgedwell, 250ms)
 *        "How long the edge feels sticky before pushing starts to count."
 *        It is why arriving at an edge -- however hard -- never releases. Set
 *        below roughly 150ms the slam-and-stop at the menu bar starts to leak
 *        through; much above 400ms the gesture feels unresponsive rather than
 *        deliberate.
 *
 *    push (mouseedgepush, 80px) with drain (EDGE_RELEASE_DRAIN_MS, 400ms)
 *        Together: "how hard, and how continuously, you must shove."
 *        Their ratio is a SPEED -- 80px per 400ms = 200 units/s at the
 *        defaults. That number is the whole safety property: measured hand
 *        tremor at a rested edge runs 62-125 units/s, and a deliberate shove
 *        runs several times 200. Raising push OR raising drain both make the
 *        gesture harder; lowering either narrows the margin against a resting
 *        hand, and below about 150 units/s the two populations overlap and
 *        false releases return.
 *
 *        The pixels are deliberately GUEST pixels, not host-window points or
 *        physical display pixels. Resizing or scaling the window therefore
 *        changes the physical travel represented by this preference. Keeping
 *        the threshold in the same coordinate space as the visible Mac cursor
 *        avoids a host-DPI-dependent gesture; changing that meaning needs a
 *        new hand test, not just arithmetic conversion.
 *
 *    staleness (EDGE_RELEASE_SYNC_STALE_MS, 500ms)
 *        Not an ergonomic knob at all -- it is the guest-cursor feed's
 *        watchdog. See sync_position().
 *
 *  WHERE POSITION AND PUSH COME FROM -- AND WHY THEY DIFFER
 *
 *  The gesture needs two different facts, and they have two different sources:
 *
 *    POSITION (is the pointer at an edge?) comes from the GUEST CURSOR, via
 *      sync_position(). It is the only authority, because it is the pointer the
 *      user can see and is aiming.
 *    PUSH (is the user still pushing outward?) comes from the HOST delta,
 *      because a guest cursor pinned at an edge cannot express it -- it simply
 *      stops moving, and "resting there" and "shoving hard" look identical.
 *
 *  An earlier revision integrated the host deltas to model the position too.
 *  That was WRONG and was caught in use: the ADB Talk report carries at most
 *  +/-63 units per poll and DROPS the surplus by design (#428 -- real ADB mice
 *  under-travel on a fast flick), so a fast movement asks for far more travel
 *  than the guest cursor performs. Measured in one interactive session:
 *  clamped_talks=126, peak_arrival=855 units for a single poll, peak_retained=0.
 *  The model reached the edge while the visible pointer was still mid-screen,
 *  reported as "it stalls, then ejects". Note the transport is not at fault
 *  here: dropping that surplus is the faithful behaviour, deliberately chosen.
 *
 *  Integration survives only as the FALLBACK -- when no guest cursor has yet
 *  been observed, or when the samples go STALE. Staleness is not hypothetical:
 *  pointer ownership can change hands mid-session (#566), and each transport
 *  publishes the cursor from its own path, so the feed really can stop. Falling
 *  back beats steering by a frozen position.
 *
 *  The delta is taken at the HostMouseMoved seam, ABOVE the ADB/USB fork, and
 *  the guest cursor (Mac OS RawMouse) is a low-memory global published by
 *  whichever bus owns the pointer -- so the gesture behaves the same on both.
 *
 *  Deliberately free of SDL and of every emulator type, so it can be unit
 *  tested without a window, a renderer, or a running emulator.
 *  Tests: SheepShaver/src/machine/test_edge_release.cpp
 */
#ifndef EDGE_RELEASE_H
#define EDGE_RELEASE_H

#include <stdint.h>

enum {
	kEdgeLeft   = 1,
	kEdgeRight  = 2,
	kEdgeTop    = 4,
	kEdgeBottom = 8,
	kEdgeAll    = kEdgeLeft | kEdgeRight | kEdgeTop | kEdgeBottom
};

// Pressure DRAINS: it loses a full push_px over this long.
//
// ERGONOMICALLY this is the constant that separates "shoving" from "resting".
// Pressure is a rate gate, not a running total, so what the user must produce
// is a SPEED sustained against the drain -- which is what "one deliberate
// continuous push" actually is when you watch a hand do it. A total, by
// contrast, cannot tell a shove from a long lean, and that is not a tuning
// error but a category error: no threshold on a total can distinguish them.
//
// A pure total was a real defect (adversarial review, 2026-08-01, reproduced by
// execution): any trickle of outward motion refreshed the idle timer, so an idle
// reset could never fire while a hand rested against the edge. Measured on the
// pre-fix unit -- a 2-unit upward jitter every 16ms released after 880ms, and a
// (3,-1) drift released after 1520ms. That is a hand resting on the Mac OS menu
// bar, i.e. the exact case the feature must never fire on.
//
// Draining makes the threshold a SPEED: outward motion must beat push_px per
// drain window to make progress. At the defaults that is 80px/400ms = 200
// units/s, comfortably above hand jitter (the measured cases are 62 and 125
// units/s) and far below a deliberate shove.
const uint64_t EDGE_RELEASE_DRAIN_MS = 400;

// How long a guest-cursor sample stays authoritative. The feed can legitimately
// STOP mid-session -- the transport can change hands while running (#566 gives
// USB exclusive pointer ownership and idles the ADB mouse, and mousebus=auto can
// fall back to ADB on first input), and each route publishes from its own path.
// Without an expiry the model would freeze at the last sample and the gesture
// would silently stop working; with it, the integrating fallback resumes.
// Generous next to the ~91Hz poll it is fed from, so an ordinary gap never trips it.
const uint64_t EDGE_RELEASE_SYNC_STALE_MS = 500;

/* Where to put the HOST pointer when a release fires.
 *
 * The caller converts the guest position to window space, which gives the right
 * answer for the axis the user did NOT push through -- that is where along the
 * edge they left. The pushed-through axis then has to be SNAPPED to the real
 * window edge, because the conversion alone is wrong in two ways (#577):
 *
 *   LETTERBOXING     with a logical-presentation renderer fitting a 4:3 guest
 *                    into a 16:9 window, guest x=0 converts to x=bar_width --
 *                    inside the window. The user pushed the pointer OUT; handing
 *                    it back in the middle of a black bar is not where they left.
 *   LAST PIXEL       guest 639 is the last pixel of a 640-wide screen, so it
 *                    converts up to one scaled pixel short of the right edge
 *                    while guest 0 lands exactly on the left. Exiting left works
 *                    and exiting right does not quite -- an asymmetry the hand
 *                    notices.
 *
 * Snapping fixes both and is what makes the gesture continuous: the pointer
 * reappears against the edge it came through, so the push that broke through
 * carries it on out. Pure arithmetic, kept here so it can be tested without a
 * window (this feature has twice regressed at an untested seam).
 *
 * conv_x/conv_y are the converted window-space coordinates; win_w/win_h the
 * window size. Results are clamped inside the window: a converted coordinate can
 * land in a letterbox bar, and warping outside a window is undefined.
 */
inline void edge_release_warp_point(unsigned edge,
                                    float conv_x, float conv_y,
                                    int win_w, int win_h,
                                    float *out_x, float *out_y)
{
	float x = conv_x, y = conv_y;
	if (win_w > 0 && win_h > 0) {
		if (edge == kEdgeLeft)        x = 0.0f;
		else if (edge == kEdgeRight)  x = (float)(win_w - 1);
		else if (edge == kEdgeTop)    y = 0.0f;
		else if (edge == kEdgeBottom) y = (float)(win_h - 1);

		if (x < 0.0f) x = 0.0f;
		if (y < 0.0f) y = 0.0f;
		if (x > (float)(win_w - 1)) x = (float)(win_w - 1);
		if (y > (float)(win_h - 1)) y = (float)(win_h - 1);
	}
	if (out_x) *out_x = x;
	if (out_y) *out_y = y;
}

class EdgeReleaseTracker {
public:
	EdgeReleaseTracker()
		: enabled(false), dwell_ms(250), push_px(80), edges(kEdgeAll),
		  screen_w(0), screen_h(0), pos_x(0), pos_y(0),
		  buttons_down(false), broke(0), guest_authority(false), last_sync_ms(0)
	{
		clear_pins();
	}

	// dwell = how long the edge feels sticky before pushing counts.
	// push   = how far you must shove past it, against the drain.
	// Their tuning is an ERGONOMIC question, not a numerical one -- see the
	// contract at the top of this file before moving either.
	void configure(bool on, int dwell, int push, unsigned edge_mask)
	{
		enabled  = on;
		dwell_ms = dwell < 0 ? 0 : dwell;
		// A zero/negative threshold would release on the first outward unit
		// after the dwell, which is not a gesture. Keep it a real push.
		push_px  = push < 1 ? 1 : push;
		edges    = edge_mask;
		// The runtime toggle reaches here on a LIVE tracker. Without this, a
		// disable/enable while resting at an edge resumes with the old pressure
		// and an ancient pin time, so the dwell is already satisfied and one
		// pixel of outward motion releases.
		clear_pins();
	}

	bool is_enabled() const { return enabled; }

	// Called when capture is engaged: the pointer starts wherever the host
	// pointer was, and no edge is pinned yet.
	void reset(int w, int h, int start_x, int start_y, uint64_t now_ms)
	{
		set_screen(w, h);
		pos_x = clamp(start_x, 0, screen_w > 0 ? screen_w - 1 : 0);
		pos_y = clamp(start_y, 0, screen_h > 0 ? screen_h - 1 : 0);
		buttons_down = false;
		broke = 0;
		// Authority is NOT dropped: the guest cursor feed does not stop existing
		// because capture was re-engaged, and re-entering the integrating
		// fallback for one poll would let a fast click-and-flick drift again.
		// Its clock IS refreshed, though -- an ungrab/re-grab gap longer than the
		// staleness window would otherwise fire the "no guest cursor feed" alarm
		// on a perfectly healthy system, and an alarm that cries wolf is worth
		// less than no alarm.
		last_sync_ms = now_ms;
		clear_pins();
	}

	void set_screen(int w, int h)
	{
		screen_w = w > 0 ? w : 0;
		screen_h = h > 0 ? h : 0;
		if (screen_w > 0 && pos_x > screen_w - 1) pos_x = screen_w - 1;
		if (screen_h > 0 && pos_y > screen_h - 1) pos_y = screen_h - 1;
		// Pins refer to edges that just moved. Clamping alone would leave a
		// pointer that was mid-screen sitting exactly ON a new edge, already
		// pinned and one push from releasing, having never been pushed there.
		clear_pins();
	}

	// Any mouse button held suspends the gesture entirely (drag-to-corner).
	void set_buttons_down(bool down)
	{
		if (down && !buttons_down)
			clear_pins();		// a drag starting at the edge starts clean
		buttons_down = down;
	}

	// Snap the model to the guest cursor's real position.
	//
	// THIS IS THE AUTHORITY, and integrating deltas is only the interpolation
	// between samples. A host-side integration CANNOT stand in for it: the ADB
	// Talk report clamps to +/-63 units per poll and DROPS the surplus by design
	// (#428 -- real ADB mice under-travel on a fast flick), so on fast motion the
	// guest cursor legitimately travels far less than the host asked for.
	// Measured in one interactive session: clamped_talks=126, peak_arrival=855
	// units for a single poll, peak_retained=0.
	//
	// An integrating model therefore reaches the edge while the visible pointer
	// is still mid-screen -- reported from use as "it stalls, then ejects". The
	// user pushes the cursor they can SEE, so that is the one the gesture must
	// measure.
	void sync_position(int guest_x, int guest_y, uint64_t now_ms)
	{
		if (screen_w <= 0 || screen_h <= 0)
			return;
		last_sync_ms = now_ms;
		guest_authority = true;
		pos_x = clamp(guest_x, 0, screen_w - 1);
		pos_y = clamp(guest_y, 0, screen_h - 1);
		// Pin state is deliberately NOT cleared here: a sample that confirms the
		// cursor is still against an edge must not restart the dwell every poll,
		// or the gesture could never complete. motion() unpins on its own as soon
		// as the position is no longer at the edge.
	}

	// Feed one delivered motion delta. Returns true exactly once, on the event
	// that breaks through an edge; the caller should then release capture and
	// may use x()/y()/broke_edge() to place the host pointer.
	bool motion(int dx, int dy, uint64_t now_ms)
	{
		if (screen_w <= 0 || screen_h <= 0)
			return false;

		const int max_x = screen_w - 1;
		const int max_y = screen_h - 1;

		// An expired sample is not authority. Falling back to integration is
		// strictly better than steering by a frozen position.
		// Signed compare: the driver takes SDL_GetTicks() separately for the sync
		// and the motion within one event batch, so now_ms can legitimately be a
		// hair BEHIND last_sync_ms. Unsigned subtraction would turn that into a
		// vast interval and drop authority into the model this feature exists to
		// avoid.
		if (guest_authority &&
		    (int64_t)(now_ms - last_sync_ms) > (int64_t)EDGE_RELEASE_SYNC_STALE_MS)
			guest_authority = false;

		int over_left, over_right, over_top, over_bottom;

		if (guest_authority) {
			// The guest cursor owns the POSITION; sync_position sets it and this
			// delta must not move it, or we would re-introduce the very drift the
			// sync exists to remove (the host asks for more travel than the
			// clamped transport delivers, every event, not just in aggregate).
			//
			// The delta is still the only source for the PUSH, because a guest
			// cursor pinned at an edge cannot express "and I am still pushing" --
			// it simply stops. So outward motion counts only in the direction of
			// an edge the guest cursor is already against.
			over_left   = (pos_x == 0     && dx < 0) ? (int)clamp64(-(int64_t)dx) : 0;
			over_right  = (pos_x == max_x && dx > 0) ? (int)clamp64( (int64_t)dx) : 0;
			over_top    = (pos_y == 0     && dy < 0) ? (int)clamp64(-(int64_t)dy) : 0;
			over_bottom = (pos_y == max_y && dy > 0) ? (int)clamp64( (int64_t)dy) : 0;
		} else {
			// No guest feed (no ADB bridge, or before the guest has moved the
			// cursor once). Integrate, which is exact for an unclamped transport
			// and the best available estimate otherwise.
			//
			// 64-bit intermediate: a single absurd delta must not wrap the model.
			const int64_t nx = (int64_t)pos_x + dx;
			const int64_t ny = (int64_t)pos_y + dy;

			// Outward overflow per edge -- travel the screen could not absorb.
			over_left   = nx < 0      ? (int)clamp64(-nx)         : 0;
			over_right  = nx > max_x  ? (int)clamp64(nx - max_x)  : 0;
			over_top    = ny < 0      ? (int)clamp64(-ny)         : 0;
			over_bottom = ny > max_y  ? (int)clamp64(ny - max_y)  : 0;

			pos_x = (int)(nx < 0 ? 0 : (nx > max_x ? max_x : nx));
			pos_y = (int)(ny < 0 ? 0 : (ny > max_y ? max_y : ny));
		}

		if (!enabled)
			return false;

		// Held button = a gesture in progress; the pointer may legitimately
		// live at the edge for as long as the drag lasts.
		if (buttons_down) {
			clear_pins();
			return false;
		}

		const bool at[4] = {
			pos_x == 0,     // left
			pos_x == max_x, // right
			pos_y == 0,     // top
			pos_y == max_y  // bottom
		};
		const int over[4] = { over_left, over_right, over_top, over_bottom };
		const unsigned bit[4] = { kEdgeLeft, kEdgeRight, kEdgeTop, kEdgeBottom };

		for (int e = 0; e < 4; e++) {
			if (!at[e]) {			// left the edge: nothing is pending here
				pinned[e] = false;
				pressure[e] = 0;
				continue;
			}
			if (!pinned[e]) {
				// FIRST contact. Discard this event's overflow: it is the
				// tail of the travel that brought us here (a slam at the
				// menu bar), not a decision to leave.
				pinned[e] = true;
				pin_ms[e] = now_ms;
				last_evt_ms[e] = now_ms;
				pressure[e] = 0;
				continue;
			}
			// Drain FIRST, and on every event regardless of direction. Doing
			// this only when the event was inward (or only after an idle gap)
			// is what let a continuous trickle accumulate without limit.
			if (now_ms > last_evt_ms[e]) {
				const uint64_t elapsed = now_ms - last_evt_ms[e];
				const int drained = (int)((elapsed * (uint64_t)push_px)
				                          / EDGE_RELEASE_DRAIN_MS);
				pressure[e] = drained >= pressure[e] ? 0 : pressure[e] - drained;
			}
			last_evt_ms[e] = now_ms;

			if (over[e] <= 0)
				continue;			// resting on, or sliding along, the edge
			if (now_ms - pin_ms[e] < (uint64_t)dwell_ms)
				continue;			// still in the sticky phase
			if (!(edges & bit[e]))
				continue;			// this edge does not participate

			pressure[e] += over[e];
			if (pressure[e] >= push_px) {
				broke = bit[e];
				clear_pins();
				return true;
			}
		}
		return false;
	}

	int x() const { return pos_x; }
	int y() const { return pos_y; }

	// Which source is steering the position right now. Exposed because the
	// difference is INVISIBLE by hand until the gesture misbehaves: an integrated
	// position drifts ahead of the visible cursor only on fast motion, which is
	// exactly the case a casual test does not perform. Both times this feature
	// regressed (the original model, then #566 idling the ADB mouse) the symptom
	// was a silent fallback to integration, so the driver reports transitions.
	bool position_is_from_guest() const { return guest_authority; }
	unsigned broke_edge() const { return broke; }

	// Pressure on one edge, for diagnostics/tests. 0 when that edge is unpinned.
	int pressure_on(unsigned edge_bit) const
	{
		for (int e = 0; e < 4; e++) {
			const unsigned bit[4] = { kEdgeLeft, kEdgeRight, kEdgeTop, kEdgeBottom };
			if (bit[e] == edge_bit) return pressure[e];
		}
		return 0;
	}

private:
	void clear_pins()
	{
		for (int e = 0; e < 4; e++) {
			pinned[e] = false;
			pressure[e] = 0;
			pin_ms[e] = 0;
			last_evt_ms[e] = 0;
		}
	}

	static int clamp(int v, int lo, int hi)
	{
		return v < lo ? lo : (v > hi ? hi : v);
	}

	// Overflow is only ever compared against a threshold, so saturating a
	// nonsense delta is enough -- it must simply not overflow int.
	static int64_t clamp64(int64_t v)
	{
		const int64_t kMax = 1 << 24;
		return v > kMax ? kMax : v;
	}

	bool enabled;
	int dwell_ms;
	int push_px;
	unsigned edges;

	int screen_w, screen_h;
	int pos_x, pos_y;
	bool buttons_down;
	unsigned broke;
	// True while a FRESH guest-cursor sample is in hand: position then comes from
	// the guest, and deltas contribute only push. See sync_position().
	bool guest_authority;
	uint64_t last_sync_ms;

	bool pinned[4];
	int pressure[4];
	uint64_t pin_ms[4];
	uint64_t last_evt_ms[4];
};

#endif
