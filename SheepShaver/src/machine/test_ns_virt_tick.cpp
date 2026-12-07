/* Unit tests for the NS_VIRT_TICK deadline arithmetic and parse contract (ns_virt_tick.h, #1950).
 *
 * WHY THESE EXIST.  The switch only helps determinism if (a) a malformed setting refuses rather
 * than silently running the host tick, (b) a deadline never fires early (rounded up), (c) the
 * unit at which a deadline is crossed depends only on the sequence of units added, not on how
 * the adds were grouped between polls, and (d) an idle warp lands exactly on the deadline and
 * never moves the counter backwards.  These run offline.  They say nothing about whether the
 * emulator's lanes call ns_virt_tick_add at the documented sites, or whether the tick body ran
 * on the CPU thread; the boot-log lines `[VIRT-TICK] deadline #n taken on CPU thread` and
 * `[VIRT-TICK] REPORT ... sum_check=OK` are the in-band receipts for that.
 */
#include "ns_virt_tick.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void reset_state(uint64_t units)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	*s = ns_virt_tick_rt();
	s->units = units;
	s->tick_deadline = ns_virt_tick_next_deadline(0, units);
	s->dec_deadline = UINT64_MAX;
	ns_virt_tick_rearm(s);
	s->armed = 1;
}

/* The DEC-write hook as main_unix.cpp's vt_dec_arm_work applies it (#1950 increment 2). */
static void model_dec_arm(uint64_t work_deadline)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->dec_deadline = work_deadline;
	s->dec_arms++;
	ns_virt_tick_rearm(s);
}

/* The poll model: what ns_virt_tick_cpu_poll does to the counter state (main_unix.cpp),
 * without the guest-visible body.  Kept in step with that function by hand. */
static bool model_poll(void)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	if (s->work < s->deadline) { s->spurious++; return false; }
	if (s->tb_armed && s->work >= s->dec_deadline) {   /* DEC first, as in main_unix.cpp */
		s->dec_deadline = UINT64_MAX;
		s->dec_taken++;
		ns_virt_tick_rearm(s);
	}
	if (s->work < s->tick_deadline)
		return s->work >= s->deadline;
	s->consumed++;
	s->tick_deadline = ns_virt_tick_next_deadline(s->consumed, s->units);
	ns_virt_tick_rearm(s);
	s->delivered++;
	return s->work >= s->deadline;
}

static void test_parse_mode(void)
{
	CHECK(ns_virt_tick_parse_mode(NULL) == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tick_parse_mode("") == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tick_parse_mode("off") == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tick_parse_mode("0") == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tick_parse_mode("icount") == NS_VIRT_TICK_ARMED);
	CHECK(ns_virt_tick_parse_mode("ICOUNT") == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_mode("1") == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_mode("icount ") == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_mode("host") == NS_VIRT_TICK_INVALID);
}

