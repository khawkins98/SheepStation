/*
 *  test_edge_release.cpp - Unit tests for EdgeReleaseTracker (#430).
 *
 *  WHY MOST OF THESE TESTS ARE NEGATIVE
 *
 *  The two halves of this feature are not equally important. Failing to release
 *  is a minor annoyance -- Ctrl-F5 still works and the user shrugs and tries
 *  again. Releasing when the user did NOT ask takes the pointer away mid-task
 *  and drops it on the host desktop. So the criterion that decides whether the
 *  feature is usable at all is the negative one: "ordinary use near the edge
 *  (menu bar, window controls, dragging to a corner) does not release
 *  spuriously".
 *
 *  That asymmetry is why the tests are weighted the way they are, and it is
 *  also the rule for adding one: a change that makes releasing EASIER needs a
 *  new negative test and a hand test; a change that makes it harder needs
 *  neither. The full ergonomic contract is at the top of edge_release.h.
 *
 *  The gesture models Parallels' "mouse pointer sticks at window edges": the
 *  pointer pauses at the edge, and only deliberate continued movement passes
 *  through. Judged by hand on Mac OS 9.2.1, 2026-08-01 -- a gesture has no
 *  instrument, and nothing in this file can substitute for that.
 */
#include "../../../shared/include/edge_release.h"

#include <assert.h>
#include <stdio.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static const int W = 800, H = 600;
static const int DWELL = 250, PUSH = 80;

static void configure(EdgeReleaseTracker &t)
{
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
}

// Push hard enough to beat the drain, for tests whose subject is not the rate.
static const int SHOVE = PUSH;

// ---------------------------------------------------------------- releasing

// The gesture itself: reach the edge, wait out the dwell, keep pushing.
static void test_deliberate_push_releases(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));			// slam to the left edge: never releases
	CHECK(t.x() == 0);

	now += DWELL + 10;						// wait out the sticky phase
	CHECK(!t.motion(-10, 0, now));			// pressure 10

	bool released = false;
	for (int i = 0; i < 20 && !released; i++) {
		now += 10;
		released = t.motion(-10, 0, now);
	}
	CHECK(released);
	CHECK(t.broke_edge() == kEdgeLeft);
	CHECK(t.x() == 0);
}

// A fast flick past the edge also passes through -- Parallels lets quick
// movement through too. One large delta after the dwell exceeds the threshold
// on its own.
static void test_fast_flick_releases_after_dwell(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(0, -H, now));			// pin at the top
	now += DWELL + 1;
	CHECK(t.motion(0, -(PUSH + 5), now));	// one decisive push
	CHECK(t.broke_edge() == kEdgeTop);
}

// All four edges participate by default.
static void test_all_four_edges(void)
{
	const int dx[4] = { -W, W, 0, 0 };
	const int dy[4] = { 0, 0, -H, H };
	const unsigned want[4] = { kEdgeLeft, kEdgeRight, kEdgeTop, kEdgeBottom };
	for (int e = 0; e < 4; e++) {
		EdgeReleaseTracker t;
		configure(t);
		uint64_t now = 1000;
		CHECK(!t.motion(dx[e], dy[e], now));
		now += DWELL + 1;
		CHECK(t.motion(dx[e] ? (dx[e] < 0 ? -PUSH : PUSH) : 0,
		               dy[e] ? (dy[e] < 0 ? -PUSH : PUSH) : 0, now));
		CHECK(t.broke_edge() == want[e]);
	}
}

// Corner pressure is per edge, not a diagonal sum. Half a threshold on each
// axis must not release merely because the vector totals one threshold. If both
// axes later cross together, the documented stable order chooses the horizontal
// edge and motion() returns once; the caller's pending guard then owns the one
// queued release/warp.
static void test_corner_pressure_is_not_combined_and_tie_is_stable(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	t.sync_position(0, 0, now);
	CHECK(!t.motion(-1, -1, now));			// pin left and top together
	now += DWELL + 1;
	CHECK(!t.motion(-(PUSH / 2), -(PUSH / 2), now));
	CHECK(t.pressure_on(kEdgeLeft) == PUSH / 2);
	CHECK(t.pressure_on(kEdgeTop) == PUSH / 2);

	// Same timestamp means no drain between the two deliberate halves. Both
	// cross together; left wins because horizontal edges are scanned first.
	CHECK(t.motion(-(PUSH / 2), -(PUSH / 2), now));
	CHECK(t.broke_edge() == kEdgeLeft);
	CHECK(t.pressure_on(kEdgeLeft) == 0);
	CHECK(t.pressure_on(kEdgeTop) == 0);
}

