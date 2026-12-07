/* Unit tests for NS_RTC_CLOCK (ns_rtc_clock.h, #2016).
 *
 * WHY THESE EXIST.  #2016: under NS_GUEST_CLOCK=cpu|work the guest calendar ran 9-62% slow
 * because it advanced on the paced seam.  These tests drive the exact arithmetic
 * timer_unix.cpp uses with a SIMULATED slow guest clock (guest time advancing at a fraction of
 * host time) and check that host mode tracks host time, vm mode tracks guest time, the
 * NS_RTC_EPOCH seed is respected in both, and the default matrix picks vm whenever a
 * determinism switch is armed.  They say nothing about whether main_unix.cpp passes the right
 * armed bits at boot; the `[RTC] clock=...` boot and exit lines are the in-band receipt.
 */
#include "ns_rtc_clock.h"
#include "ns_rtc_epoch.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void test_parse(void)
{
	CHECK(ns_rtc_clock_parse(NULL) == NS_RTC_CLOCK_REQ_UNSET);
	CHECK(ns_rtc_clock_parse("") == NS_RTC_CLOCK_REQ_UNSET);
	CHECK(ns_rtc_clock_parse("host") == NS_RTC_CLOCK_REQ_HOST);
	CHECK(ns_rtc_clock_parse("vm") == NS_RTC_CLOCK_REQ_VM);
	const char *bad[] = { "Host", "VM", "host ", " vm", "rt", "1", "0", "guest", "hostx" };
	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
		CHECK(ns_rtc_clock_parse(bad[i]) == NS_RTC_CLOCK_REQ_INVALID);
}

static void test_default_matrix(void)
{
	const char *why = NULL;
	/* Nothing armed: vm, i.e. the unchanged pre-#2016 behaviour (the seam is host time). */
	CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_UNSET, 0, 0, &why) == NS_RTC_CLOCK_VM);
	CHECK(why != NULL);
	/* Load fix only: host. */
	CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_UNSET, 1, 0, &why) == NS_RTC_CLOCK_HOST);
	/* Determinism only, and determinism + load fix (the #1994 nominal composition): vm. */
	CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_UNSET, 0, 1, &why) == NS_RTC_CLOCK_VM);
	CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_UNSET, 1, 1, &why) == NS_RTC_CLOCK_VM);
	/* Explicit requests override every default. */
	for (int lf = 0; lf <= 1; lf++)
		for (int det = 0; det <= 1; det++) {
			CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_HOST, lf, det, NULL) == NS_RTC_CLOCK_HOST);
			CHECK(ns_rtc_clock_resolve(NS_RTC_CLOCK_REQ_VM, lf, det, NULL) == NS_RTC_CLOCK_VM);
		}
}

/* A guest clock at `pct` percent of host rate (the #2016 SIGSTOP cells ran ~40-60%). */
static uint64_t slow_guest(uint64_t guest0, uint64_t host_elapsed_usec, unsigned pct)
{
	return guest0 + host_elapsed_usec * pct / 100u;
}

static void test_slow_guest_host_vs_vm(void)
{
	const uint32_t seed = 3061152000u;               /* NS_RTC_EPOCH pin used by the pin set */
	const uint64_t guest0 = 987654321ull, host0 = 5000000000ull;
	struct ns_rtc_clock host_c, vm_c;
	ns_rtc_clock_seed(&host_c, NS_RTC_CLOCK_HOST, seed, guest0, host0);
	ns_rtc_clock_seed(&vm_c, NS_RTC_CLOCK_VM, seed, guest0, host0);

	/* At the seed both read the seed exactly: the pin is respected in either mode. */
	CHECK(ns_rtc_clock_read(&host_c, guest0, host0) == seed);
	CHECK(ns_rtc_clock_read(&vm_c, guest0, host0) == seed);

	/* 600 s of host time with the guest clock at 40% of host rate. */
	const uint64_t he = 600ull * 1000000ull;
	const uint64_t g = slow_guest(guest0, he, 40), h = host0 + he;
	CHECK(ns_rtc_clock_read(&host_c, g, h) == seed + 600u);   /* host: real time */
	CHECK(ns_rtc_clock_read(&vm_c, g, h) == seed + 240u);     /* vm: guest time (the #2016 bug) */
	CHECK(ns_rtc_clock_host_ref(&vm_c, h) == seed + 600u);    /* the receipt's yardstick */

	/* Host mode ignores the guest clock entirely, even if it stalls (SIGSTOP-like). */
	CHECK(ns_rtc_clock_read(&host_c, guest0, h) == seed + 600u);
	/* vm mode ignores host time: a stalled guest keeps the RTC at the seed. */
	CHECK(ns_rtc_clock_read(&vm_c, guest0, h) == seed);

	/* Whole seconds, floored: 1.999999 s is 1. */
	CHECK(ns_rtc_clock_read(&host_c, guest0, host0 + 1999999ull) == seed + 1u);
	/* A clock read before its base counts 0, it does not wrap. */
	CHECK(ns_rtc_clock_read(&host_c, guest0, host0 - 1ull) == seed);
	CHECK(ns_rtc_clock_read(&vm_c, guest0 - 1ull, host0) == seed);
}

static void test_epoch_pin_end_to_end(void)
{
	/* The seed timer_unix.cpp passes comes from ns_rtc_epoch_parse when pinned; a host-mode
	 * RTC must start at that pin and not at the host date. */
	uint32_t pin = 0;
	CHECK(ns_rtc_epoch_parse("0xB6752380", &pin) == NS_RTC_EPOCH_ARMED);
	struct ns_rtc_clock c;
	ns_rtc_clock_seed(&c, NS_RTC_CLOCK_HOST, pin, 0, 42ull);
	CHECK(ns_rtc_clock_read(&c, 0, 42ull) == 0xB6752380u);
	CHECK(ns_rtc_clock_read(&c, 0, 42ull + 3000000ull) == 0xB6752380u + 3u);
	/* The mode can change after the seed without re-seeding (the bases are both kept). */
	c.mode = NS_RTC_CLOCK_VM;
	CHECK(ns_rtc_clock_read(&c, 7000000ull, 42ull + 3000000ull) == 0xB6752380u + 7u);
	CHECK(ns_rtc_clock_mode_name(NS_RTC_CLOCK_HOST)[0] == 'h');
	CHECK(ns_rtc_clock_mode_name(NS_RTC_CLOCK_VM)[0] == 'v');
}

int main(void)
{
	test_parse();
	test_default_matrix();
	test_slow_guest_host_vs_vm();
	test_epoch_pin_end_to_end();
	if (failures) {
		fprintf(stderr, "test_ns_rtc_clock: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_rtc_clock: all passed\n");
	return 0;
}
