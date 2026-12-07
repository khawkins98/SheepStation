/*
 *  ns_rtc_clock.h -- NS_RTC_CLOCK=host|vm, which clock advances the guest RTC (#2016)
 *
 *  WHY (technical): TimerConfigureGuestClock (shared/Unix/timer_unix.cpp) seeds the guest
 *  calendar clock once, and TimerDateTime then returns seed + elapsed seconds.  Before #2016
 *  "elapsed" always came from the VirtClock seam (vclk_guest_now_usec).  Under
 *  NS_GUEST_CLOCK=cpu|work that seam is PACED: it advances with guest CPU time or retired guest
 *  work, not with the host's wall clock.  So the Cuda RTC (cuda_now_mac -> TimerDateTime) and
 *  low-mem Time at 0x20c ran 9-62% slow against host wall time under load (#2016, measured on
 *  the #1938 =work matrix).  A real Mac's RTC is a separate battery-backed counter; a slow CPU
 *  does not slow it.
 *
 *  WHY (plain): with the load fix armed, a busy host made the Mac's clock fall behind -- file
 *  dates, the menu-bar clock and anything scheduled by date would be wrong.
 *
 *  The switch follows QEMU's `-rtc clock=host|vm`:
 *    host -- elapsed = HOST monotonic time since the seed (real time).
 *    vm   -- elapsed = the VirtClock seam since the seed (the pre-#2016 behaviour).
 *
 *  Default (NS_RTC_CLOCK unset), resolved by ns_rtc_clock_resolve:
 *    - a determinism switch armed (NS_VIRT_TICK / NS_VIRT_TB, and NS_VIRT_CLOCK from #2024,
 *      which requires NS_VIRT_TICK) -> vm.  The determinism track needs every guest-visible
 *      clock to be a function of guest work; a host-time RTC would put a host-timing input
 *      straight back in.  This wins over a load-fix mode armed alongside it.
 *    - else NS_GUEST_CLOCK=cpu|work armed -> host.
 *    - else -> vm, which is the unchanged pre-#2016 behaviour: the seam IS host time
 *      (x NS_TIME_SCALE) when nothing paces it.
 *
 *  The seed is unchanged in both modes: NS_RTC_EPOCH (#1942) pins it, otherwise it is
 *  TimeToMacTime(time(NULL)) at configuration.  A guest SET_TIME is a Cuda-side delta on top
 *  (dev_cuda.cpp time_delta) and is also unchanged.
 *
 *  GUEST-OBSERVABLE SKEW under host: TB/DEC, Microseconds, VIA and the 60 Hz tick stay on the
 *  paced seam; only the calendar seconds move to host time.  Under load a guest that compares
 *  RTC seconds with TB or Ticks sees the RTC run fast relative to them (by the same 9-62%), and
 *  the 1 Hz 0x20c write (every 60 PACED ticks, tick60_time_1hz) can advance by more than one
 *  second per write.  Whether any Mac OS path compares the two is SUSPECTED-unlikely and NOT
 *  read in ROM or System code.  The boot-time calibrations we know of by reputation
 *  (TimeDBRA/TimeSCCDB against a VIA timer, the NanoKernel taking the TB frequency from the
 *  device tree) would compare clocks that all stay on the seam; an RTC-vs-TB comparison
 *  (e.g. a Time Manager or clock-drift check) has not been searched for.
 *
 *  WHAT THIS DOES NOT ESTABLISH:
 *    - host mode is not deterministic: two runs read different RTC values once their host
 *      timing differs, even with NS_RTC_EPOCH pinned.  That is why determinism defaults to vm.
 *    - vm mode under NS_GUEST_CLOCK still runs slow against the wall; it is the explicit opt-in
 *      for an experiment that wants RTC and TB on one clock.
 *    - It does not touch Microseconds, TB/DEC, VIA, the HLE Time Manager or tick delivery.
 *    - "host" here is CLOCK_MONOTONIC (read by the caller): it is not stepped by a host date
 *      change, and on macOS it counts host sleep (as a real RTC keeps counting); on Linux it
 *      does not.
 *
 *  Pure (no env read, no clock read, no I/O) so the whole contract is unit-tested offline by
 *  machine/test_ns_rtc_clock.cpp.  The env read, the host clock and the boot-log lines live in
 *  timer_unix.cpp and main_unix.cpp.
 */
#ifndef NS_RTC_CLOCK_H
#define NS_RTC_CLOCK_H

#include <stdint.h>
#include <string.h>