// ------------------------------------------------------------ NOT releasing

// THE test. Mac OS lives at the top of the screen: users slam the pointer up
// to the menu bar constantly, overshooting by hundreds of units, and stop.
// That must never hand the pointer back to the host.
static void test_menu_bar_slam_does_not_release(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	// A real slam arrives as a few large events, all overshooting.
	CHECK(!t.motion(0, -200, now));
	CHECK(!t.motion(0, -200, now + 8));
	CHECK(!t.motion(0, -200, now + 16));
	CHECK(t.y() == 0);

	// ...and then the user works in the menus for a while. A REAL hand is never
	// exactly axis-aligned: it drifts outward a unit or two per event. The
	// earlier version of this test used dy == 0 exactly, which made the
	// assertion unfailable -- no implementation that accumulates OUTWARD
	// overflow could ever fail it. With the true signal, the pre-drain
	// implementation released after ~1.5 seconds.
	for (int i = 0; i < 400; i++)					// ~6.4 seconds at 60Hz
		CHECK(!t.motion(3, -1, now + 24 + i * 16));
	CHECK(t.broke_edge() == 0);

	// The harder version: a steady 2-unit outward tremor, no lateral motion at
	// all. Measured to release after 880ms before the drain existed.
	EdgeReleaseTracker t2;
	configure(t2);
	uint64_t n2 = 1000;
	CHECK(!t2.motion(0, -200, n2));
	for (int i = 0; i < 400; i++) {
		n2 += 16;
		CHECK(!t2.motion(0, -2, n2));
	}
	CHECK(t2.broke_edge() == 0);
}

// The dwell is what makes the slam safe: outward motion arriving before the
// dwell elapses accumulates nothing, however much of it there is.
static void test_push_before_dwell_does_not_release(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));
	for (int i = 0; i < 20; i++)			// 20 * 50 units, all inside the dwell
		CHECK(!t.motion(-50, 0, now + i * 10));
	CHECK(t.pressure_on(kEdgeLeft) == 0);
}

// Dragging must survive the edge: a window dragged into a corner, or a
// rubber-band selection pulled off-screen, holds a button the whole time.
static void test_drag_to_corner_does_not_release(void)
{
	EdgeReleaseTracker t;
	configure(t);
	t.set_buttons_down(true);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, -H, now));			// into the top-left corner
	for (int i = 0; i < 50; i++) {
		now += 16;
		CHECK(!t.motion(-40, -40, now));	// and keep pulling
	}

	// Releasing the button does not retro-actively arm the gesture.
	t.set_buttons_down(false);
	now += 16;
	CHECK(!t.motion(-40, 0, now));
}

// Backing off the edge cancels the gesture outright: half a push then a
// change of mind must not leave pressure banked for later.
static void test_moving_inward_clears_pressure(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));
	now += DWELL + 1;
	CHECK(!t.motion(-(PUSH - 10), 0, now));		// most of a push
	CHECK(t.pressure_on(kEdgeLeft) > 0);

	now += 16;
	CHECK(!t.motion(20, 0, now));				// back off
	CHECK(t.pressure_on(kEdgeLeft) == 0);

	// Returning to the edge starts a fresh dwell, so the banked push is gone.
	now += 16;
	CHECK(!t.motion(-20, 0, now));
	now += 16;
	CHECK(!t.motion(-(PUSH - 10), 0, now));		// inside the new dwell: nothing
	CHECK(t.pressure_on(kEdgeLeft) == 0);
}

// A pointer parked at the edge for a long time must not let unrelated nudges,
// seconds apart, add up to a release.
static void test_spaced_nudges_never_accumulate(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(0, H, now));				// pin at the bottom
	now += DWELL + 1;

	// Nudges that would sum past the threshold, but spread far enough apart that
	// each has drained away before the next. The requirement is that they never
	// release, however many there are -- not any particular pressure value.
	for (int i = 0; i < 20; i++) {
		CHECK(!t.motion(0, PUSH - 10, now));
		now += EDGE_RELEASE_DRAIN_MS * 2;
	}
	CHECK(t.broke_edge() == 0);
}