static void test_parse_units(void)
{
	uint64_t v = 7;
	CHECK(ns_virt_tick_parse_units(NULL, &v) == NS_VIRT_TICK_UNSET && v == 7);
	CHECK(ns_virt_tick_parse_units("", &v) == NS_VIRT_TICK_UNSET && v == 7);
	CHECK(ns_virt_tick_parse_units("1", &v) == NS_VIRT_TICK_ARMED && v == 1);
	CHECK(ns_virt_tick_parse_units("250000", &v) == NS_VIRT_TICK_ARMED && v == 250000);
	CHECK(ns_virt_tick_parse_units("1000000000000", &v) == NS_VIRT_TICK_ARMED);
	CHECK(ns_virt_tick_parse_units("1000000000001", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units("0", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units("-5", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units(" 5", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units("5x", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units("0x10", &v) == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tick_parse_units("99999999999999999999999", &v) == NS_VIRT_TICK_INVALID);
}

static void test_rate_rounds_up(void)
{
	/* The stated default: 6,015,000 units per nominal second at 60.15 Hz = 100,000 exactly. */
	CHECK(ns_virt_tick_default_units() == 100000u);
	/* Non-integer quotients round UP (never fire early): 1000 units/s at 60.15 Hz = 16.6.. */
	CHECK(ns_virt_tick_units_per_tick(1000, 60150) == 17u);
	CHECK(ns_virt_tick_units_per_tick(60150, 60150) == 1000u);
	CHECK(ns_virt_tick_units_per_tick(1, 60150) == 1u);
	CHECK(ns_virt_tick_units_per_tick(1000, 0) == 0u);
}

static void test_deadlines_and_reads(void)
{
	CHECK(ns_virt_tick_next_deadline(0, 100) == 100u);
	CHECK(ns_virt_tick_next_deadline(4, 100) == 500u);
	CHECK(ns_virt_tick_next_deadline(UINT64_MAX / 2, 4) == UINT64_MAX);   /* saturates */
	CHECK(ns_virt_tick_elapsed(99, 100) == 0u);    /* reads round DOWN */
	CHECK(ns_virt_tick_elapsed(100, 100) == 1u);
	CHECK(ns_virt_tick_elapsed(299, 100) == 2u);
	CHECK(ns_virt_tick_elapsed(5, 0) == 0u);
}

/* The determinism property: the crossing unit is a function of the unit sequence only.  Two
 * "runs" add the same 1,000 units, one per call, but poll at different points (as a host
 * flag would make the JIT dispatcher poll at different points).  Polls between crossings
 * find nothing; the deadline is taken at the first poll after the same unit in both. */
static void test_crossing_is_grouping_invariant(void)
{
	uint64_t crossed_a[16], crossed_b[16];
	int na = 0, nb = 0;
	for (int run = 0; run < 2; run++) {
		reset_state(100);
		for (uint64_t unit = 1; unit <= 1000; unit++) {
			const bool due = ns_virt_tick_add(unit % 3 == 0 ? NS_VIRT_TICK_LANE_JIT
			                                                 : NS_VIRT_TICK_LANE_INTERP, 1);
			/* The flag is raised by the unit that crossed; that unit's value is the fact. */
			if (due) {
				if (run == 0) crossed_a[na++] = unit; else crossed_b[nb++] = unit;
				model_poll();
			} else if ((run == 1 && unit % 7 == 0) || (run == 0 && unit % 13 == 0)) {
				model_poll();   /* an unrelated poll: must be a no-op */
			}
		}
		CHECK(ns_virt_tick_lanes_consistent(ns_virt_tick_state()));
	}
	CHECK(na == 10 && nb == 10);
	for (int i = 0; i < na && i < nb; i++) {
		CHECK(crossed_a[i] == crossed_b[i]);
		CHECK(crossed_a[i] == (uint64_t)(i + 1) * 100u);
	}
}

static void test_catch_up_one_per_poll(void)
{
	/* A counter that jumped two deadlines at once (e.g. a tiny units setting) takes one
	 * deadline per poll and reports that another is due. */
	reset_state(10);
	ns_virt_tick_add(NS_VIRT_TICK_LANE_CACHED, 25);
	CHECK(model_poll() == true);    /* took 10, 20 is due */
	CHECK(model_poll() == false);   /* took 20, 30 not due */
	CHECK(ns_virt_tick_state()->consumed == 2);
	CHECK(model_poll() == false);   /* spurious */
	CHECK(ns_virt_tick_state()->spurious == 1);
	CHECK(ns_virt_tick_state()->consumed == 2);
}

static void test_warp(void)
{
	CHECK(ns_virt_tick_warp_target(40, 100) == 100u);
	CHECK(ns_virt_tick_warp_target(100, 100) == 100u);
	CHECK(ns_virt_tick_warp_target(150, 100) == 150u);   /* never backwards */

	/* The nap path as main_unix.cpp's ns_virt_tick_cpu_nap_warp applies it: the warp is
	 * accounted separately so the lane sum still closes. */
	reset_state(100);
	ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 40);
	ns_virt_tick_rt *s = ns_virt_tick_state();
	const uint64_t to = ns_virt_tick_warp_target(s->work, s->deadline);
	s->warps++;
	s->warp_units += to - s->work;
	s->work = to;
	CHECK(s->work == 100u && s->warp_units == 60u);
	CHECK(ns_virt_tick_lanes_consistent(s));
	CHECK(model_poll() == false && s->consumed == 1 && s->deadline == 200u);
	/* A lane that bypassed the add would break the witness. */
	s->work += 1;
	CHECK(!ns_virt_tick_lanes_consistent(s));
}

/* ---- #1950 increment 2: NS_VIRT_TB=icount -------------------------------------------- */

static void test_tb_parse_and_rate(void)
{
	CHECK(ns_virt_tb_parse_mode(NULL) == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tb_parse_mode("off") == NS_VIRT_TICK_UNSET);
	CHECK(ns_virt_tb_parse_mode("icount") == NS_VIRT_TICK_ARMED);
	CHECK(ns_virt_tb_parse_mode("1") == NS_VIRT_TICK_INVALID);
	CHECK(ns_virt_tb_parse_mode("host") == NS_VIRT_TICK_INVALID);
	uint64_t num = 0, den = 0;
	CHECK(ns_virt_tb_rate(25000000u, 100000u, &num, &den));
	/* One nominal guest second (units x 60.15) is exactly TimebaseSpeed TB ticks. */
	CHECK(ns_virt_tb_from_work(6015000u, num, den) == 25000000u);
	/* NS_VIRT_TICK_UNITS rescales TB with the tick: 60.15 ticks' worth is still 1 s of TB. */
	uint64_t n2 = 0, d2 = 0;
	CHECK(ns_virt_tb_rate(25000000u, 1000u, &n2, &d2));
	CHECK(ns_virt_tb_from_work(60150u, n2, d2) == 25000000u);
	CHECK(!ns_virt_tb_rate(25000000u, 0, &n2, &d2));
	CHECK(!ns_virt_tb_rate(25000000u, NS_VIRT_TICK_UNITS_MAX + 1, &n2, &d2));
	/* Reads DOWN, deadlines UP, and they are exact inverses at the boundary: the deadline
	 * for target T is the first work value whose read reaches T. */
	int exact = 1;
	for (uint64_t t = 0; t < 5000; t++) {
		const uint64_t w = ns_virt_tb_work_deadline(t, num, den);
		if (ns_virt_tb_from_work(w, num, den) < t) exact = 0;
		if (w > 0 && ns_virt_tb_from_work(w - 1, num, den) >= t) exact = 0;
	}
	CHECK(exact);
	CHECK(ns_virt_tb_work_deadline(UINT64_MAX, 1, UINT64_MAX) == UINT64_MAX);   /* saturates */
	CHECK(ns_virt_tb_work_deadline(5, 0, 1) == UINT64_MAX);
	/* No wrap at large work values (hours of nominal time). */
	CHECK(ns_virt_tb_from_work(6015000ull * 36000ull, num, den) == 25000000ull * 36000ull);
	/* Nominal ns: the nap ceiling, and the NS_VIRT_CLOCK=icount seam (#1998). */
	CHECK(ns_virt_tick_units_to_nominal_ns(6015000u, 100000u) == 1000000000u);
	CHECK(ns_virt_tick_units_to_nominal_ns(100000u, 100000u) == 16625103u);   /* 1/60.15 s */
	CHECK(ns_virt_tick_units_to_nominal_ns(5, 0) == 0u);
	/* #1998: the seam and the work TB are one clock.  Same origin (0 at work 0), monotone, and
	 * the TB implied by the seam's ns is the work TB to within the one extra floor (<= 1 TB
	 * tick), at small and at hours-large work values, at the default and a rescaled
	 * units_per_tick.  The VIA sample floor(ns x 783360 / 1e9) is then monotone too. */
	const uint64_t upts[2] = { 100000u, 250000u };
	for (int k = 0; k < 2; k++) {
		uint64_t nk = 0, dk = 0;
		CHECK(ns_virt_tb_rate(25000000u, upts[k], &nk, &dk));
		CHECK(ns_virt_tick_units_to_nominal_ns(0, upts[k]) == 0u);
		int agree = 1, mono = 1;
		uint64_t prev_ns = 0, prev_via = 0;
		const uint64_t bases[2] = { 0u, 6015000ull * 36000ull };
		for (int b = 0; b < 2; b++) {
			for (uint64_t w = bases[b]; w < bases[b] + 200000u; w += 7) {
				const uint64_t ns = ns_virt_tick_units_to_nominal_ns(w, upts[k]);
				const uint64_t tb = ns_virt_tb_from_work(w, nk, dk);
				const uint64_t tb_from_ns =
				    (uint64_t)(((unsigned __int128)ns * 25000000u) / 1000000000u);
				if (tb_from_ns > tb || tb - tb_from_ns > 1) agree = 0;
				const uint64_t via = (uint64_t)(((unsigned __int128)ns * 783360u) / 1000000000u);
				if (w != bases[b] || b == 0) {
					if (ns < prev_ns || via < prev_via) mono = 0;
				}
				prev_ns = ns;
				prev_via = via;
			}
		}
		CHECK(agree);
		CHECK(mono);
	}
}

static void test_combined_deadline(void)
{
	CHECK(ns_virt_tick_combined_deadline(100, UINT64_MAX) == 100u);
	CHECK(ns_virt_tick_combined_deadline(100, 40) == 40u);
	CHECK(ns_virt_tick_combined_deadline(100, 100) == 100u);
	/* Unarmed TB: a stray dec_deadline is ignored by rearm, so the tick-only arm is unchanged. */
	reset_state(100);
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->dec_deadline = 10;
	ns_virt_tick_rearm(s);
	CHECK(s->deadline == 100u);
	/* Armed: the DEC deadline is taken at its own crossing, the tick at its own, in order. */
	reset_state(100);
	s->tb_armed = 1;
	model_dec_arm(30);
	CHECK(s->deadline == 30u);
	CHECK(!ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 29));
	CHECK(ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 1));          /* unit 30 crosses */
	CHECK(model_poll() == false);
	CHECK(s->dec_taken == 1 && s->consumed == 0 && s->deadline == 100u);
	/* A DEC deadline past the tick: the tick first, then the DEC. */
	model_dec_arm(150);
	CHECK(ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 70));         /* work 100 */
	CHECK(model_poll() == false && s->consumed == 1 && s->deadline == 150u);
	CHECK(ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 50));
	CHECK(model_poll() == false && s->dec_taken == 2 && s->deadline == 200u);
	/* Both due at one poll: both taken by that poll. */
	model_dec_arm(200);
	CHECK(ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 50));
	CHECK(model_poll() == false && s->dec_taken == 3 && s->consumed == 2);
	/* A rewrite replaces a pending deadline (the old one must never fire). */
	model_dec_arm(260);
	model_dec_arm(290);
	CHECK(!ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 60));        /* work 260: old deadline */
	CHECK(ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 30));         /* work 290 */
	CHECK(model_poll() == false && s->dec_taken == 4);
	CHECK(ns_virt_tick_lanes_consistent(s));
}

