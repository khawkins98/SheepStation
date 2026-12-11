/*
 *  timer_unix.cpp - Time Manager emulation, Unix specific stuff
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"
#include "macos_util.h"
#include "timer.h"
#include "../../../shared/include/timer_scale.h"
#include "ns_rtc_epoch.h"
#include "ns_rtc_clock.h"

#include <errno.h>
#include <time.h>

#define DEBUG 0
#include "debug.h"

static timer_guest_clock_usec_cb guest_clock_now_usec = NULL;
static void *guest_clock_opaque = NULL;
static uint32 guest_time_scale = 1;
/* #2016: seed + both bases (ns_rtc_clock.h).  Written once in TimerConfigureGuestClock on the
 * main thread before the Cuda device, the tick thread or the pump can read the RTC. */
static struct ns_rtc_clock guest_rtc = {};
static int guest_rtc_mode = NS_RTC_CLOCK_VM;   /* set by TimerConfigureRtcClock; vm = unchanged */

/* Host real-time source for NS_RTC_CLOCK=host.  CLOCK_MONOTONIC, NOT the commpage
 * CLOCK_UPTIME_RAW the seam uses: on macOS MONOTONIC keeps counting across host sleep, as a
 * real RTC does, and unlike time(NULL) it is not stepped by a host date change or NTP. */
static uint64 rtc_host_now_usec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64)ts.tv_sec * 1000000ull + (uint64)ts.tv_nsec / 1000ull;
}

/*
 *  NS_RTC_EPOCH=<Mac seconds> (#1942, #1938 Stage 0; default unset = unchanged).
 *
 *  WHY (technical): the guest wall clock is seeded once from the host's time(NULL), so each
 *  boot hands the guest a different absolute date (Cuda GET_TIME via cuda_now_mac ->
 *  TimerDateTime, and tick_func's 1 Hz write of low-mem Time at 0x20c).  Pinning the seed
 *  removes that input from a run-to-run comparison.  The value is Mac-epoch seconds, the unit
 *  TimerDateTime returns, so no host timezone conversion (TimeToMacTime's localtime_r) is
 *  involved when it is armed.
 *
 *  WHY (plain): without it, two otherwise identical determinism runs always differ at the
 *  first RTC read, and the diff can never reach the timing sources it is meant to find.
 *
 *  A malformed value is FATAL rather than ignored: a determinism run that silently fell back
 *  to the host date would look pinned and not be.  This pins the SEED only; the rate follows
 *  NS_RTC_CLOCK (#2016: the seam, i.e. host time x NS_TIME_SCALE unless paced, under vm; host
 *  real time under host), so it does not make two runs agree once their host timing differs.
 *  See ns_rtc_epoch.h "WHAT THIS DOES NOT ESTABLISH".
 */
static int rtc_epoch_state = -1;     /* -1 unresolved, 0 unset, 1 armed */
static uint32 rtc_epoch_value = 0;

static bool rtc_epoch_pinned(uint32 *out)
{
	if (rtc_epoch_state < 0) {
		const char *e = getenv("NS_RTC_EPOCH");
		uint32 v = 0;
		switch (ns_rtc_epoch_parse(e, &v)) {
		case NS_RTC_EPOCH_ARMED:
			rtc_epoch_value = v;
			rtc_epoch_state = 1;
			fprintf(stderr, "[RTC-EPOCH] ARMED NS_RTC_EPOCH=%u (0x%08x Mac seconds) replaces "
			        "the host time(NULL) guest RTC seed; rate still follows the guest clock\n",
			        (unsigned)v, (unsigned)v);
			break;
		case NS_RTC_EPOCH_INVALID:
			fprintf(stderr, "[RTC-EPOCH] FATAL NS_RTC_EPOCH='%s' is not a whole number of Mac "
			        "seconds in [0, 4294967295] (decimal or 0x hex); refusing to boot with an "
			        "unpinned RTC under a pin request\n", e);
			fflush(stderr);
			exit(2);
		default:
			rtc_epoch_state = 0;
			break;
		}
	}
	if (rtc_epoch_state == 1 && out)
		*out = rtc_epoch_value;
	return rtc_epoch_state == 1;
}