// Disabled means inert: the pointer model still tracks (so enabling later is
// coherent) but nothing ever releases.
static void test_disabled_never_releases(void)
{
	EdgeReleaseTracker t;
	t.configure(false, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);

	uint64_t now = 1000;
	for (int i = 0; i < 100; i++) {
		now += 16;
		CHECK(!t.motion(-100, 0, now));
	}
	CHECK(t.x() == 0);				// still modelled
}

// An edge left out of the mask never releases, while the others still do.
static void test_edge_mask_excludes(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll & ~kEdgeTop);
	t.reset(W, H, W / 2, H / 2, 1000);

	uint64_t now = 1000;
	CHECK(!t.motion(0, -H, now));
	now += DWELL + 1;
	for (int i = 0; i < 20; i++) {
		now += 10;
		CHECK(!t.motion(0, -50, now));	// top is excluded: never releases
	}

	// The left edge, still in the mask, works.
	now += 10;
	CHECK(!t.motion(-W, 0, now));
	now += DWELL + 1;
	CHECK(t.motion(-PUSH, 0, now));
	CHECK(t.broke_edge() == kEdgeLeft);
}

// The push threshold must actually gate: sustained motion just under the
// required rate must NOT release, however long it goes on. Without this, an
// implementation that released on the first outward unit after the dwell would
// pass every other "it releases" test in this file.
static void test_sub_threshold_rate_never_releases(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));				// pin at the left edge
	now += DWELL + 1;

	// The drain removes push_px per DRAIN_MS. Move at half that rate for 10
	// seconds; progress must be exactly zero.
	const int per_event = (int)((16 * (uint64_t)PUSH) / EDGE_RELEASE_DRAIN_MS) / 2;
	CHECK(per_event >= 1);						// the test must exert real motion
	for (int i = 0; i < 600; i++) {
		now += 16;
		CHECK(!t.motion(-per_event, 0, now));
	}
	CHECK(t.broke_edge() == 0);
}

// ...while motion comfortably above the rate does release, promptly.
static void test_above_threshold_rate_releases_promptly(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));
	now += DWELL + 1;

	const int per_event = (int)((16 * (uint64_t)PUSH) / EDGE_RELEASE_DRAIN_MS) * 4;
	bool released = false;
	int events = 0;
	for (; events < 120 && !released; events++) {
		now += 16;
		released = t.motion(-per_event, 0, now);
	}
	CHECK(released);
	CHECK(events < 40);							// prompt: well under a second
}

// A live runtime toggle must not resume a half-finished gesture.
//
// The toggle happens IMMEDIATELY here, on purpose: leave a gap and the drain
// removes the banked pressure by itself, and the test passes whether or not
// configure() clears the pin state -- which is exactly the kind of test this
// suite has been criticised for. Toggling within one event isolates the pin
// state as the only variable.
static void test_toggle_off_and_on_does_not_resume_pressure(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(-W, 0, now));				// pin at the left edge
	now += DWELL + 1;
	CHECK(!t.motion(-(PUSH - 5), 0, now));		// pressure just under threshold
	CHECK(t.pressure_on(kEdgeLeft) > 0);

	t.configure(false, DWELL, PUSH, kEdgeAll);	// off...
	t.configure(true, DWELL, PUSH, kEdgeAll);	// ...and straight back on

	// Were the pin state to survive, this would top the threshold and release
	// with an ancient pin time satisfying the dwell. It must not.
	now += 16;
	CHECK(!t.motion(-20, 0, now));
	CHECK(t.broke_edge() == 0);
}

// A video mode change moves the edges. Pin state measured against the OLD ones
// must not carry over -- the pointer would arrive at a new edge already pinned,
// with banked pressure and a satisfied dwell, having never been pushed there.
//
// The pointer must be genuinely PINNED before the change for this to test
// anything: a pointer that was merely mid-screen has no pin state to carry, so
// clearing it would be a no-op and the test unfailable.
static void test_mode_change_does_not_carry_pin_state(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	CHECK(!t.motion(W, 0, now));				// pinned at the right edge (799)
	now += DWELL + 1;
	CHECK(!t.motion(PUSH - 5, 0, now));			// with pressure just under
	CHECK(t.pressure_on(kEdgeRight) > 0);

	t.set_screen(640, 480);						// right edge is now 639
	CHECK(t.x() == 639);

	// Still nominally "at the right edge", but of a different screen. Contact
	// must be re-established from scratch.
	now += 16;
	CHECK(!t.motion(20, 0, now));
	CHECK(t.broke_edge() == 0);
}

