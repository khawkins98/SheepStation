/*
 *  ns_thread_qos.h -- NS_THREAD_QOS: raise the emulator's own threads' macOS QoS class
 *                     (#1990, parent #1938), with a per-thread boot-log receipt
 *
 *  WHY (technical): no thread in the tree sets a QoS class.  pthread_create() children start at
 *  QOS_CLASS_DEFAULT whatever the creator requested (measured on this host, macOS arm64 4P+6E,
 *  2026-09-24: main set to USER_INTERACTIVE, a child created afterwards reads back 0x15 DEFAULT),
 *  so the tick and scheduler-pump threads run at DEFAULT and the CPU thread runs at whatever
 *  class it was launched with.  Under 12 DEFAULT-QoS busy loops the #1938 arm-1 L cell needed
 *  24-29 CPU-seconds to [READY] against 15-20 quiet, with the CPU thread not descheduled
 *  (GCLK ratio ~1.04).  SUSPECTED mechanism: E-core placement, which the kernel recommends by
 *  effective QoS.  This switch asks for a higher class so the 2x2 in #1990 can test that.
 *  WHY (plain): if the slowdown is "we got parked on the slow cores", telling the OS these
 *  threads are latency-critical should move them back; if it is not, the 2x2 will show that.
 *
 *  THE CLASSES (decided per thread from source):
 *    cpu    USER_INTERACTIVE.  The emulator CPU thread (main thread, emul_thread) executes all
 *           guest code and is the only always-runnable emulator thread; it is what #1990 asks
 *           to move off the E-cores.
 *    tick   USER_INTERACTIVE.  tick_func is sleep-dominated (16.6 ms 60 Hz body, ~11 ms ADB
 *           sub-ticks, ~1 kHz SPCFLAG_CPU_CLOCK_CHECKPOINT under NS_GUEST_CLOCK=cpu), so the top
 *           class costs almost no CPU, and its WAKE LATENCY is what the guest sees: the 60 Hz
 *           interrupt has no backstop (unless NS_VIRT_TICK=icount), and #1938's max
 *           checkpoint gap was 888 ms loaded vs 417 ms quiet.  Put it below the CPU thread and
 *           the one always-runnable UI thread in the process could itself delay the wake.
 *    pump   USER_INITIATED (the issue's floor, deliberately one class below).  sched_pump_main
 *           runs EventScheduler device timers (VIA, DEC eager-expiry) on a 10 ms idle cap, and
 *           those timers have lazy backstops on the CPU thread (VIA timer_poll,
 *           VirtClockReadDEC), so a late pump wake is bounded by the guest's own reads.  With
 *           NS_ESCHED_PROMPT it can spin on near-zero slices; one class down keeps that spin
 *           from competing with the CPU thread at the top class.
 *    exc    USER_INTERACTIVE (#219).  handleExceptions (CrossPlatform/sigsegv.cpp) serves
 *           Mach EXC_BAD_ACCESS messages for guest/MMIO traps while the CPU thread sits
 *           suspended waiting for its reply.  Leaving exc at pthread's DEFAULT class allows
 *           priority inversion against USER_INTERACTIVE CPU execution on a loaded host.
 *    Not touched: the NVRAM watchdog (wakes once a minute), SDL video/redraw, SDL audio and
 *    its interrupt thread, the HLE timer thread, disk/ether threads.  Widening the set is a
 *    separate, measured change.
 *
 *  THE SWITCH (default OFF in the bare binary; live boots default interactive via ss-slot-boot.sh):
 *    unset | off | 0   no QoS call and no line at all (default-run output unchanged).
 *    observe           read-only: each covered thread prints its launched class, so the
 *                      Q-off cell of a 2x2 can prove what it ran at (the CPU thread inherits
 *                      the LAUNCHER's class: 0x21 from an interactive shell, 0x11 under
 *                      taskpolicy -c utility, both measured).
 *    interactive       set the classes above, then print the same receipt.
 *    anything else     [QOS] FATAL, exit 2 (a typo must not run as the off arm).
 *
 *  THE RECEIPT, one line per covered thread (the pump line is absent when the event scheduler
 *  is not started, i.e. the paravirtual profile; exc is present on Mach-exception Darwin):
 *    [QOS] thread=<cpu|tick|pump|exc> mode=<observe|interactive> before=<CLASS> want=<CLASS|->
 *          set_rc=<errno|-> readback=<CLASS> rel=<n> base_pri=<n> cur_pri=<n>
 *  readback is pthread_get_qos_class_np(): the class this thread REQUESTED.  It is NOT the
 *  effective class.  A process-wide clamp (taskpolicy -c utility, which the host-hygiene rule
 *  applies to builds and gates -- never launch a measured boot under it) or a task-role ceiling
 *  caps the effective class while readback still says USER_INTERACTIVE; measured 2026-09-24,
 *  a clamped test process read back 0x21 with base priority 20.  base_pri/cur_pri come from
 *  thread_info(THREAD_SCHED_TIMESHARE_INFO), the kernel's scheduling priority, and ARE
 *  effective, and they depend on the launch context.  Measured 2026-09-24: a scratch CLI test
 *  process run directly from an agent shell kept base priority 31 for DEFAULT, USER_INITIATED
 *  and USER_INTERACTIVE requests alike, while the armed `sheep boot` (ROM 9.0.1 x VM off x
 *  heavy-finder-v0227) printed cpu 46, tick 46, pump 37.  So read base_pri on every run; do not
 *  assume it.  Whether QoS changes P/E-core recommendation is unmeasured; no core-placement
 *  receipt exists.  A readback that matches want certifies only that the request was accepted,
 *  not that the thread ran faster or on a P-core.  The line is printed AFTER the set, so it
 *  has no "before" priority; an observe-mode run supplies that baseline.
 *
 *  WHAT IT CANNOT FIX: cache and memory-bandwidth contention, and cluster-level DVFS (busy
 *  neighbours on the same P-cluster lower its clock whatever our class).  #1990 expects QoS to
 *  recover at most the E-core-placement share of the loaded slowdown.
 *
 *  STARVATION RISK: raising our threads above DEFAULT ranks them over the SDL event/redraw,
 *  SDL audio (and its interrupt thread) and input paths, all left at DEFAULT.  With one
 *  always-runnable USER_INTERACTIVE thread on a 4-P-core host that should leave cores free, but
 *  interactive latency (pointer, keyboard, audio underruns) must be checked on an armed run
 *  before anyone makes this a default.  Priority inversion is also possible: a UI CPU thread
 *  waiting on a lock held by a DEFAULT thread waits at that thread's speed.
 *
 *  Threading: ns_thread_qos_apply() must run ON the thread it describes (the pthread QoS setter
 *  is self-only).  The mode is resolved under pthread_once, so the first covered thread to
 *  start parses NS_THREAD_QOS; later threads reuse the result without calling getenv.
 */

