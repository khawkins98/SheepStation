/*
 *  timer.h - Time Manager emulation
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

#ifndef TIMER_H
#define TIMER_H

extern void TimerInit(void);
extern void TimerExit(void);
extern void TimerReset(void);

extern void TimerInterrupt(void);

extern int16 InsTime(uint32 tm, uint16 trap);
extern int16 RmvTime(uint32 tm);
extern int16 PrimeTime(uint32 tm, int32 time);
extern void Microseconds(uint32 &hi, uint32 &lo);

extern uint32 TimerDateTime(void);
typedef uint64 (*timer_guest_clock_usec_cb)(void *opaque);
extern void TimerConfigureGuestClock(timer_guest_clock_usec_cb now_usec, void *opaque,
	                                 uint32 scale);
// #2016 NS_RTC_CLOCK (Unix only; ns_rtc_clock.h).  Which clock advances TimerDateTime after
// the seed: 0 = vm (the VirtClock seam, pre-#2016), 1 = host (host monotonic, real time).
// Call before TimerConfigureGuestClock; `why` is printed in the [RTC] line.
extern void TimerConfigureRtcClock(int mode, const char *why);
// #2016 exit receipt: mode, TimerDateTime(), and the host-time reference (seed + host elapsed
// seconds) it is measured against.  Returns false before TimerConfigureGuestClock.
extern bool TimerRtcSnapshot(int *mode, uint32 *mac_now, uint32 *host_ref);
// Snapshot restore: re-anchor guest_rtc to an explicit Mac-epoch second at the current guest/host time.
extern void TimerReseedRtc(uint32 mac_seconds);
extern int TimerGetRtcMode(void);
// #1981 NS_GUEST_CLOCK=cpu (Unix only): when configured, timer_current_time() -- the HLE Time
// Manager's clock -- reads this paced guest clock (unscaled nanoseconds, the same domain the
// host SYSTEM_CLOCK it replaces had) instead of host time, and the timer thread re-checks in
// bounded relative sleeps rather than one absolute host-clock sleep.  NULL (default): host.
typedef uint64 (*timer_paced_clock_ns_cb)(void);
extern void TimerConfigurePacedClock(timer_paced_clock_ns_cb now_ns);
extern bool TimerPacedClockActive(void);

// System specific and internal functions/data
extern void timer_current_time(tm_time_t &t);
extern void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b);
extern void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b);
extern int timer_cmp_time(tm_time_t a, tm_time_t b);
extern void timer_mac2host_time(tm_time_t &res, int32 mactime);
extern int32 timer_host2mac_time(tm_time_t hosttime);

// Suspend execution of emulator thread and resume it on events
extern void idle_wait(void);
extern void idle_resume(void);
// #2001 NS_NAP_TICKLESS: drop a stale kick, then wait up to max_ns for idle_resume()
extern void idle_kick_clear(void);
extern bool idle_wait_kick_ns(uint64 max_ns);

#endif