void TimerConfigureGuestClock(timer_guest_clock_usec_cb now_usec, void *opaque, uint32 scale)
{
	guest_clock_now_usec = now_usec;
	guest_clock_opaque = opaque;
	guest_time_scale = (scale >= 1 && scale <= 16) ? scale : 1;
	uint32 pinned = 0;
	const uint32 seed = rtc_epoch_pinned(&pinned) ? pinned : TimeToMacTime(time(NULL));
	ns_rtc_clock_seed(&guest_rtc, (enum ns_rtc_clock_mode)guest_rtc_mode, seed,
	                  now_usec ? now_usec(opaque) : 0, rtc_host_now_usec());
}

void TimerConfigureRtcClock(int mode, const char *why)
{
	guest_rtc_mode = mode == NS_RTC_CLOCK_HOST ? NS_RTC_CLOCK_HOST : NS_RTC_CLOCK_VM;
	guest_rtc.mode = guest_rtc_mode;
	if (!why)   /* NULL = the unarmed default: keep the boot log unchanged */
		return;
	fprintf(stderr, "[RTC] clock=%s (%s): the Cuda RTC and low-mem Time 0x20c advance on %s; "
	        "TB/DEC, Microseconds, VIA and the 60 Hz tick are unaffected\n",
	        ns_rtc_clock_mode_name(guest_rtc_mode), why,
	        guest_rtc_mode == NS_RTC_CLOCK_HOST
	            ? "host real time (CLOCK_MONOTONIC) from the seed"
	            : "the VirtClock seam from the seed");
	fflush(stderr);
}

bool TimerRtcSnapshot(int *mode, uint32 *mac_now, uint32 *host_ref)
{
	if (!guest_clock_now_usec)
		return false;
	const uint64 host_now = rtc_host_now_usec();
	if (mode)
		*mode = guest_rtc.mode;
	if (mac_now)
		*mac_now = ns_rtc_clock_read(&guest_rtc, guest_clock_now_usec(guest_clock_opaque),
		                             host_now);
	if (host_ref)
		*host_ref = ns_rtc_clock_host_ref(&guest_rtc, host_now);
	return true;
}

void TimerReseedRtc(uint32 mac_seconds)
{
	const uint64 vm_now = guest_clock_now_usec ? guest_clock_now_usec(guest_clock_opaque) : 0;
	ns_rtc_clock_seed(&guest_rtc, (enum ns_rtc_clock_mode)guest_rtc_mode, mac_seconds,
	                  vm_now, rtc_host_now_usec());
}

int TimerGetRtcMode(void)
{
	return guest_rtc_mode;
}

// For NetBSD with broken pthreads headers
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif

#if defined(__MACH__)
#include <mach/mach.h>
#include <time.h>

/*
 *  Host monotonic time for GetTicks_usec, timer_current_time and the Microseconds fallback
 *  (#1982).
 *
 *  WHY (technical): this used to be clock_get_time(SYSTEM_CLOCK), a Mach RPC to the kernel
 *  clock port on every read (~365 ns on an M5).  GetTicks_usec feeds vclk_host_now_ns, so
 *  every guest TB/DEC read paid it; the #1938 Stage A arm logged ~705k DEC reads in the early
 *  boot spin alone.  clock_gettime_nsec_np(CLOCK_UPTIME_RAW) reads the commpage (~10 ns).
 *
 *  The two are the SAME clock, not an approximation of it.  xnu's SYSTEM_CLOCK c_gettime is
 *  rtclock_gettime -> clock_get_system_nanotime (osfmk/arm/rtclock.c), which is
 *  mach_absolute_time() split into seconds and floor(remainder*1e9/rtclock_sec_divisor).
 *  clock_gettime(3) defines CLOCK_UPTIME_RAW as mach_absolute_time() after the timebase
 *  conversion.  Both therefore share the zero point (host boot), exclude host sleep, and are
 *  monotonic and unslewed; with the 24 MHz timebase (125/3) the two floors agree exactly.
 *  Measured on this host: 0/1,000,000 SYSTEM_CLOCK reads fell outside a bracketing pair of
 *  UPTIME_RAW reads.  Do NOT substitute CLOCK_MONOTONIC(_RAW): it counts host sleep, so the
 *  values would diverge from SYSTEM_CLOCK after the first sleep.
 *
 *  The domain matters beyond speed: shared/timer.cpp's PRECISE_TIMING_MACH thread passes
 *  wakeup times built from timer_current_time to clock_sleep(REALTIME_CLOCK, TIME_ABSOLUTE),
 *  and REALTIME_CLOCK == SYSTEM_CLOCK.  Those absolute deadlines are only right because this
 *  function stays in the SYSTEM_CLOCK domain.
 *
 *  WHY (plain): reading the clock was a round trip into the kernel, hundreds of thousands of
 *  times per boot; the fast read returns the same numbers without the trip.
 *
 *  What this does NOT establish: that the guest boots faster by any particular amount, or
 *  that the equality holds on a host timebase other than the ones this was measured on.
 *  mach_timespec_t.tv_sec is 32-bit, exactly as before, so the wrap point is unchanged.
 */