#ifndef NS_THREAD_QOS_H
#define NS_THREAD_QOS_H

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <pthread/qos.h>
#include <mach/mach.h>
#include <mach/thread_info.h>
#include <mach/policy.h>
#define NS_QOS_USER_INTERACTIVE ((int)QOS_CLASS_USER_INTERACTIVE)
#define NS_QOS_USER_INITIATED   ((int)QOS_CLASS_USER_INITIATED)
#else
#define NS_QOS_USER_INTERACTIVE 0
#define NS_QOS_USER_INITIATED   0
#endif

enum ns_thread_qos_mode_t { NS_THREAD_QOS_OFF = 0, NS_THREAD_QOS_OBSERVE, NS_THREAD_QOS_INTERACTIVE };

/* One process-wide mode.  Function-local statics in an inline function are shared across
 * translation units (main_unix.cpp, unix_lifecycle.cpp, CrossPlatform/sigsegv.cpp, etc.). */
inline int &ns_thread_qos_mode_storage(void)
{
	static int mode = NS_THREAD_QOS_OFF;
	return mode;
}

inline void ns_thread_qos_resolve_once(void)
{
	const char *v = getenv("NS_THREAD_QOS");
	int &mode = ns_thread_qos_mode_storage();
	if (!v || !v[0] || strcmp(v, "off") == 0 || strcmp(v, "0") == 0) {
		mode = NS_THREAD_QOS_OFF;
	} else if (strcmp(v, "observe") == 0) {
		mode = NS_THREAD_QOS_OBSERVE;
	} else if (strcmp(v, "interactive") == 0) {
		mode = NS_THREAD_QOS_INTERACTIVE;
	} else {
		fprintf(stderr, "[QOS] FATAL NS_THREAD_QOS=%s is not recognised (only 'observe' or "
		        "'interactive'; unset, 'off' or '0' mean off)\n", v);
		exit(2);
	}
}