enum ns_rtc_clock_request {
	NS_RTC_CLOCK_REQ_UNSET = 0,   /* absent or empty: resolve the default */
	NS_RTC_CLOCK_REQ_HOST = 1,
	NS_RTC_CLOCK_REQ_VM = 2,
	NS_RTC_CLOCK_REQ_INVALID = 3  /* anything else: the caller refuses to boot */
};

enum ns_rtc_clock_mode {
	NS_RTC_CLOCK_VM = 0,
	NS_RTC_CLOCK_HOST = 1
};

/* Exact, case-sensitive tokens only.  A typo must not silently pick a clock: an arm that asked
 * for vm and got host would look deterministic-ready and not be. */
static inline enum ns_rtc_clock_request ns_rtc_clock_parse(const char *s)
{
	if (!s || !*s)
		return NS_RTC_CLOCK_REQ_UNSET;
	if (strcmp(s, "host") == 0)
		return NS_RTC_CLOCK_REQ_HOST;
	if (strcmp(s, "vm") == 0)
		return NS_RTC_CLOCK_REQ_VM;
	return NS_RTC_CLOCK_REQ_INVALID;
}

/* Default matrix (see the header comment).  `why` names the input that decided, for the boot
 * log.  An INVALID request is the caller's to refuse; treated here as vm so the function stays
 * total. */
static inline enum ns_rtc_clock_mode ns_rtc_clock_resolve(enum ns_rtc_clock_request req,
                                                          int load_fix_armed,
                                                          int determinism_armed,
                                                          const char **why)
{
	const char *w;
	enum ns_rtc_clock_mode m;
	if (req == NS_RTC_CLOCK_REQ_HOST) {
		m = NS_RTC_CLOCK_HOST; w = "NS_RTC_CLOCK=host";
	} else if (req == NS_RTC_CLOCK_REQ_VM) {
		m = NS_RTC_CLOCK_VM; w = "NS_RTC_CLOCK=vm";
	} else if (req == NS_RTC_CLOCK_REQ_INVALID) {
		m = NS_RTC_CLOCK_VM; w = "invalid";
	} else if (determinism_armed) {
		m = NS_RTC_CLOCK_VM; w = "default: determinism switch armed";
	} else if (load_fix_armed) {
		m = NS_RTC_CLOCK_HOST; w = "default: NS_GUEST_CLOCK paces the seam";
	} else {
		m = NS_RTC_CLOCK_VM; w = "default: unarmed seam (host time)";
	}
	if (why)
		*why = w;
	return m;
}

/* Both bases are taken at the seed instant, so the mode can be read at any time without a
 * re-seed.  Units: Mac seconds and microseconds. */
struct ns_rtc_clock {
	int mode;                  /* enum ns_rtc_clock_mode */
	uint32_t base_mac;         /* seed: NS_RTC_EPOCH pin or TimeToMacTime(time(NULL)) */
	uint64_t guest_base_usec;  /* VirtClock seam at the seed */
	uint64_t host_base_usec;   /* host monotonic at the seed */
};

static inline void ns_rtc_clock_seed(struct ns_rtc_clock *c, enum ns_rtc_clock_mode mode,
                                     uint32_t base_mac, uint64_t guest_now_usec,
                                     uint64_t host_now_usec)
{
	c->mode = (int)mode;
	c->base_mac = base_mac;
	c->guest_base_usec = guest_now_usec;
	c->host_base_usec = host_now_usec;
}

/* Whole seconds since a base; a clock read before its base (a non-monotone source, or a
 * caller bug) counts 0 rather than wrapping to ~584,000 years. */
static inline uint32_t ns_rtc_clock_elapsed_s(uint64_t now_usec, uint64_t base_usec)
{
	return now_usec > base_usec ? (uint32_t)((now_usec - base_usec) / 1000000ull) : 0u;
}

/* The host-time reference: what the RTC reads under host mode.  Also the yardstick the exit
 * receipt measures drift against in either mode. */
static inline uint32_t ns_rtc_clock_host_ref(const struct ns_rtc_clock *c, uint64_t host_now_usec)
{
	return c->base_mac + ns_rtc_clock_elapsed_s(host_now_usec, c->host_base_usec);
}

static inline uint32_t ns_rtc_clock_read(const struct ns_rtc_clock *c, uint64_t guest_now_usec,
                                         uint64_t host_now_usec)
{
	if (c->mode == NS_RTC_CLOCK_HOST)
		return ns_rtc_clock_host_ref(c, host_now_usec);
	return c->base_mac + ns_rtc_clock_elapsed_s(guest_now_usec, c->guest_base_usec);
}

static inline const char *ns_rtc_clock_mode_name(int mode)
{
	return mode == NS_RTC_CLOCK_HOST ? "host" : "vm";
}

#endif /* NS_RTC_CLOCK_H */
