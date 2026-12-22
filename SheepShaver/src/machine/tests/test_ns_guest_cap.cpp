/* Unit tests for ns_guest_cap.h (#2003): the NS_GUEST_CAP / NS_DETLOG budget grammar and the
 * shared stop predicate.
 *
 * WHY THESE EXIST.  A cap that parses to the wrong kind, or to a silent zero, runs an arm the
 * caller did not ask for: a typo'd work cap that fell back to "unset" would end by the wall
 * backstop while the launcher believed the arm stopped at a guest point.  So every malformed
 * spelling must be a refusal (-1), and the predicate must never fire before the cap.  These
 * tests say nothing about whether the emulator's check sites run; the [GUEST-CAP] REACHED
 * line and the detlog header's end_reason own that.
 */
#include "ns_guest_cap.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const unsigned CAP_KINDS = NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_TICKS) |
                                  NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_WORK);

static void test_parse(void)
{
	int k = -1;
	uint64_t v = 0;
	CHECK(ns_guest_cap_parse(NULL, CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == 0);
	CHECK(ns_guest_cap_parse("", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == 0);
	CHECK(ns_guest_cap_parse("ticks:6000", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == 1 &&
	      k == NS_GUEST_CAP_TICKS && v == 6000);
	CHECK(ns_guest_cap_parse("work:3159205455", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == 1 &&
	      k == NS_GUEST_CAP_WORK && v == 3159205455ull);
	CHECK(ns_guest_cap_parse("work:0x100", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == 1 && v == 256);
	/* A bare number has no kind unless the caller names one: NS_GUEST_CAP refuses it. */
	CHECK(ns_guest_cap_parse("6000", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("6000", NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_RECORDS),
	                         NS_GUEST_CAP_RECORDS, &k, &v) == 1 && k == NS_GUEST_CAP_RECORDS);
	/* Refusals. */
	CHECK(ns_guest_cap_parse("records:5", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("tick:5", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks:0", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks:", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks:-5", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks:5s", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks: 5", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
	CHECK(ns_guest_cap_parse("ticks:99999999999999999999999", CAP_KINDS, NS_GUEST_CAP_NONE,
	                         &k, &v) == -1);
	CHECK(ns_guest_cap_parse("WORK:5", CAP_KINDS, NS_GUEST_CAP_NONE, &k, &v) == -1);
}

static void test_reached(void)
{
	CHECK(!ns_guest_cap_reached(0, 0));           /* no cap never fires */
	CHECK(!ns_guest_cap_reached(999, 1000));      /* never early */
	CHECK(ns_guest_cap_reached(1000, 1000));
	CHECK(ns_guest_cap_reached(1001, 1000));      /* first observation at OR past */
	CHECK(ns_guest_cap_reached(UINT64_MAX, 1));
}

int main(void)
{
	test_parse();
	test_reached();
	CHECK(ns_guest_cap_kind_name(NS_GUEST_CAP_WORK)[0] == 'w');
	if (failures) {
		fprintf(stderr, "test_ns_guest_cap: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_guest_cap: all passed\n");
	return 0;
}