// A timestamp a hair behind the last sync must not read as a vast interval and
// drop the model back to integration.
static void test_out_of_order_timestamp_keeps_authority(void)
{
	EdgeReleaseTracker t;
	configure(t);
	t.sync_position(100, 100, 2000);
	t.motion(1, 0, 1999);				// one millisecond earlier
	CHECK(t.position_is_from_guest());
}

// ------------------------------------------------------- guest-cursor sync

// THE REGRESSION TEST for the defect found in use (2026-08-01): moving fast made
// the gesture "stall, then eject" while the visible cursor was still mid-screen.
// Cause: the ADB Talk report clamps to +/-63 units per poll and DROPS the surplus
// by design (#428), so integrating the deltas we sent races ahead of the guest.
// Reproduced here with the measured numbers: 855 units arrive, ~63 land.
static void test_clamped_transport_does_not_run_the_model_to_the_edge(void)
{
	EdgeReleaseTracker t;
	configure(t);					// starts at (400,300)

	uint64_t now = 1000;
	int guest_x = W / 2;
	// Five fast flicks left. The host asks for 855 units each; the guest cursor
	// really moves only 63, so after all five it is nowhere near the left edge.
	for (int i = 0; i < 5; i++) {
		guest_x -= 63;
		t.sync_position(guest_x, H / 2, now);
		now += 11;					// ~91Hz poll cadence
		t.motion(-855, 0, now);
	}
	// Without the sync this model would be pinned at 0 and counting pressure.
	CHECK(t.x() > 0);
	CHECK(t.pressure_on(kEdgeLeft) == 0);
}

// The sync must not defeat the gesture: once the GUEST cursor really is at the
// edge, a deliberate push still releases.
static void test_sync_at_edge_still_releases(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	t.sync_position(0, H / 2, now);			// guest cursor genuinely at the left edge
	CHECK(!t.motion(-10, 0, now));		// first contact: discarded, dwell starts

	bool released = false;
	for (int i = 0; i < 30 && !released; i++) {
		now += 11;
		t.sync_position(0, H / 2, now);		// guest confirms: still pinned at the edge
		released = t.motion(-20, 0, now);
	}
	CHECK(released);
	CHECK(t.broke_edge() == kEdgeLeft);
}

// A repeated sample confirming the cursor is still at the edge must NOT restart
// the dwell — otherwise a poll arriving inside every dwell window would make the
// gesture impossible to complete. (Covered above, asserted directly here.)
static void test_repeated_sync_does_not_restart_the_dwell(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	t.sync_position(0, 100, now);
	t.motion(-5, 0, now);				// pin
	now += DWELL + 1;
	for (int i = 0; i < 10; i++)
		t.sync_position(0, 100, now);		// same position, many times
	CHECK(t.motion(-PUSH, 0, now));		// dwell survived: the push still lands
}

// The guest cursor is authoritative even when it JUMPS (an app warping it, or a
// mode change): the model must follow rather than fight it.
static void test_sync_follows_a_jump(void)
{
	EdgeReleaseTracker t;
	configure(t);
	uint64_t now = 1000;
	t.sync_position(0, 0, now);
	CHECK(t.x() == 0 && t.y() == 0);
	t.sync_position(W - 1, H - 1, now);
	CHECK(t.x() == W - 1 && t.y() == H - 1);
}

// A sample from outside the screen (a stale or bogus RawMouse read) must be
// clamped, not adopted verbatim.
static void test_sync_clamps_out_of_range(void)
{
	EdgeReleaseTracker t;
	configure(t);
	uint64_t now = 1000;
	t.sync_position(-500, 99999, now);
	CHECK(t.x() == 0 && t.y() == H - 1);
}

// A guest-cursor feed can STOP mid-session (the transport changes hands, #566).
// Authority must expire so the gesture falls back to integrating rather than
// steering by a frozen position forever.
static void test_stale_sync_falls_back_to_integration(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	t.sync_position(W / 2, H / 2, now);		// authority established, mid-screen

	// Feed stops. Under authority the model could never leave mid-screen; once
	// the sample goes stale, integration takes over and can reach the edge again.
	now += EDGE_RELEASE_SYNC_STALE_MS + 1;
	t.motion(-W, 0, now);
	CHECK(t.x() == 0);

	now += DWELL + 1;
	CHECK(t.motion(-PUSH, 0, now));
}

