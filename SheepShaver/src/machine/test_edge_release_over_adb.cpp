/*
 *  test_edge_release_over_adb.cpp - the edge gesture driven through a simulated
 *  ADB mouse transport (#430, #574).
 *
 *  WHY THIS EXISTS, AND WHY IT IS NOT IN test_edge_release.cpp
 *
 *  This feature has regressed twice, and BOTH regressions lived at the seam
 *  between the tracker and the emulator, where a test of the pure class cannot
 *  see them:
 *
 *    (a) the tracker integrated host deltas to model the guest cursor. The ADB
 *        Talk report carries at most +/-63 units per axis per poll and DROPS the
 *        surplus by design (#428: real ADB mice under-travel on a fast flick),
 *        so the model raced ahead of the pointer the user could see.
 *    (b) the freshness counter advanced only when the cursor MOVED, so a cursor
 *        pinned at an edge -- the gesture's defining state -- looked like a dead
 *        feed and silently dropped back to (a)'s model.
 *
 *  Adversarial review (2026-08-01) showed that the "regression tests" written
 *  for each of those would still pass with the regression reintroduced. They
 *  asserted that sync_position() wins WHEN CALLED; neither could detect a caller
 *  that stops calling it, or a transport that under-delivers.
 *
 *  So this file does not test a scenario. It drives the tracker through a model
 *  of the real transport and asserts an INVARIANT that (a) violates by
 *  construction:
 *
 *      the modelled position must never lead the guest cursor
 *
 *  Any future change that reintroduces integration as the position source, or
 *  that starves the sync feed, breaks this invariant on the first fast flick.
 *  It is a property test, so it survives redesign of the gesture itself.
 */
#include "../../../shared/include/edge_release.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static const int W = 640, H = 480;
static const int DWELL = 250, PUSH = 80;

// The wire limit of one classic ADB Talk R0 report: 7-bit signed per axis.
// Handler 4 (extended) raises this to +/-511; both under-deliver a fast flick,
// which is the point.
static const int ADB_CLASSIC_LIMIT = 63;

/*
 *  A model of the transport, deliberately faithful on the one property that
 *  matters: what the guest RECEIVES is clamped, and the surplus is GONE. It is
 *  not banked, because a real ADB mouse cannot bank motion (#428 rejected
 *  carrying it -- that manufactures post-gesture drift).
 */
struct AdbTransport {
	int guest_x, guest_y;
	int limit;

	AdbTransport(int x, int y, int lim = ADB_CLASSIC_LIMIT)
		: guest_x(x), guest_y(y), limit(lim) { }

	// One poll: deliver up to `limit` per axis of the pending host motion and
	// discard the rest. Returns nothing -- the surplus is not observable,
	// which is exactly why a host-side model cannot reconstruct it.
	void poll(int host_dx, int host_dy, int screen_w, int screen_h)
	{
		int dx = host_dx, dy = host_dy;
		if (dx < -limit) dx = -limit;
		if (dx >  limit) dx =  limit;
		if (dy < -limit) dy = -limit;
		if (dy >  limit) dy =  limit;
		guest_x += dx;
		guest_y += dy;
		if (guest_x < 0) guest_x = 0;
		if (guest_y < 0) guest_y = 0;
		if (guest_x > screen_w - 1) guest_x = screen_w - 1;
		if (guest_y > screen_h - 1) guest_y = screen_h - 1;
	}
};

// THE INVARIANT. "Leading" means the tracker believes the pointer is closer to
// an edge than the guest cursor actually is -- the state that produced the
// reported "it stalls, then ejects".
static void check_does_not_lead(const EdgeReleaseTracker &t, const AdbTransport &bus)
{
	CHECK(t.x() == bus.guest_x);
	CHECK(t.y() == bus.guest_y);
}

// A randomized fast-flick workout. Every poll the host asks for far more travel
// than the wire can carry; the tracker must track what LANDED, not what was
// asked for.
static void test_fast_flicks_never_lead_the_guest(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2);

	// Deterministic pseudo-random: reproducible, and no Date/rand seeding.
	unsigned state = 0x430u;
	uint64_t now = 1000;

	for (int i = 0; i < 4000; i++) {
		state = state * 1664525u + 1013904223u;
		// Host deltas spanning "sub-pixel" through "violent flick" (the measured
		// peak arrival for one poll in a real session was 855 units).
		const int mag = (int)((state >> 16) % 900u);
		const int sign_x = (state & 1u) ? 1 : -1;
		const int sign_y = (state & 2u) ? 1 : -1;
		const int hdx = ((state & 4u) ? mag : 0) * sign_x;
		const int hdy = ((state & 8u) ? mag : 0) * sign_y;

		now += 11;						// ~91Hz poll cadence
		bus.poll(hdx, hdy, W, H);		// what the guest ACTUALLY got
		t.sync_position(bus.guest_x, bus.guest_y, now);
		t.motion(hdx, hdy, now);		// what the host ASKED for

		check_does_not_lead(t, bus);
	}
}

// The invariant must hold for the extended (handler 4, +/-511) protocol too:
// more headroom, same class of under-delivery.
static void test_extended_protocol_also_never_leads(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2, 511);

	uint64_t now = 1000;
	for (int i = 0; i < 500; i++) {
		now += 11;
		bus.poll(-900, 0, W, H);
		t.sync_position(bus.guest_x, bus.guest_y, now);
		t.motion(-900, 0, now);
		check_does_not_lead(t, bus);
	}
}