static inline void mach_current_time(tm_time_t &t) {
	const uint64 ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	t.tv_sec = (unsigned int)(ns / 1000000000ull);
	t.tv_nsec = (clock_res_t)(ns % 1000000000ull);
}
#else
tm_time_t host_clock;
static bool host_clock_inited = false;
static void host_uptime(tm_time_t & t) {
	if (!host_clock_inited) {
		timer_current_time(host_clock);
		host_clock_inited = true;
	}

	tm_time_t cur;
	timer_current_time(cur);
	timer_sub_time(t, cur, host_clock);
}
#endif


/*
 *  Return microseconds since boot (64 bit)
 */

void Microseconds(uint32 &hi, uint32 &lo)
{
	D(bug("Microseconds\n"));
	if (guest_clock_now_usec) {
		uint64 tl = guest_clock_now_usec(guest_clock_opaque);
		hi = tl >> 32;
		lo = tl;
		return;
	}
#if defined(__MACH__)
	tm_time_t t;
	mach_current_time(t);
	uint64 tl = (uint64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#else
	tm_time_t t;
	host_uptime(t);
	#if defined(HAVE_CLOCK_GETTIME)
		uint64 tl = (uint64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
	#else
		uint64 tl = (uint64)t.tv_sec * 1000000 + t.tv_usec;
	#endif
#endif
	hi = tl >> 32;
	lo = tl;
}


/*
 *  Return local date/time in Mac format (seconds since 1.1.1904)
 */

uint32 TimerDateTime(void)
{
	if (guest_clock_now_usec) {
		/* #2016: vm reads the seam (unchanged arithmetic), host reads CLOCK_MONOTONIC.  Only
		 * the clock the mode needs is read, so vm pays no extra syscall. */
		if (guest_rtc.mode == NS_RTC_CLOCK_HOST)
			return ns_rtc_clock_host_ref(&guest_rtc, rtc_host_now_usec());
		return ns_rtc_clock_read(&guest_rtc, guest_clock_now_usec(guest_clock_opaque), 0);
	}
	/* Unconfigured fallback (no guest clock yet).  Under a pin, keep the same seed and
	 * advance by host seconds since the first fallback read, so a pinned run never shows
	 * the host date even on a path that reads the RTC before TimerConfigureGuestClock. */
	uint32 pinned = 0;
	if (rtc_epoch_pinned(&pinned)) {
		static time_t first_fallback = 0;
		const time_t now = time(NULL);
		if (first_fallback == 0)
			first_fallback = now;
		return pinned + (uint32)(now - first_fallback);
	}
	return TimeToMacTime(time(NULL));
}


/*
 *  Get current time
 */

static timer_paced_clock_ns_cb paced_clock_now_ns = NULL;   // #1981; written once at init

void TimerConfigurePacedClock(timer_paced_clock_ns_cb now_ns)
{
	paced_clock_now_ns = now_ns;
}

bool TimerPacedClockActive(void)
{
	return paced_clock_now_ns != NULL;
}

void timer_current_time(tm_time_t &t)
{
	/* #1981 NS_GUEST_CLOCK=cpu: the HLE Time Manager computes task wakeups, remaining
	 * time and expiry from this clock, outside VirtClock.  Left on host time, a SIGSTOP would
	 * still expire every Time Manager task at once on resume while TB/DEC stood still -- two
	 * guest clocks disagreeing.  Unset: the original host read below. */
	if (paced_clock_now_ns) {
		const uint64 ns = paced_clock_now_ns();
		t.tv_sec = (time_t)(ns / 1000000000ull);
		t.tv_nsec = (long)(ns % 1000000000ull);
		return;
	}
#if defined(__MACH__)
	mach_current_time(t);
#elif defined(HAVE_CLOCK_GETTIME)
	clock_gettime(CLOCK_REALTIME, &t);
#else
	gettimeofday(&t, NULL);
#endif
}


/*
 *  Add times
 */

void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b)
{
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
	res.tv_sec = a.tv_sec + b.tv_sec;
	res.tv_nsec = a.tv_nsec + b.tv_nsec;
	if (res.tv_nsec >= 1000000000) {
		res.tv_sec++;
		res.tv_nsec -= 1000000000;
	}
#else
	res.tv_sec = a.tv_sec + b.tv_sec;
	res.tv_usec = a.tv_usec + b.tv_usec;
	if (res.tv_usec >= 1000000) {
		res.tv_sec++;
		res.tv_usec -= 1000000;
	}
#endif
}


/*
 *  Subtract times
 */

void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b)
{
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
	res.tv_sec = a.tv_sec - b.tv_sec;
	res.tv_nsec = a.tv_nsec - b.tv_nsec;
	if (res.tv_nsec < 0) {
		res.tv_sec--;
		res.tv_nsec += 1000000000;
	}
#else
	res.tv_sec = a.tv_sec - b.tv_sec;
	res.tv_usec = a.tv_usec - b.tv_usec;
	if (res.tv_usec < 0) {
		res.tv_sec--;
		res.tv_usec += 1000000;
	}
#endif
}