// A live feed must NOT expire: samples at the ~91Hz poll rate keep authority.
static void test_live_sync_keeps_authority(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	for (int i = 0; i < 50; i++) {
		now += 11;						// ~91Hz
		t.sync_position(W / 2, H / 2, now);
		t.motion(-855, 0, now);			// clamped-transport flick, every poll
	}
	CHECK(t.x() == W / 2);				// never drifted
}

// Caught in use (2026-08-01): a cursor pinned at an edge STOPS MOVING, which is
// the normal state during the gesture. Repeated samples of the same position
// must therefore keep authority alive -- keying freshness on movement dropped
// the model back to integration at exactly the wrong moment.
static void test_stationary_cursor_keeps_authority(void)
{
	EdgeReleaseTracker t;
	configure(t);

	uint64_t now = 1000;
	t.sync_position(0, 200, now);			// pinned at the left edge
	t.motion(-5, 0, now);					// first contact

	// Two full seconds of pushing while the guest cursor does not move an inch,
	// far beyond the staleness window. Authority must survive on re-reads alone.
	bool released = false;
	for (int i = 0; i < 180 && !released; i++) {
		now += 11;
		t.sync_position(0, 200, now);		// same value, still current
		released = t.motion(-3, 0, now);
	}
	CHECK(released);
	CHECK(t.position_is_from_guest());		// never fell back
	CHECK(t.x() == 0);
}

// ----------------------------------------------------------------- hygiene

// The model must stay inside the screen, which is what makes "at the edge"
// meaningful in the first place.
static void test_position_is_clamped(void)
{
	EdgeReleaseTracker t;
	configure(t);
	t.motion(10 * W, 10 * H, 1000);
	CHECK(t.x() == W - 1 && t.y() == H - 1);
	t.motion(-10 * W, -10 * H, 1016);
	CHECK(t.x() == 0 && t.y() == 0);
}

// A nonsense delta must not wrap the model into the middle of the screen.
static void test_absurd_delta_does_not_wrap(void)
{
	EdgeReleaseTracker t;
	configure(t);
	t.motion(-2000000000, 0, 1000);
	CHECK(t.x() == 0);
	t.motion(-2000000000, 0, 1016);
	CHECK(t.x() == 0);
}

// Capture starts wherever the host pointer was, not at a corner -- otherwise
// the very first capture would begin one push away from releasing.
static void test_reset_seeds_position(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, 123, 456, 1000);
	CHECK(t.x() == 123 && t.y() == 456);
	CHECK(!t.motion(0, 0, 1000));
}

// A mode change resizes the screen under us; the pointer must not be left
// outside the new bounds, permanently "at" an edge that no longer exists.
static void test_screen_resize_clamps(void)
{
	EdgeReleaseTracker t;
	configure(t);
	t.motion(W, H, 1000);			// bottom-right of the old mode
	t.set_screen(640, 480);
	CHECK(t.x() == 639 && t.y() == 479);
}

// Before any mode is known, motion must be inert rather than releasing on a
// degenerate 0x0 screen where every point is an edge.
static void test_zero_screen_is_inert(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(0, 0, 0, 0, 1000);
	CHECK(!t.motion(-100, -100, 1000));
	CHECK(!t.motion(-100, -100, 1000 + DWELL + 1));
}

// ------------------------------------------------- where the pointer comes back

// The release warp must land ON the window edge the user pushed through. The
// converted guest position alone does not, for two independent reasons, and both
// are felt by hand: a letterboxed guest converts x=0 to the middle of a black
// bar, and the last guest pixel converts short of the far edge while pixel 0
// lands exactly on the near one.

// LETTERBOX: 4:3 guest presented in a 16:9 window has ~140pt bars either side.
// Guest x=0 converts to x=140. The user pushed OUT of the window; 140 is inside.
static void test_letterboxed_left_exit_lands_on_the_window_edge(void)
{
	float x = -1, y = -1;
	edge_release_warp_point(kEdgeLeft, /*conv*/ 140.0f, 300.0f, 1000, 600, &x, &y);
	CHECK(x == 0.0f);        // snapped out of the bar, onto the edge
	CHECK(y == 300.0f);      // the OTHER axis is preserved: where along the edge
}

