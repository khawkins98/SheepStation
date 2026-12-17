/*
 * Standalone unit tests for cpu_pace.h (4 ms duty-cycle CPU speed pacer).
 */

#include "cpu_pace.h"

#include <cassert>
#include <cstdio>

static void test_bypass_at_100_and_bounds()
{
	CpuPaceState st = { 123456ull, 789012ull };
	uint64_t rest = 999ull;
	assert(cpu_pace_step(&st, 100, 10000000ull, &rest) == 0);
	assert(rest == 0);
	assert(cpu_pace_step(&st, 0, 10000000ull, &rest) == 0);
	assert(rest == 0);
	assert(cpu_pace_step(&st, -5, 10000000ull, &rest) == 0);
	assert(rest == 0);
	assert(cpu_pace_step(&st, 150, 10000000ull, &rest) == 0);
	assert(rest == 0);
}

static void test_25_percent_run_rest_and_reset()
{
	CpuPaceState st = {};
	uint64_t rest = 0;

	/* First step arms the 1 ms run budget (25% of 4 ms). */
	assert(cpu_pace_step(&st, 25, 1000000ull, &rest) == 0);
	assert(rest == 0);
	assert(st.deadline_ns == 2000000ull);

	/* Mid-slice: still allowed to run. */
	assert(cpu_pace_step(&st, 25, 1500000ull, &rest) == 0);
	assert(rest == 0);

	/* At deadline (1 ms run completed): rest = 3 ms. */
	assert(cpu_pace_step(&st, 25, 2000000ull, &rest) == 3000000ull);
	assert(rest == 3000000ull);
	assert(st.resume_ns == 5000000ull);
	assert(st.deadline_ns == 0);

	/* Early wakeup mid-rest returns remaining rest. */
	assert(cpu_pace_step(&st, 25, 3500000ull, &rest) == 1500000ull);
	assert(rest == 1500000ull);

	/* On-time resume at 5 ms starts next 1 ms slice cleanly. */
	assert(cpu_pace_step(&st, 25, 5000000ull, &rest) == 0);
	assert(rest == 0);
	assert(st.deadline_ns == 6000000ull);
	assert(st.resume_ns == 0);

	/* Reset clears both deadline and resume. */
	cpu_pace_reset(&st);
	assert(st.deadline_ns == 0);
	assert(st.resume_ns == 0);
}

static void test_overrun_and_rest_clamps()
{
	CpuPaceState st = {};
	uint64_t rest = 0;

	/* Start at 10%: run = 400 us, nominal rest = 3.6 ms. */
	assert(cpu_pace_step(&st, 10, 0ull, &rest) == 0);
	assert(st.deadline_ns == 400000ull);

	/* Huge 20 ms overrun clamps late to 8 ms and rest to 8 ms. */
	assert(cpu_pace_step(&st, 10, 20400000ull, &rest) == 8000000ull);
	assert(rest == 8000000ull);
	assert(st.resume_ns == 28400000ull);
}

static void test_late_wakeup_catchup_credit()
{
	CpuPaceState st = {};
	uint64_t rest = 0;

	/* 25%: 1 ms run, 3 ms rest -> resume_ns = 4 ms. */
	assert(cpu_pace_step(&st, 25, 0ull, &rest) == 0);
	assert(cpu_pace_step(&st, 25, 1000000ull, &rest) == 3000000ull);

	/* Wake 1.5 ms late (at 5.5 ms): credit = 1.5ms * 25 / 75 = 0.5 ms -> 1.5 ms run. */
	assert(cpu_pace_step(&st, 25, 5500000ull, &rest) == 0);
	assert(st.deadline_ns == 5500000ull + 1000000ull + 500000ull);

	/* Wake > 4 ms late (at 5 ms after resume): credit drops to 0. */
	cpu_pace_reset(&st);
	assert(cpu_pace_step(&st, 25, 0ull, &rest) == 0);
	assert(cpu_pace_step(&st, 25, 1000000ull, &rest) == 3000000ull);
	assert(cpu_pace_step(&st, 25, 8500000ull, &rest) == 0);
	assert(st.deadline_ns == 8500000ull + 1000000ull);

	/* High percentage (90%): credit clamped at 4 ms max. */
	cpu_pace_reset(&st);
	assert(cpu_pace_step(&st, 90, 0ull, &rest) == 0);
	assert(cpu_pace_step(&st, 90, 3600000ull, &rest) == 400000ull);
	/* resume_ns = 4_000_000; wake 3 ms late -> raw credit 3ms * 90 / 10 = 27 ms -> clamped to 4 ms. */
	assert(cpu_pace_step(&st, 90, 7000000ull, &rest) == 0);
	assert(st.deadline_ns == 7000000ull + 3600000ull + 4000000ull);
}

static void test_parse_percent_and_arming_word()
{
	int pct = 0;
	assert(cpu_pace_parse_percent("1", &pct) && pct == 1);
	assert(cpu_pace_parse_percent("25", &pct) && pct == 25);
	assert(cpu_pace_parse_percent("100", &pct) && pct == 100);
	assert(!cpu_pace_parse_percent("0", &pct));
	assert(!cpu_pace_parse_percent("101", &pct));
	assert(!cpu_pace_parse_percent("-5", &pct));
	assert(!cpu_pace_parse_percent("", &pct));
	assert(!cpu_pace_parse_percent("25%", &pct));
	assert(!cpu_pace_parse_percent(nullptr, &pct));

	assert(!ns_cpu_pace_armed());
	*ns_cpu_pace_armed_word() = 1;
	assert(ns_cpu_pace_armed());
	*ns_cpu_pace_armed_word() = 0;
	assert(!ns_cpu_pace_armed());
}

int main()
{
	test_bypass_at_100_and_bounds();
	test_25_percent_run_rest_and_reset();
	test_overrun_and_rest_clamps();
	test_late_wakeup_catchup_credit();
	test_parse_percent_and_arming_word();
	printf("test_cpu_pace: PASS\n");
	return 0;
}