/* Grouping invariance with DEC deadlines too: the DEC crossings depend only on the units. */
static void test_dec_crossing_is_grouping_invariant(void)
{
	uint64_t a[64], b[64];
	int na = 0, nb = 0;
	for (int run = 0; run < 2; run++) {
		reset_state(100);
		ns_virt_tick_rt *s = ns_virt_tick_state();
		s->tb_armed = 1;
		uint64_t next_write = 5;
		for (uint64_t unit = 1; unit <= 1000; unit++) {
			if (unit == next_write) {                    /* the guest re-arms DEC by path */
				model_dec_arm(unit + 37);
				next_write = unit + 45;
			}
			const uint64_t taken_before = s->dec_taken;
			const bool due = ns_virt_tick_add(NS_VIRT_TICK_LANE_CACHED, 1);
			if (due) {
				model_poll();
				if (s->dec_taken != taken_before) {
					if (run == 0) a[na++] = unit; else b[nb++] = unit;
				}
			} else if ((run == 0 && unit % 11 == 0) || (run == 1 && unit % 3 == 0)) {
				model_poll();
			}
		}
	}
	CHECK(na > 10 && na == nb);
	int same = 1;
	for (int i = 0; i < na && i < nb; i++)
		if (a[i] != b[i]) same = 0;
	CHECK(same);
}

