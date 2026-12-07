/* Unit tests for the NS_RTC_EPOCH parse contract (ns_rtc_epoch.h, #1942).
 *
 * WHY THESE EXIST.  The pin is only useful if a malformed value can never silently become a
 * different seed: two determinism runs must either agree on the seed or refuse to boot.  These
 * tests execute every outcome of the parser offline.  They say nothing about whether
 * timer_unix.cpp calls it at the right point, or about the guest reading the value; the
 * boot-log line `[RTC-EPOCH] ARMED` is the in-band receipt for that.
 */
#include "ns_rtc_epoch.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void test_unset(void)
{
	uint32_t v = 0xdeadbeefu;
	CHECK(ns_rtc_epoch_parse(NULL, &v) == NS_RTC_EPOCH_UNSET);
	CHECK(ns_rtc_epoch_parse("", &v) == NS_RTC_EPOCH_UNSET);
	/* UNSET must not write the output: the caller keeps its host seed. */
	CHECK(v == 0xdeadbeefu);
}

static void test_armed(void)
{
	uint32_t v = 0;
	/* 2001-01-01 00:00 in Mac seconds, a plausible pin for a 2001-era guest. */
	CHECK(ns_rtc_epoch_parse("3061152000", &v) == NS_RTC_EPOCH_ARMED);
	CHECK(v == 3061152000u);
	CHECK(ns_rtc_epoch_parse("0", &v) == NS_RTC_EPOCH_ARMED);
	CHECK(v == 0u);
	CHECK(ns_rtc_epoch_parse("4294967295", &v) == NS_RTC_EPOCH_ARMED);
	CHECK(v == 0xFFFFFFFFu);
	CHECK(ns_rtc_epoch_parse("0xB6752380", &v) == NS_RTC_EPOCH_ARMED);
	CHECK(v == 0xB6752380u);
	CHECK(ns_rtc_epoch_parse("0XFF", &v) == NS_RTC_EPOCH_ARMED);
	CHECK(v == 0xFFu);
}

static void test_invalid(void)
{
	uint32_t v = 7;
	const char *bad[] = {
		"4294967296",      /* one past 32 bits */
		"99999999999999999999999",  /* strtoull overflow (ERANGE) */
		"-1",              /* strtoull would wrap a sign */
		"+5",
		" 5",              /* strtoull skips leading whitespace */
		"5 ",
		"5s",
		"abc",
		"0x",              /* bare prefix */
		"0xG",
		"1.5",
	};
	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		if (ns_rtc_epoch_parse(bad[i], &v) != NS_RTC_EPOCH_INVALID) {
			fprintf(stderr, "FAIL: '%s' accepted\n", bad[i]);
			++failures;
		}
	}
	/* INVALID must not write the output either. */
	CHECK(v == 7);
}

int main(void)
{
	test_unset();
	test_armed();
	test_invalid();
	if (failures) {
		fprintf(stderr, "test_ns_rtc_epoch: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_rtc_epoch: all passed\n");
	return 0;
}
