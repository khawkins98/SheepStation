/*
 *  test_overcap_policy.cpp - Unit tests for the ADB over-cap motion policy.
 *
 *  The unit exists because one ADB Talk R0 report carries at most +/-511 units per
 *  axis, and a modern mouse overruns that by 10x on a fast flick (measured: peak
 *  arrival 5163 units in one ~11ms poll). What happens to the surplus decides
 *  whether the pointer under-travels (drop) or drifts after the hand stops (carry).
 *
 *  The contracts under test:
 *    - DROP loses the surplus and reports exactly how much (the loss must not be
 *      invisible -- an uncounted drop is what made a 120532-unit loss read as
 *      `units_discarded=0`).
 *    - BOUNDED CARRY recovers travel across polls but can never drain for longer
 *      than its bound, so drift is limited by construction.
 *    - the full_carry flag carries unconditionally (the NS_ADB_CARRY_EXCESS escape
 *      hatch). NOTE: this flag was also used for ABSOLUTE mode until #473 made that
 *      path closed-loop (Mac OS transforms the deltas, so subtracting the wire delta
 *      is not convergence). The flag's CONTRACT is still tested here; the
 *      absolute-mode caller is gone.
 */
#include "../../../shared/include/overcap_policy.h"

#include <assert.h>
#include <stdio.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define LIMIT 511

// Motion within the cap is delivered whole, drops nothing, and leaves no residue --
// under normal (non-flick) movement the policy must be inert whatever the mode.
static void test_under_cap_is_inert(void)
{
	for (int polls = 0; polls <= 3; polls++) {
		int rx = 100, ry = -40;
		const int dropped = overcap_settle(rx, ry, 100, -40, LIMIT, polls, false);
		CHECK(dropped == 0);
		CHECK(rx == 0 && ry == 0);
	}
}

// DROP: the surplus is gone, and the returned count is exactly what was lost.
static void test_drop_reports_its_loss(void)
{
	int rx = 5163, ry = 0;                       // the measured live peak arrival
	const int dropped = overcap_settle(rx, ry, LIMIT, 0, LIMIT, 0, false);
	CHECK(rx == 0 && ry == 0);
	CHECK(dropped == 5163 - LIMIT);              // 4652 units, ~90% of the flick
}

// DROP on both axes at once, negative direction: sign must not confuse the count.
static void test_drop_counts_both_axes_signed(void)
{
	int rx = -2000, ry = 1500;
	const int dropped = overcap_settle(rx, ry, -LIMIT, LIMIT, LIMIT, 0, false);
	CHECK(rx == 0 && ry == 0);
	CHECK(dropped == (2000 - LIMIT) + (1500 - LIMIT));
}

// BOUNDED CARRY: the surplus survives, but only up to the bound; the rest is
// dropped AND counted, so the instrument still sees the true loss.
static void test_bounded_carry_clamps_and_counts(void)
{
	int rx = 5163, ry = 0;
	const int dropped = overcap_settle(rx, ry, LIMIT, 0, LIMIT, 3, false);
	CHECK(rx == 3 * LIMIT);                      // 1533 retained, 3 polls' worth
	CHECK(ry == 0);
	CHECK(dropped == 5163 - LIMIT - 3 * LIMIT);  // remainder past the bound
}

// The bound is per-axis and sign-symmetric.
static void test_bounded_carry_is_symmetric(void)
{
	int rx = -5163, ry = -5163;
	const int dropped = overcap_settle(rx, ry, -LIMIT, -LIMIT, LIMIT, 2, false);
	CHECK(rx == -2 * LIMIT && ry == -2 * LIMIT);
	CHECK(dropped == 2 * (5163 - LIMIT - 2 * LIMIT));
}

// THE POINT OF THE UNIT: a bounded carry must fully drain within its bound.
// This is the drift contract -- an unbounded carry is what made the cursor sail on
// after the hand stopped, and "bounded" is only meaningful if the tail really ends.
static void test_bounded_carry_drains_within_its_bound(void)
{
	const int polls = 3;
	int rx = 100000, ry = 0;                     // absurd flick: far past any bound
	int dropped = overcap_settle(rx, ry, LIMIT, 0, LIMIT, polls, false);
	CHECK(dropped > 0);
	CHECK(rx == polls * LIMIT);

	// Hand has stopped: nothing new arrives. The backlog must be gone within
	// exactly `polls` further reports, and never grow.
	int drained = 0;
	for (int i = 0; i < polls; i++) {
		const int send = rx > LIMIT ? LIMIT : rx;
		const int before = rx;
		overcap_settle(rx, ry, send, 0, LIMIT, polls, false);
		CHECK(rx < before);                      // strictly draining, never stuck
		drained++;
		if (rx == 0) break;
	}
	CHECK(rx == 0);
	CHECK(drained <= polls);                     // tail bounded => drift bounded
}

// Unbounded carry (the NS_ADB_CARRY_EXCESS hatch) keeps everything. Historically also
// used by absolute mode; see the header note on #473 for why that caller was removed.
static void test_full_carry_keeps_everything(void)
{
	int rx = 5163, ry = -900;
	const int dropped = overcap_settle(rx, ry, LIMIT, -LIMIT, LIMIT, 0, true);
	CHECK(dropped == 0);
	CHECK(rx == 5163 - LIMIT);
	CHECK(ry == -900 + LIMIT);
}

// full_carry must win over carry_polls: a caller asking for unbounded carry must not
// silently get a bounded one.
static void test_full_carry_overrides_bound(void)
{
	int rx = 100000, ry = 0;
	const int dropped = overcap_settle(rx, ry, LIMIT, 0, LIMIT, 1, true);
	CHECK(dropped == 0);
	CHECK(rx == 100000 - LIMIT);                 // NOT clamped to the bound
}

// The classic 7-bit report has a much lower cap; the policy must key off the
// caller's limit rather than assuming the extended one.
static void test_classic_limit_is_honoured(void)
{
	int rx = 500, ry = 0;
	const int dropped = overcap_settle(rx, ry, 63, 0, 63, 2, false);
	CHECK(rx == 2 * 63);
	CHECK(dropped == 500 - 63 - 2 * 63);
}

int main(void)
{
	test_under_cap_is_inert();
	test_drop_reports_its_loss();
	test_drop_counts_both_axes_signed();
	test_bounded_carry_clamps_and_counts();
	test_bounded_carry_is_symmetric();
	test_bounded_carry_drains_within_its_bound();
	test_full_carry_keeps_everything();
	test_full_carry_overrides_bound();
	test_classic_limit_is_honoured();
	printf("test_overcap_policy: %d checks passed\n", n_pass);
	return 0;
}
