/*
 *  test_ns_nested_stuck.cpp - NS_NESTED_STUCK_MS decision (ns_nested_stuck.h).
 *
 *  Pins: disarmed and depth-1 polls never fire; a nested level fires once past
 *  the threshold only while an interrupt is pending; one receipt per depth-2
 *  episode; a new episode fires again; the process cap holds; the parser
 *  disarms on junk and clamps large values.
 */
#include "ns_nested_stuck.h"

#include <stdio.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

static const uint64_t MS = 1000000u;

int main()
{
	/* Parser. */
	CHECK(NsNestedStuckParseMs(NULL) == 0);
	CHECK(NsNestedStuckParseMs("") == 0);
	CHECK(NsNestedStuckParseMs("0") == 0);
	CHECK(NsNestedStuckParseMs("abc") == 0);
	CHECK(NsNestedStuckParseMs("500ms") == 0);
	CHECK(NsNestedStuckParseMs("-5") == 0);
	CHECK(NsNestedStuckParseMs("2000") == 2000);
	CHECK(NsNestedStuckParseMs("99999999999") == NS_NESTED_STUCK_MAX_MS);

	/* Disarmed: never fires, state untouched, whatever the inputs. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		uint64_t el = 7;
		CHECK(NsNestedStuckCheck(&st, 0, 3, 1, 1, 0, 100000 * MS, &el) == NS_NSTUCK_DISARMED);
		CHECK(el == 0 && st.fired == 0 && st.max_elapsed_ms == 0);
	}
	/* Depth 1 (the only deliverable depth) and an unrecorded level never fire. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		CHECK(NsNestedStuckCheck(&st, 1000, 1, 1, 5, 0, 100000 * MS, NULL) == NS_NSTUCK_NOT_NESTED);
		CHECK(NsNestedStuckCheck(&st, 1000, 0, 1, 5, 0, 100000 * MS, NULL) == NS_NSTUCK_NOT_NESTED);
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 1, 0, 0, 100000 * MS, NULL) == NS_NSTUCK_NOT_NESTED);
		CHECK(st.fired == 0);
	}
	/* Nested, past the threshold, nothing pending: no fire, age still reported. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		uint64_t el = 0;
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 0, 1, 10 * MS, 5010 * MS, &el) == NS_NSTUCK_NOT_PENDING);
		CHECK(el == 5000 && st.fired == 0 && st.max_elapsed_ms == 0);
	}
	/* One episode: below, then exactly at threshold fires once, then ALREADY. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		uint64_t el = 0;
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 1, 42, 0, 999 * MS, &el) == NS_NSTUCK_BELOW);
		CHECK(el == 999 && st.max_elapsed_ms == 999);
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 1, 42, 0, 1000 * MS, &el) == NS_NSTUCK_FIRE);
		CHECK(st.fired == 1 && st.reported_serial == 42);
		/* deeper levels inside the same depth-2 episode do not re-fire */
		CHECK(NsNestedStuckCheck(&st, 1000, 3, 1, 42, 0, 9000 * MS, &el) == NS_NSTUCK_ALREADY);
		CHECK(st.fired == 1 && st.max_elapsed_ms == 9000);
		/* a new depth-2 episode fires again */
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 1, 43, 9000 * MS, 9500 * MS, &el) == NS_NSTUCK_BELOW);
		CHECK(NsNestedStuckCheck(&st, 1000, 2, 1, 43, 9000 * MS, 10000 * MS, &el) == NS_NSTUCK_FIRE);
		CHECK(st.fired == 2);
	}
	/* Clock going backwards (should not happen with a monotonic clock) reads as age 0. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		uint64_t el = 1;
		CHECK(NsNestedStuckCheck(&st, 1, 2, 1, 1, 50 * MS, 10 * MS, &el) == NS_NSTUCK_BELOW);
		CHECK(el == 0);
	}
	/* Process cap. */
	{
		NsNestedStuckState st = { 0, 0, 0 };
		for (uint64_t s = 1; s <= NS_NESTED_STUCK_CAP; s++)
			CHECK(NsNestedStuckCheck(&st, 10, 2, 1, s, 0, 20 * MS, NULL) == NS_NSTUCK_FIRE);
		CHECK(st.fired == NS_NESTED_STUCK_CAP);
		CHECK(NsNestedStuckCheck(&st, 10, 2, 1, 1000, 0, 20 * MS, NULL) == NS_NSTUCK_CAPPED);
		CHECK(st.fired == NS_NESTED_STUCK_CAP);
	}

	if (g_fail)
		return 1;
	printf("test_ns_nested_stuck: PASS\n");
	return 0;
}