static void test_warp_targets_dec(void)
{
	/* The nap warps to min(tick, DEC): a DEC due before the tick is the target. */
	reset_state(100);
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->tb_armed = 1;
	ns_virt_tick_add(NS_VIRT_TICK_LANE_JIT, 10);
	model_dec_arm(35);
	const uint64_t to = ns_virt_tick_warp_target(s->work, s->deadline);
	CHECK(to == 35u);
	s->warp_units += to - s->work;
	s->work = to;
	CHECK(model_poll() == false && s->dec_taken == 1 && s->consumed == 0);
	CHECK(ns_virt_tick_lanes_consistent(s));
	/* No DEC armed: the tick. */
	CHECK(ns_virt_tick_warp_target(s->work, s->deadline) == 100u);
}

ns_virt_tick_rt *ns_virt_tick_test_state_from_tu2(void);
bool ns_virt_tick_test_armed_from_tu2(void);

/* One instance across translation units: arming in one TU must be visible in another. */
static void test_state_is_shared_across_tus(void)
{
	reset_state(100);
	CHECK(ns_virt_tick_test_state_from_tu2() == ns_virt_tick_state());
	CHECK(ns_virt_tick_test_armed_from_tu2());
	ns_virt_tick_state()->armed = 0;
	CHECK(!ns_virt_tick_test_armed_from_tu2());
}

int main(void)
{
	test_state_is_shared_across_tus();
	test_parse_mode();
	test_parse_units();
	test_rate_rounds_up();
	test_deadlines_and_reads();
	test_crossing_is_grouping_invariant();
	test_catch_up_one_per_poll();
	test_warp();
	test_tb_parse_and_rate();
	test_combined_deadline();
	test_dec_crossing_is_grouping_invariant();
	test_warp_targets_dec();
	if (failures) {
		fprintf(stderr, "test_ns_virt_tick: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_virt_tick: all passed\n");
	return 0;
}