// The failure mode in the user's own words: a fast flick toward an edge must not
// release while the guest cursor is still far from it. Fifteen polls of 855
// units deliver 15*63 = 945 units, so from the centre of a 640-wide screen the
// guest cursor arrives at the edge no sooner than poll 6 -- and an integrating
// model arrives on poll 1.
static void test_no_release_while_the_guest_cursor_is_mid_screen(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2);

	uint64_t now = 1000;
	for (int i = 0; i < 4; i++) {		// still short of the edge
		now += 11;
		bus.poll(-855, 0, W, H);
		t.sync_position(bus.guest_x, bus.guest_y, now);
		const bool released = t.motion(-855, 0, now);
		CHECK(bus.guest_x > 0);			// the premise: guest is NOT at the edge
		CHECK(!released);				// so releasing would be wrong
	}
}

// ...and once the guest cursor really has arrived, the gesture still works.
// Without this, "never release" would be satisfiable by never releasing at all.
static void test_release_still_possible_once_the_guest_arrives(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2);

	uint64_t now = 1000;
	bool released = false;
	for (int i = 0; i < 200 && !released; i++) {
		now += 11;
		bus.poll(-855, 0, W, H);
		t.sync_position(bus.guest_x, bus.guest_y, now);
		released = t.motion(-855, 0, now);
	}
	CHECK(released);
	CHECK(bus.guest_x == 0);			// and only with the guest AT the edge
	CHECK(t.broke_edge() == kEdgeLeft);
}

// Regression (b) in transport terms: while the gesture runs, the guest cursor is
// pinned and stops changing. The feed is still alive -- the poll still happens --
// and authority must survive on those unchanged samples for as long as the user
// pushes. A publisher that only reports MOVEMENT starves this.
static void test_pinned_cursor_keeps_authority_across_polls(void)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2);

	uint64_t now = 1000;
	// Drive to the edge first.
	for (int i = 0; i < 20; i++) {
		now += 11;
		bus.poll(-855, 0, W, H);
		t.sync_position(bus.guest_x, bus.guest_y, now);
		t.motion(-855, 0, now);
	}
	CHECK(bus.guest_x == 0);

	// Now hold there for two seconds of polls. guest_x never changes again.
	for (int i = 0; i < 180; i++) {
		now += 11;
		bus.poll(-855, 0, W, H);		// still pushing; guest cannot move further
		t.sync_position(bus.guest_x, bus.guest_y, now);
		t.motion(-855, 0, now);
		CHECK(t.position_is_from_guest());
	}
}

/*
 *  Regression (b) at the seam: the PUBLISHER POLICY.
 *
 *  (b) was that the publisher advanced its freshness counter only when the
 *  observed cursor CHANGED, so the consumer stopped re-syncing while the cursor
 *  was pinned. That policy lives in shared/adb.cpp and shared/SDL/video_sdl3.cpp,
 *  neither of which this pure test can reach -- adb.cpp needs a configured tree
 *  (sysdeps.h/cpu_emulation.h/prefs.h), so a publisher-level test belongs in the
 *  Makefile's TESTS_NEEDS_CONFIG tier and would not run in CI. Tracked in #574.
 *
 *  What CAN be pinned here is the requirement the policy has to satisfy, by
 *  modelling both policies against the state that matters. This is what makes
 *  the rationale executable rather than a comment: if anyone reworks the tracker
 *  so that change-only publishing looks adequate, this fails and forces the
 *  argument to be had again.
 */
static bool run_pinned_hold(bool publish_only_on_change)
{
	EdgeReleaseTracker t;
	t.configure(true, DWELL, PUSH, kEdgeAll);
	t.reset(W, H, W / 2, H / 2, 1000);
	AdbTransport bus(W / 2, H / 2);

	uint64_t now = 1000;
	int last_x = -1, last_y = -1;
	for (int i = 0; i < 200; i++) {
		now += 11;
		bus.poll(-855, 0, W, H);
		const bool changed = (bus.guest_x != last_x || bus.guest_y != last_y);
		last_x = bus.guest_x; last_y = bus.guest_y;
		if (!publish_only_on_change || changed)
			t.sync_position(bus.guest_x, bus.guest_y, now);
		t.motion(-855, 0, now);
	}
	return t.position_is_from_guest();
}

static void test_publisher_must_report_every_observation(void)
{
	// Publishing every observation keeps the tracker on the guest cursor for as
	// long as the user pushes -- the required behaviour.
	CHECK(run_pinned_hold(false));

	// Publishing only on CHANGE starves it: the cursor is pinned, so there is
	// nothing to report, and the tracker falls back to the model this feature
	// exists to avoid. This is the shipped-and-reverted regression (b),
	// reproduced here so the reason is not lost.
	CHECK(!run_pinned_hold(true));
}

int main(void)
{
	test_publisher_must_report_every_observation();
	test_fast_flicks_never_lead_the_guest();
	test_extended_protocol_also_never_leads();
	test_no_release_while_the_guest_cursor_is_mid_screen();
	test_release_still_possible_once_the_guest_arrives();
	test_pinned_cursor_keeps_authority_across_polls();
	printf("test_edge_release_over_adb: all %d checks passed\n", n_pass);
	return 0;
}