// The mirror case, which is where the asymmetry showed: converting the last
// guest pixel leaves you short of the right edge.
static void test_right_exit_lands_on_the_far_edge_not_short_of_it(void)
{
	float x = -1, y = -1;
	edge_release_warp_point(kEdgeRight, /*conv*/ 858.0f, 300.0f, 1000, 600, &x, &y);
	CHECK(x == 999.0f);      // the true far edge, not 858 and not 1000
	CHECK(y == 300.0f);
}

// Left and right must be symmetric distances from their own edges -- 0 and w-1.
// Asymmetry here is exactly what "going left works, going right doesn't quite"
// felt like.
static void test_left_and_right_are_symmetric(void)
{
	float lx = -1, ly = -1, rx = -1, ry = -1;
	edge_release_warp_point(kEdgeLeft,  500.0f, 100.0f, 800, 600, &lx, &ly);
	edge_release_warp_point(kEdgeRight, 500.0f, 100.0f, 800, 600, &rx, &ry);
	CHECK(lx == 0.0f);
	CHECK(rx == 799.0f);
	CHECK((799.0f - rx) == lx);     // same distance from each edge
}

static void test_top_and_bottom_snap_the_vertical_axis(void)
{
	float x = -1, y = -1;
	edge_release_warp_point(kEdgeTop, 400.0f, 90.0f, 800, 600, &x, &y);
	CHECK(y == 0.0f);
	CHECK(x == 400.0f);            // horizontal position preserved
	edge_release_warp_point(kEdgeBottom, 400.0f, 510.0f, 800, 600, &x, &y);
	CHECK(y == 599.0f);
	CHECK(x == 400.0f);
}

// A converted coordinate can land in a letterbox bar or outside the window
// entirely; warping outside a window is undefined, so both axes are clamped.
static void test_out_of_window_conversion_is_clamped(void)
{
	float x = -1, y = -1;
	edge_release_warp_point(kEdgeLeft, -50.0f, 99999.0f, 800, 600, &x, &y);
	CHECK(x == 0.0f);
	CHECK(y == 599.0f);
}

// No edge recorded (or a degenerate window) must not invent a position.
static void test_unknown_edge_keeps_the_conversion(void)
{
	float x = -1, y = -1;
	edge_release_warp_point(0, 123.0f, 456.0f, 800, 600, &x, &y);
	CHECK(x == 123.0f && y == 456.0f);
	edge_release_warp_point(kEdgeLeft, 123.0f, 456.0f, 0, 0, &x, &y);
	CHECK(x == 123.0f && y == 456.0f);
}

int main(void)
{
	test_letterboxed_left_exit_lands_on_the_window_edge();
	test_right_exit_lands_on_the_far_edge_not_short_of_it();
	test_left_and_right_are_symmetric();
	test_top_and_bottom_snap_the_vertical_axis();
	test_out_of_window_conversion_is_clamped();
	test_unknown_edge_keeps_the_conversion();
	test_deliberate_push_releases();
	test_fast_flick_releases_after_dwell();
	test_all_four_edges();
	test_corner_pressure_is_not_combined_and_tie_is_stable();
	test_menu_bar_slam_does_not_release();
	test_push_before_dwell_does_not_release();
	test_drag_to_corner_does_not_release();
	test_moving_inward_clears_pressure();
	test_spaced_nudges_never_accumulate();
	test_disabled_never_releases();
	test_edge_mask_excludes();
	test_clamped_transport_does_not_run_the_model_to_the_edge();
	test_sync_at_edge_still_releases();
	test_repeated_sync_does_not_restart_the_dwell();
	test_sync_follows_a_jump();
	test_sync_clamps_out_of_range();
	test_sub_threshold_rate_never_releases();
	test_above_threshold_rate_releases_promptly();
	test_toggle_off_and_on_does_not_resume_pressure();
	test_mode_change_does_not_carry_pin_state();
	test_out_of_order_timestamp_keeps_authority();
	test_stationary_cursor_keeps_authority();
	test_stale_sync_falls_back_to_integration();
	test_live_sync_keeps_authority();
	test_position_is_clamped();
	test_absurd_delta_does_not_wrap();
	test_reset_seeds_position();
	test_screen_resize_clamps();
	test_zero_screen_is_inert();
	printf("test_edge_release: all %d checks passed\n", n_pass);
	return 0;
}