/*
 *  Compare times (<0: a < b, =0: a = b, >0: a > b)
 */

int timer_cmp_time(tm_time_t a, tm_time_t b)
{
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
	if (a.tv_sec == b.tv_sec)
		return a.tv_nsec - b.tv_nsec;
	else
		return a.tv_sec - b.tv_sec;
#else
	if (a.tv_sec == b.tv_sec)
		return a.tv_usec - b.tv_usec;
	else
		return a.tv_sec - b.tv_sec;
#endif
}


/*
 *  Convert Mac time value (>0: microseconds, <0: microseconds) to tm_time_t
 */

void timer_mac2host_time(tm_time_t &res, int32 mactime)
{
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
	if (mactime > 0) {
		// Time in milliseconds
		res.tv_sec = mactime / 1000;
		res.tv_nsec = (mactime % 1000) * 1000000;
	} else {
		// Time in negative microseconds
		res.tv_sec = -mactime / 1000000;
		res.tv_nsec = (-mactime % 1000000) * 1000;
	}
#else
	if (mactime > 0) {
		// Time in milliseconds
		res.tv_sec = mactime / 1000;
		res.tv_usec = (mactime % 1000) * 1000;
	} else {
		// Time in negative microseconds
		res.tv_sec = -mactime / 1000000;
		res.tv_usec = -mactime % 1000000;
	}
#endif
	if (guest_time_scale > 1) {
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
		uint64 ns = (uint64)res.tv_sec * 1000000000 + res.tv_nsec;
		ns = TimerScaleGuestDurationToHost(ns, guest_time_scale);
		res.tv_sec = ns / 1000000000;
		res.tv_nsec = ns % 1000000000;
#else
		uint64 us = (uint64)res.tv_sec * 1000000 + res.tv_usec;
		us = TimerScaleGuestDurationToHost(us, guest_time_scale);
		res.tv_sec = us / 1000000;
		res.tv_usec = us % 1000000;
#endif
	}
}


/*
 *  Convert positive tm_time_t to Mac time value (>0: microseconds, <0: microseconds)
 *  A negative input value for hosttime results in a zero return value
 *  As long as the microseconds value fits in 32 bit, it must not be converted to milliseconds!
 */