inline int ns_thread_qos_mode(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, ns_thread_qos_resolve_once);
	return ns_thread_qos_mode_storage();
}

#if defined(__APPLE__)
inline const char *ns_thread_qos_name(qos_class_t c)
{
	switch (c) {
	case QOS_CLASS_USER_INTERACTIVE: return "USER_INTERACTIVE";
	case QOS_CLASS_USER_INITIATED:   return "USER_INITIATED";
	case QOS_CLASS_DEFAULT:          return "DEFAULT";
	case QOS_CLASS_UTILITY:          return "UTILITY";
	case QOS_CLASS_BACKGROUND:       return "BACKGROUND";
	case QOS_CLASS_UNSPECIFIED:      return "UNSPECIFIED";
	default:                         return "OTHER";
	}
}
#endif

/* Call on the named thread itself, once, before its main loop.  `interactive_class` is the
 * class this thread gets under NS_THREAD_QOS=interactive; on non-Apple hosts it is ignored.
 * Pass NS_QOS_USER_INTERACTIVE / NS_QOS_USER_INITIATED so callers need no Darwin header. */
inline void ns_thread_qos_apply(const char *role, int interactive_class)
{
	const int mode = ns_thread_qos_mode();
	if (mode == NS_THREAD_QOS_OFF)
		return;
	const char *mode_name = (mode == NS_THREAD_QOS_INTERACTIVE) ? "interactive" : "observe";
#if defined(__APPLE__)
	qos_class_t before = QOS_CLASS_UNSPECIFIED;
	int rel = 0;
	pthread_get_qos_class_np(pthread_self(), &before, &rel);
	const qos_class_t want = (qos_class_t)interactive_class;
	int set_rc = -1;
	if (mode == NS_THREAD_QOS_INTERACTIVE)
		set_rc = pthread_set_qos_class_self_np(want, 0);
	qos_class_t after = QOS_CLASS_UNSPECIFIED;
	pthread_get_qos_class_np(pthread_self(), &after, &rel);
	/* Effective witness: the kernel's scheduling priority for this thread.  -1 = unreadable. */
	int base_pri = -1, cur_pri = -1;
	struct policy_timeshare_info ti;
	mach_msg_type_number_t n = POLICY_TIMESHARE_INFO_COUNT;
	mach_port_t th = pthread_mach_thread_np(pthread_self());
	if (thread_info(th, THREAD_SCHED_TIMESHARE_INFO, (thread_info_t)&ti, &n) == KERN_SUCCESS) {
		base_pri = ti.base_priority;
		cur_pri = ti.cur_priority;
	}
	char rc_buf[16];
	if (set_rc < 0)
		snprintf(rc_buf, sizeof rc_buf, "-");
	else
		snprintf(rc_buf, sizeof rc_buf, "%d", set_rc);
	fprintf(stderr, "[QOS] thread=%s mode=%s before=%s want=%s set_rc=%s readback=%s(0x%x) "
	        "rel=%d base_pri=%d cur_pri=%d\n",
	        role, mode_name, ns_thread_qos_name(before),
	        mode == NS_THREAD_QOS_INTERACTIVE ? ns_thread_qos_name(want) : "-",
	        rc_buf, ns_thread_qos_name(after), (unsigned)after, rel, base_pri, cur_pri);
#else
	(void)interactive_class;
	fprintf(stderr, "[QOS] thread=%s mode=%s NOT-APPLIED (no pthread QoS on this platform)\n",
	        role, mode_name);
#endif
}

#endif /* NS_THREAD_QOS_H */
