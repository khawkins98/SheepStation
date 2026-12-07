/*
 *  ns_rtc_epoch.h -- parse NS_RTC_EPOCH, the pinned guest RTC seed (#1942, #1938 Stage 0)
 *
 *  WHY (technical): TimerConfigureGuestClock (shared/Unix/timer_unix.cpp) seeds the guest
 *  wall clock with TimeToMacTime(time(NULL)).  Every later RTC value -- the NewWorld Cuda
 *  GET_TIME reply via cuda_now_mac -> TimerDateTime, and the 1 Hz low-mem Time write at
 *  0x20c in tick_func -- is that seed plus scaled elapsed guest time.  So two boots of one
 *  binary on one medium present a different absolute date to the guest before its first
 *  instruction runs.
 *
 *  WHY (plain): a run-to-run determinism diff (#1938) would otherwise report "the date
 *  differs" as its first divergence on every pair and could say nothing about the timing
 *  sources it exists to find.
 *
 *  This header is pure (no env read, no I/O) so the parse contract is unit-tested offline
 *  by machine/test_ns_rtc_epoch.cpp.  The env read and the boot-log line live in
 *  timer_unix.cpp.
 *
 *  WHAT THIS DOES NOT ESTABLISH:
 *    - It pins the SEED only.  The RATE still follows the guest clock, which on this tree is
 *      host SYSTEM_CLOCK x NS_TIME_SCALE (#1938 inventory).  Two pinned runs still disagree
 *      about the RTC once their host timing differs.
 *    - It does not touch the tick thread's asynchronous 0x20c / 0x16a writes; those are
 *      #1938 Stage B.
 *    - It does not pin other host-seeded inputs (XPRAM, sound, network, extfs file dates).
 *      The determinism-run pin set is documented in docs/TESTING.md.
 */
#ifndef NS_RTC_EPOCH_H
#define NS_RTC_EPOCH_H

#include <stdint.h>
#include <stdlib.h>
#include <errno.h>

enum ns_rtc_epoch_parse_result {
	NS_RTC_EPOCH_UNSET = 0,    /* variable absent or empty: host time(NULL) seed, unchanged */
	NS_RTC_EPOCH_ARMED = 1,    /* a valid Mac-seconds value was parsed into *out */
	NS_RTC_EPOCH_INVALID = 2   /* present but not a whole number in [0, 0xFFFFFFFF] */
};

/*
 * Parse a Mac-epoch seconds value (seconds since 1904-01-01 00:00 local, the unit
 * TimerDateTime returns).  Decimal, or hex with a 0x prefix.  Rejects signs, trailing
 * garbage, whitespace and anything above 32 bits: a malformed pin must never silently
 * degrade into a different seed, because the whole point is that two runs agree.
 */
static inline enum ns_rtc_epoch_parse_result ns_rtc_epoch_parse(const char *s, uint32_t *out)
{
	if (!s || !*s)
		return NS_RTC_EPOCH_UNSET;
	/* strtoull accepts leading whitespace and a sign; refuse both explicitly. */
	if (!((s[0] >= '0' && s[0] <= '9')))
		return NS_RTC_EPOCH_INVALID;
	char *end = NULL;
	errno = 0;
	const int base = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
	const unsigned long long v = strtoull(s, &end, base);
	if (errno != 0 || !end || *end != '\0' || end == s || v > 0xFFFFFFFFull)
		return NS_RTC_EPOCH_INVALID;
	if (base == 16 && end == s + 2)   /* bare "0x" */
		return NS_RTC_EPOCH_INVALID;
	if (out)
		*out = (uint32_t)v;
	return NS_RTC_EPOCH_ARMED;
}

#endif /* NS_RTC_EPOCH_H */