int32 timer_host2mac_time(tm_time_t hosttime)
{
	if (hosttime.tv_sec < 0)
		return 0;
	else {
#if defined(HAVE_CLOCK_GETTIME) || defined(__MACH__)
		uint64 t;
		if (guest_time_scale > 1) {
			uint64 ns = (uint64)hosttime.tv_sec * 1000000000 + hosttime.tv_nsec;
			t = TimerScaleHostDurationToGuest(ns, guest_time_scale) / 1000;
		} else {
			t = (uint64)hosttime.tv_sec * 1000000 + hosttime.tv_nsec / 1000;
		}
#else
		uint64 t = (uint64)hosttime.tv_sec * 1000000 + hosttime.tv_usec;
		t = TimerScaleHostDurationToGuest(t, guest_time_scale);
#endif
		if (t > 0x7fffffff)
			return t / 1000 > 0x7fffffff ? 0x7fffffff : (int32)(t / 1000);
		else
			return -(int32)t;	// Time in negative microseconds
	}
}


/*
 *  Get current value of microsecond timer
 */

uint64 GetTicks_usec(void)
{
#if defined(__MACH__)
	/* Same clock as mach_current_time (see #1982 there), without the sec/nsec split:
	 * floor(ns/1000) equals the old sec*1e6 + nsec/1000 exactly while tv_sec fits 32 bits.
	 * (Past that ~136-year uptime the old path wrapped; this one does not.) */
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
#elif defined(HAVE_CLOCK_GETTIME)
	struct timespec t;
	clock_gettime(CLOCK_REALTIME, &t);
	return (uint64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#else
	struct timeval t;
	gettimeofday(&t, NULL);
	return (uint64)t.tv_sec * 1000000 + t.tv_usec;
#endif
}


/*
 *  Delay by specified number of microseconds (<1 second)
 *  (adapted from SDL_Delay() source; this function is designed to provide
 *  the highest accuracy possible)
 */

#if defined(linux)
// Linux select() changes its timeout parameter upon return to contain
// the remaining time. Most other unixen leave it unchanged or undefined.
#define SELECT_SETS_REMAINING
#elif defined(__FreeBSD__) || defined(__sun__) || (defined(__MACH__) && defined(__APPLE__))
#define USE_NANOSLEEP
#elif defined(HAVE_PTHREADS) && defined(sgi)
// SGI pthreads has a bug when using pthreads+signals+nanosleep,
// so instead of using nanosleep, wait on a CV which is never signalled.
#include <pthread.h>
#define USE_COND_TIMEDWAIT
#endif

void Delay_usec(uint64 usec)
{
	int was_error;

#if defined(USE_NANOSLEEP)
	struct timespec elapsed, tv;
#elif defined(USE_COND_TIMEDWAIT)
	// Use a local mutex and cv, so threads remain independent
	pthread_cond_t delay_cond = PTHREAD_COND_INITIALIZER;
	pthread_mutex_t delay_mutex = PTHREAD_MUTEX_INITIALIZER;
	struct timespec elapsed;
	uint64 future;
#else
	struct timeval tv;
#ifndef SELECT_SETS_REMAINING
	uint64 then, now, elapsed;
#endif
#endif

	// Set the timeout interval - Linux only needs to do this once
#if defined(SELECT_SETS_REMAINING)
    tv.tv_sec = 0;
    tv.tv_usec = usec;
#elif defined(USE_NANOSLEEP)
    elapsed.tv_sec = 0;
    elapsed.tv_nsec = usec * 1000;
#elif defined(USE_COND_TIMEDWAIT)
	future = GetTicks_usec() + usec;
	elapsed.tv_sec = future / 1000000;
	elapsed.tv_nsec = (future % 1000000) * 1000;
#else
    then = GetTicks_usec();
#endif

	do {
		errno = 0;
#if defined(USE_NANOSLEEP)
		tv.tv_sec = elapsed.tv_sec;
		tv.tv_nsec = elapsed.tv_nsec;
		was_error = nanosleep(&tv, &elapsed);
#elif defined(USE_COND_TIMEDWAIT)
		was_error = pthread_mutex_lock(&delay_mutex);
		was_error = pthread_cond_timedwait(&delay_cond, &delay_mutex, &elapsed);
		was_error = pthread_mutex_unlock(&delay_mutex);
#else
#ifndef SELECT_SETS_REMAINING
		// Calculate the time interval left (in case of interrupt)
		now = GetTicks_usec();
		elapsed = now - then;
		then = now;
		if (elapsed >= usec)
			break;
		usec -= elapsed;
		tv.tv_sec = 0;
		tv.tv_usec = usec;
#endif
		was_error = select(0, NULL, NULL, NULL, &tv);
#endif
	} while (was_error && (errno == EINTR));
}


/*
 *  Suspend emulator thread, virtual CPU in idle mode
 */

#ifdef HAVE_PTHREADS
#if defined(HAVE_PTHREAD_COND_INIT)
#define IDLE_USES_COND_WAIT 1
static pthread_mutex_t idle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t idle_cond = PTHREAD_COND_INITIALIZER;
#elif defined(HAVE_SEM_INIT)
#define IDLE_USES_SEMAPHORE 1
#include <semaphore.h>
#ifdef HAVE_SPINLOCKS
static spinlock_t idle_lock = SPIN_LOCK_UNLOCKED;
#define LOCK_IDLE spin_lock(&idle_lock)
#define UNLOCK_IDLE spin_unlock(&idle_lock)
#else
static pthread_mutex_t idle_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK_IDLE pthread_mutex_lock(&idle_lock)
#define UNLOCK_IDLE pthread_mutex_unlock(&idle_lock)
#endif
static sem_t idle_sem;
static int idle_sem_ok = -1;
#endif
#endif

/* Pending-wake flag. A condition variable does NOT latch: pthread_cond_signal() with
 * no waiter is discarded. idle_resume() runs on other threads (the timer/VBL producer,
 * input), so it can fire in the window between the guest deciding to idle and this
 * thread reaching pthread_cond_wait -- and that wake is then lost. The flag makes the
 * wake sticky so it cannot be missed. */
static bool idle_wake_pending = false;

void idle_wait(void)
{
#ifdef IDLE_USES_COND_WAIT
	/* OBSERVED HANG, not a theoretical race. A user's VM stopped responding to clicks
	 * with the emulation thread parked here: guest ticks frozen across many seconds
	 * (GUEST-CLOCK ticks=19332 unchanged, dec frozen) at 2% CPU, and no input could
	 * wake it -- because the ONLY caller of idle_resume() is TriggerInterrupt(), and on
	 * the NewWorld path interrupts are delivered through the OpenPIC/EXT injection route
	 * instead. With an unbounded wait, "nobody calls idle_resume" is a PERMANENT hang.
	 *
	 * Two independent defences, because either alone leaves a hole:
	 *   - the sticky flag closes the lost-signal race (signal arriving before the wait);
	 *   - the bounded wait makes a MISSING producer cost 10ms of latency instead of
	 *     forever. 10ms matches this function's own documented fallback below
	 *     (Delay_usec(10000)), so the idle-CPU saving is preserved -- we still sleep,
	 *     just never unrecoverably.
	 *
	 * A timeout is not a substitute for correctness, but here it converts an
	 * unrecoverable lockup into bounded latency, which is the right trade for a wake
	 * path whose producers are plural and gated. */
	pthread_mutex_lock(&idle_lock);
	if (!idle_wake_pending) {
		struct timespec deadline;
		clock_gettime(CLOCK_REALTIME, &deadline);
		deadline.tv_nsec += 10000000L;             /* 10 ms */
		if (deadline.tv_nsec >= 1000000000L) {
			deadline.tv_nsec -= 1000000000L;
			deadline.tv_sec++;
		}
		pthread_cond_timedwait(&idle_cond, &idle_lock, &deadline);
	}
	idle_wake_pending = false;
	pthread_mutex_unlock(&idle_lock);
#else
#ifdef IDLE_USES_SEMAPHORE
	LOCK_IDLE;
	if (idle_sem_ok < 0)
		idle_sem_ok = (sem_init(&idle_sem, 0, 0) == 0);
	if (idle_sem_ok > 0) {
		idle_sem_ok++;
		UNLOCK_IDLE;
		sem_wait(&idle_sem);
		return;
	}
	UNLOCK_IDLE;
#endif

	// Fallback: sleep 10 ms
	Delay_usec(10000);
#endif
}


/*
 *  #2001 tickless MSR[POW] nap (NS_NAP_TICKLESS=1, default off).
 *
 *  pownap_wait (ppc-execute.cpp) blocks on idle_wait's condition variable, so the kick is the
 *  one every host producer of a nap-waking source already sends: the DEC one-shot, the PIC
 *  output edge and SetInterruptFlag's host-IRQ edge all store their pending state and then
 *  call TriggerInterrupt(), which calls idle_resume().  With NS_VIRT_EVENTS=cpu, queueing a
 *  host record also calls idle_resume(), so the CPU can drain it inside the nap.
 *
 *  The nap has its OWN sticky flag, nap_wake_pending, set by idle_resume() beside
 *  idle_wake_pending.  Sharing idle_wake_pending was tried and changed the other waiter:
 *  TriggerInterrupt leaves that flag set almost always, so idle_wait (the IDLE_TIME EmulOp)
 *  normally returns at once; once the nap consumed it, idle_wait slept for real (idle_wait
 *  wall 0.78 s -> 9.16 s per ~66 s window, one boot each).  A switch that is only meant to
 *  change the nap must not change idle_wait, so the two flags stay separate.
 *
 *  idle_kick_clear() drops a stale nap flag at nap entry.  Without it, the flag left by the
 *  last TriggerInterrupt while the guest was running would end the first wait at once.  It is
 *  safe to drop: a kick that set the flag before the clear stored its pending state or
 *  queued its event before its idle_resume() critical section, which precedes ours, so the
 *  caller's pending/event check after this call sees that state. A kick after the clear
 *  sets the flag again and is not lost.
 *
 *  idle_wait_kick_ns() waits at most max_ns and returns true iff a kick ended the wait.  A
 *  spurious return is harmless, because the caller re-checks its sources and its deadline.
 *  This bounds only how long the host sleeps.  It does not decide what the guest sees.
 */

static bool nap_wake_pending = false;

void idle_kick_clear(void)
{
#ifdef IDLE_USES_COND_WAIT
	pthread_mutex_lock(&idle_lock);
	nap_wake_pending = false;
	pthread_mutex_unlock(&idle_lock);
#endif
}

bool idle_wait_kick_ns(uint64 max_ns)
{
#ifdef IDLE_USES_COND_WAIT
	bool kicked;
	pthread_mutex_lock(&idle_lock);
	if (!nap_wake_pending && max_ns) {
#if defined(__APPLE__)
		/* Relative wait on the monotonic clock, so a wall-clock step cannot stretch or cut
		 * the nap. */
		struct timespec rel;
		rel.tv_sec = (time_t)(max_ns / 1000000000ull);
		rel.tv_nsec = (long)(max_ns % 1000000000ull);
		pthread_cond_timedwait_relative_np(&idle_cond, &idle_lock, &rel);
#else
		struct timespec deadline;
		clock_gettime(CLOCK_REALTIME, &deadline);
		uint64 ns = (uint64)deadline.tv_nsec + max_ns;
		deadline.tv_sec += (time_t)(ns / 1000000000ull);
		deadline.tv_nsec = (long)(ns % 1000000000ull);
		pthread_cond_timedwait(&idle_cond, &idle_lock, &deadline);
#endif
	}
	kicked = nap_wake_pending;
	nap_wake_pending = false;
	pthread_mutex_unlock(&idle_lock);
	return kicked;
#else
	/* No condition variable in this build: keep the old 1 ms poll granularity so a missing
	 * kick path cannot lengthen interrupt latency. */
	struct timespec ts = { 0, (long)(max_ns < 1000000ull ? max_ns : 1000000ull) };
	nanosleep(&ts, NULL);
	return false;
#endif
}


/*
 *  Resume execution of emulator thread, events just arrived
 */

void idle_resume(void)
{
#ifdef IDLE_USES_COND_WAIT
	/* Set the flag UNDER the lock, so a wake cannot be lost against a waiter that has
	 * not yet blocked. Signalling outside the lock (as before) is permitted by POSIX but
	 * only safe with a predicate -- which is exactly what was missing. */
	pthread_mutex_lock(&idle_lock);
	idle_wake_pending = true;
	nap_wake_pending = true;	/* #2001: the tickless nap's own flag, see idle_wait_kick_ns */
	pthread_cond_signal(&idle_cond);
	pthread_mutex_unlock(&idle_lock);
#else
#ifdef IDLE_USES_SEMAPHORE
	LOCK_IDLE;
	if (idle_sem_ok > 1) {
		idle_sem_ok--;
		UNLOCK_IDLE;
		sem_post(&idle_sem);
		return;
	}
	UNLOCK_IDLE;
#endif
#endif
}
