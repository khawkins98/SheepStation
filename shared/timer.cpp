/*
 *  timer.cpp - Time Manager emulation
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer and Marc Hellwig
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
#include "timer.h"
#include "macos_util.h"
#include "main.h"
#include "cpu_emulation.h"
#include "ns_detlog.h"	// #1953: HLE Time Manager records (NS_DETLOG, default off)

#ifdef PRECISE_TIMING_POSIX
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#endif

#ifdef PRECISE_TIMING_MACH
#include <pthread.h>
#include <mach/mach.h>
#endif

#define DEBUG 0
#include "debug.h"


#define TM_QUEUE 0			// Enable TMQueue management (doesn't work)


// Definitions for Time Manager
enum {	// TMTask struct
	tmAddr = 6,
	tmCount = 10,
	tmWakeUp = 14,
	tmReserved = 18
};


// Array of additional info for each installed TMTask
struct TMDesc {
	uint32 task;		// Mac address of associated TMTask
	tm_time_t wakeup;	// Time this task is scheduled for execution
	TMDesc *next;
	bool removed;		// Deferred deletion while TimerInterrupt() walks tmDescList
};

static TMDesc *tmDescList;
/* Deferred-sweep depth for TimerInterrupt() vs RmvTime() UAF (inspired by
 * ibraud/SheepRazor, Isaac Braud, df1152d2ad PLAN.md, Tier 2/3 GPL-2.0-or-later).
 * While TimerInterrupt() (including nested re-entries) walks tmDescList,
 * free_desc() marks desc->removed instead of unlinking or deleting so active
 * frames' desc->next pointers stay valid; the outermost TimerInterrupt() frame
 * sweeps dead descriptors when depth returns to 0.
 *
 * Thread safety: timer_func() on the background timer thread (Mach, POSIX, and
 * BeOS variants) only inspects wakeup_time under wakeup_time_lock / sem and
 * never traverses tmDescList; all tmDescList reads and mutations happen on the
 * CPU/main thread. */
static int timer_interrupt_depth = 0;

// #436: distinguish a Time Manager task that was never armed from one whose
// host expiry cannot reach the guest interrupt consumer.  This observer is
// deliberately bounded and default-off; it reports the existing queue/flag
// transitions and never supplies the missing interrupt or callback itself.
static bool tm_trace_enabled;
static uint32 tm_trace_instime;
static uint32 tm_trace_prime;
static uint32 tm_trace_expiry;
static uint32 tm_trace_interrupt;
static uint32 tm_trace_callback;
static bool tm_trace_dumped;

static inline uint32 tm_trace_increment(uint32 *counter)
{
	return __atomic_add_fetch(counter, 1u, __ATOMIC_RELAXED);
}

static void tm_trace_expired(uint32 flags_before)
{
	if (!tm_trace_enabled)
		return;
	uint32 n = tm_trace_increment(&tm_trace_expiry);
	if (n <= 32) {
		fprintf(stderr, "[TM-TRACE] EXPIRE #%u flags=%08x->%08x\n",
		        n, flags_before, (uint32)InterruptFlags);
		fflush(stderr);
	}
}

static void tm_trace_dump(void)
{
	if (!tm_trace_enabled || tm_trace_dumped)
		return;
	tm_trace_dumped = true;
	fprintf(stderr, "[TM-TRACE] SUMMARY instime=%u prime=%u expiry=%u "
	        "interrupt=%u callback=%u pending=%08x\n",
	        tm_trace_instime, tm_trace_prime, tm_trace_expiry,
	        tm_trace_interrupt, tm_trace_callback, (uint32)InterruptFlags);
	fflush(stderr);
}

#if PRECISE_TIMING
#ifdef PRECISE_TIMING_BEOS
static thread_id timer_thread = -1;
static bool thread_active = true;
static const tm_time_t wakeup_time_max = 0x7fffffffffffffff; 
static volatile tm_time_t wakeup_time = wakeup_time_max;
static sem_id wakeup_time_sem = -1;
static int32 timer_func(void *arg);
#endif
#ifdef PRECISE_TIMING_POSIX
static pthread_t timer_thread;
static bool timer_thread_active = false;
static volatile bool timer_thread_cancel = false;
static tm_time_t wakeup_time_max = { 0x7fffffff, 999999999 };
static tm_time_t wakeup_time = wakeup_time_max;
static pthread_mutex_t wakeup_time_lock = PTHREAD_MUTEX_INITIALIZER;
static void *timer_func(void *arg);
#endif
#ifdef PRECISE_TIMING_MACH
static pthread_t timer_thread;
static bool timer_thread_active = false;
static tm_time_t wakeup_time_max = { 0x7fffffff, 999999999 };
static tm_time_t wakeup_time = wakeup_time_max;
static pthread_mutex_t wakeup_time_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wakeup_time_cond = PTHREAD_COND_INITIALIZER;
static void *timer_func(void *arg);
#endif
#endif


static void sweep_dead_descs(void)
{
	TMDesc **pp = &tmDescList;
	while (*pp) {
		TMDesc *d = *pp;
		if (d->removed) {
			*pp = d->next;
			delete d;
		} else {
			pp = &d->next;
		}
	}
}

namespace {
struct TimerInterruptDepthGuard {
	TimerInterruptDepthGuard() { ++timer_interrupt_depth; }
	~TimerInterruptDepthGuard()
	{
		if (--timer_interrupt_depth == 0)
			sweep_dead_descs();
	}
};
}

inline static void free_desc(TMDesc *desc)
{
	if (timer_interrupt_depth > 0) {
		desc->removed = true;
		return;
	}
	if (desc == tmDescList) {
		tmDescList = desc->next;
	} else {
		for (TMDesc *d = tmDescList; d; d = d->next) {
			if (d->next == desc) {
				d->next = desc->next;
				break;
			}
		}
	}
	delete desc;
}

/*
 *  Find descriptor associated with given TMTask
 */

inline static TMDesc *find_desc(uint32 tm)
{
	TMDesc *desc = tmDescList;
	while (desc) {
		if (!desc->removed && desc->task == tm) {
			return desc;
		}
		desc = desc->next;
	}
	return NULL;
}


/*
 *  Enqueue task in Time Manager queue
 */

static void enqueue_tm(uint32 tm)
{
#if TM_QUEUE
	uint32 tm_var = ReadMacInt32(0xb30);
	WriteMacInt32(tm + qLink, ReadMacInt32(tm_var));
	WriteMacInt32(tm_var, tm);
#endif
}


/*
 *  Remove task from Time Manager queue
 */

static void dequeue_tm(uint32 tm)
{
#if TM_QUEUE
	uint32 p = ReadMacInt32(0xb30);
	while (p) {
		uint32 next = ReadMacInt32(p + qLink);
		if (next == tm) {
			WriteMacInt32(p + qLink, ReadMacInt32(next + qLink));
			return;
		}
	}
#endif
}


/*
 *  Timer thread operations
 */

#ifdef PRECISE_TIMING_POSIX
const int SIGSUSPEND = SIGRTMIN + 6;
const int SIGRESUME  = SIGRTMIN + 7;
static struct sigaction sigsuspend_action;
static struct sigaction sigresume_action;

static int suspend_count = 0;
static pthread_mutex_t suspend_count_lock = PTHREAD_MUTEX_INITIALIZER;
static sem_t suspend_ack_sem;
static sigset_t suspend_handler_mask;

// Signal handler for suspended thread
static void sigsuspend_handler(int sig)
{
	sem_post(&suspend_ack_sem);
	sigsuspend(&suspend_handler_mask);
}

// Signal handler for resumed thread
static void sigresume_handler(int sig)
{
	/* simply trigger a signal to stop clock_nanosleep() */
}

// Initialize timer thread
static bool timer_thread_init(void)
{
	// Install suspend signal handler
	sigemptyset(&sigsuspend_action.sa_mask);
	sigaddset(&sigsuspend_action.sa_mask, SIGRESUME);
	sigsuspend_action.sa_handler = sigsuspend_handler;
	sigsuspend_action.sa_flags = SA_RESTART;
#ifdef HAVE_SIGNAL_SA_RESTORER
	sigsuspend_action.sa_restorer = NULL;
#endif
	if (sigaction(SIGSUSPEND, &sigsuspend_action, NULL) < 0)
		return false;

	// Install resume signal handler
	sigemptyset(&sigresume_action.sa_mask);
	sigresume_action.sa_handler = sigresume_handler;
	sigresume_action.sa_flags = SA_RESTART;
#ifdef HAVE_SIGNAL_SA_RESTORER
	sigresume_action.sa_restorer = NULL;
#endif
	if (sigaction(SIGRESUME, &sigresume_action, NULL) < 0)
		return false;

	// Initialize semaphore
	if (sem_init(&suspend_ack_sem, 0, 0) < 0)
		return false;

	// Initialize suspend_handler_mask, it excludes SIGRESUME
	if (sigfillset(&suspend_handler_mask) != 0)
		return false;
	if (sigdelset(&suspend_handler_mask, SIGRESUME) != 0)
		return false;

	// Create thread in running state
	suspend_count = 0;
	return (pthread_create(&timer_thread, NULL, timer_func, NULL) == 0);
}

// Kill timer thread
static void timer_thread_kill(void)
{
	timer_thread_cancel = true;
#ifdef HAVE_PTHREAD_CANCEL
	pthread_cancel(timer_thread);
#endif
	pthread_join(timer_thread, NULL);
}

// Suspend timer thread
static void timer_thread_suspend(void)
{
	pthread_mutex_lock(&suspend_count_lock);
	if (suspend_count == 0) {
		suspend_count ++;
		if (pthread_kill(timer_thread, SIGSUSPEND) == 0)
			sem_wait(&suspend_ack_sem);
	}
	pthread_mutex_unlock(&suspend_count_lock);
}

// Resume timer thread
static void timer_thread_resume(void)
{
	pthread_mutex_lock(&suspend_count_lock);
	assert(suspend_count > 0);
	if (suspend_count == 1) {
		suspend_count = 0;
		pthread_kill(timer_thread, SIGRESUME);
	}
	pthread_mutex_unlock(&suspend_count_lock);
}
#endif


/*
 *  Initialize Time Manager
 */

void TimerInit(void)
{
	const char *trace = getenv("NS_M18_TM_TRACE");
	tm_trace_enabled = trace && *trace && strcmp(trace, "0") != 0;
	tm_trace_instime = tm_trace_prime = tm_trace_expiry = 0;
	tm_trace_interrupt = tm_trace_callback = 0;
	tm_trace_dumped = false;
	if (tm_trace_enabled) {
		fprintf(stderr, "[TM-TRACE] armed (read-only, first 32 events per class)\n");
		atexit(tm_trace_dump);
	}
	TimerReset();

#if PRECISE_TIMING
	// Start timer thread
#ifdef PRECISE_TIMING_BEOS
	wakeup_time_sem = create_sem(1, "Wakeup Time");
	timer_thread = spawn_thread(timer_func, "Time Manager", B_REAL_TIME_PRIORITY, NULL);
	resume_thread(timer_thread);
#elif PRECISE_TIMING_MACH
	/* Wake-up race fix: invariablyafk c338b1edab / kanjitalk755 2d6e326e9e
	 * (pthread_cond_timedwait + mutex); thread join & Mach port cleanup:
	 * Alexei Svitkine (asvitkine) 92f6dd6a75 (using pthread_t + condvar
	 * avoids host_get_clock_service / mach_thread_self / semaphore_t). */
	pthread_mutex_lock(&wakeup_time_lock);
	wakeup_time = wakeup_time_max;
	timer_thread_active = true;
	if (pthread_create(&timer_thread, NULL, &timer_func, NULL) != 0)
		timer_thread_active = false;
	pthread_mutex_unlock(&wakeup_time_lock);
#endif
#ifdef PRECISE_TIMING_POSIX
	timer_thread_active = timer_thread_init();
#endif
#endif
}


/*
 *  Exit Time Manager
 */

void TimerExit(void)
{
#if PRECISE_TIMING
	// Quit timer thread
	if (timer_thread_active) {
#ifdef PRECISE_TIMING_BEOS
		status_t l;
		thread_active = false;
		suspend_thread(timer_thread);
		resume_thread(timer_thread);
		wait_for_thread(timer_thread, &l);
		delete_sem(wakeup_time_sem);
#endif
#ifdef PRECISE_TIMING_MACH
		pthread_mutex_lock(&wakeup_time_lock);
		timer_thread_active = false;
		pthread_cond_signal(&wakeup_time_cond);
		pthread_mutex_unlock(&wakeup_time_lock);
		pthread_join(timer_thread, NULL);
#endif
#ifdef PRECISE_TIMING_POSIX
		timer_thread_kill();
#endif
	}
#endif
	tm_trace_dump();
	TimerReset();
}


/*
 *  Emulator reset, remove all timer tasks
 */

void TimerReset(void)
{
	TMDesc *desc = tmDescList;
	while (desc) {
		TMDesc *next = desc->next;
		delete desc;
		desc = next;
	}
	tmDescList = NULL;
}


/*
 *  Insert timer task
 */

int16 InsTime(uint32 tm, uint16 trap)
{
	D(bug("InsTime %08lx, trap %04x\n", tm, trap));
	WriteMacInt16(tm + qType, (ReadMacInt16(tm + qType) & 0x1fff) | ((trap << 4) & 0x6000));
	if (find_desc(tm))
		printf("WARNING: InsTime(%08x): Task re-inserted\n", tm);
	else {
		TMDesc *desc = new TMDesc;
		desc->task = tm;
		desc->wakeup = {};
		desc->removed = false;
		desc->next = tmDescList;
		tmDescList = desc;
	}
	if (tm_trace_enabled) {
		uint32 n = tm_trace_increment(&tm_trace_instime);
		if (n <= 32)
			fprintf(stderr, "[TM-TRACE] INSTIME #%u task=%08x trap=%04x "
			        "qtype=%04x callback=%08x\n", n, tm, trap,
			        ReadMacInt16(tm + qType), ReadMacInt32(tm + tmAddr));
	}
	return 0;
}


/*
 *  Remove timer task
 */

int16 RmvTime(uint32 tm)
{
	D(bug("RmvTime %08lx\n", tm));

	// Find descriptor
	TMDesc *desc = find_desc(tm);
	if (!desc) {
		printf("WARNING: RmvTime(%08x): Descriptor not found\n", tm);
		return 0;
	}

	// Task active?
#if PRECISE_TIMING_BEOS
	while (acquire_sem(wakeup_time_sem) == B_INTERRUPTED) ;
	suspend_thread(timer_thread);
#endif
#ifdef PRECISE_TIMING_MACH
	pthread_mutex_lock(&wakeup_time_lock);
#endif
#if PRECISE_TIMING_POSIX
	pthread_mutex_lock(&wakeup_time_lock);
	timer_thread_suspend();
#endif
	if (ReadMacInt16(tm + qType) & 0x8000) {

		// Yes, make task inactive and remove it from the Time Manager queue
		WriteMacInt16(tm + qType, ReadMacInt16(tm + qType) & 0x7fff);
		dequeue_tm(tm);
#if PRECISE_TIMING
		// Look for next task to be called and set wakeup_time
		wakeup_time = wakeup_time_max;
		for (TMDesc *d = tmDescList; d; d = d->next)
			if (!d->removed && (ReadMacInt16(d->task + qType) & 0x8000))
				if (timer_cmp_time(d->wakeup, wakeup_time) < 0)
					wakeup_time = d->wakeup;
#endif

		// Compute remaining time
		tm_time_t remaining, current;
		timer_current_time(current);
		timer_sub_time(remaining, desc->wakeup, current);
		WriteMacInt32(tm + tmCount, timer_host2mac_time(remaining));
	} else
		WriteMacInt32(tm + tmCount, 0);
	D(bug(" tmCount %d\n", ReadMacInt32(tm + tmCount)));
#if PRECISE_TIMING_BEOS
	release_sem(wakeup_time_sem);
	thread_info info;
	do {
		resume_thread(timer_thread);			// This will unblock the thread
		get_thread_info(timer_thread, &info);
	} while (info.state == B_THREAD_SUSPENDED);	// Sometimes, resume_thread() doesn't work (BeOS bug?)
#endif
#ifdef PRECISE_TIMING_MACH
	pthread_cond_signal(&wakeup_time_cond);
	pthread_mutex_unlock(&wakeup_time_lock);
#endif
#if PRECISE_TIMING_POSIX
	pthread_mutex_unlock(&wakeup_time_lock);
	timer_thread_resume();
	assert(suspend_count == 0);
#endif

	/* #1953 (NS_DETLOG, default off): the remaining time just written to tmCount was
	 * computed from the host clock, and the guest reads it back -- a host-time value the
	 * guest can branch on.  CPU ring (RmvTime runs from its EmulOp on the CPU thread).
	 * Records only the found-descriptor path; the not-found warning path writes nothing. */
	if (ns_detlog_armed())
		ns_detlog_cpu_here(NS_DETLOG_K_TM_RMV, ReadMacInt32(tm + tmCount), tm, 1);

	// Free descriptor
	free_desc(desc);
	return 0;
}


/*
 *  Start timer task
 */

int16 PrimeTime(uint32 tm, int32 time)
{
	D(bug("PrimeTime %08x, time %d\n", tm, time));

	// Find descriptor
	TMDesc *desc = find_desc(tm);
	if (!desc) {
		printf("FATAL: PrimeTime(%08x): Descriptor not found\n", tm);
		return 0;
	}

	// Convert delay time
	tm_time_t delay;
	timer_mac2host_time(delay, time);

	// Extended task?
	if (ReadMacInt16(tm + qType) & 0x4000) {

		// Yes, tmWakeUp set?
		if (ReadMacInt32(tm + tmWakeUp)) {

			// PrimeTime(0) can either mean (a) "the task runs as soon as interrupts are enabled"
			// or (b) "continue previous delay" if an expired task was stopped via RmvTime() and
			// then re-installed using InsXTime(). Since tmWakeUp was set, this is case (b).
			// The remaining time was saved in tmCount by RmvTime().
			if (time == 0) {
				timer_mac2host_time(delay, ReadMacInt16(tm + tmCount));
			}

			// Yes, calculate wakeup time relative to last scheduled time
			tm_time_t wakeup;
			timer_add_time(wakeup, desc->wakeup, delay);
			desc->wakeup = wakeup;

		} else {

			// No, calculate wakeup time relative to current time
			tm_time_t now;
			timer_current_time(now);
			timer_add_time(desc->wakeup, now, delay);
		}

		// Set tmWakeUp to indicate that task was scheduled
		WriteMacInt32(tm + tmWakeUp, 0x12345678);

	} else {

		// Not extended task, calculate wakeup time relative to current time
		tm_time_t now;
		timer_current_time(now);
		timer_add_time(desc->wakeup, now, delay);
	}

	// Make task active and enqueue it in the Time Manager queue
#if PRECISE_TIMING_BEOS
	while (acquire_sem(wakeup_time_sem) == B_INTERRUPTED) ;
	suspend_thread(timer_thread);
#endif
#ifdef PRECISE_TIMING_MACH
	pthread_mutex_lock(&wakeup_time_lock);
#endif
#if PRECISE_TIMING_POSIX
	pthread_mutex_lock(&wakeup_time_lock);
	timer_thread_suspend();
#endif
	WriteMacInt16(tm + qType, ReadMacInt16(tm + qType) | 0x8000);
	enqueue_tm(tm);
#if PRECISE_TIMING
	// Look for next task to be called and set wakeup_time
	wakeup_time = wakeup_time_max;
	for (TMDesc *d = tmDescList; d; d = d->next)
		if (!d->removed && (ReadMacInt16(d->task + qType) & 0x8000))
			if (timer_cmp_time(d->wakeup, wakeup_time) < 0)
				wakeup_time = d->wakeup;
#ifdef PRECISE_TIMING_BEOS
	release_sem(wakeup_time_sem);
	thread_info info;
	do {
		resume_thread(timer_thread);			// This will unblock the thread
		get_thread_info(timer_thread, &info);
	} while (info.state == B_THREAD_SUSPENDED);	// Sometimes, resume_thread() doesn't work (BeOS bug?)
#endif
#ifdef PRECISE_TIMING_MACH
	pthread_cond_signal(&wakeup_time_cond);
	pthread_mutex_unlock(&wakeup_time_lock);
#endif
#ifdef PRECISE_TIMING_POSIX
	pthread_mutex_unlock(&wakeup_time_lock);
	timer_thread_resume();
	assert(suspend_count == 0);
#endif
#endif
	/* #1953 (NS_DETLOG, default off): WHEN the guest primed which task, keyed on the CPU path.
	 * value is the guest's own delay argument -- NOT a clock sample (the host-derived
	 * wakeup stays private to this file), so the diff tool never names it as a timer cause.
	 * Its use is alignment: a TM_PRIME at a different path point is itself the divergence. */
	if (ns_detlog_armed())
		ns_detlog_cpu_here(NS_DETLOG_K_TM_PRIME, (uint32)time, tm, 1);
	if (tm_trace_enabled) {
		uint32 n = tm_trace_increment(&tm_trace_prime);
		if (n <= 32) {
			fprintf(stderr, "[TM-TRACE] PRIME #%u task=%08x delay=%d "
			        "qtype=%04x callback=%08x count=%08x wakeup=%08x\n",
			        n, tm, time, ReadMacInt16(tm + qType),
			        ReadMacInt32(tm + tmAddr), ReadMacInt32(tm + tmCount),
			        ReadMacInt32(tm + tmWakeUp));
			fflush(stderr);
		}
	}
	return 0;
}


/*
 *  Time Manager thread
 */

#ifdef PRECISE_TIMING_BEOS
static int32 timer_func(void *arg)
{
	while (thread_active) {

		// Wait until time specified by wakeup_time
		snooze_until(wakeup_time, B_SYSTEM_TIMEBASE);

		while (acquire_sem(wakeup_time_sem) == B_INTERRUPTED) ;
		if (wakeup_time < system_time()) {

			// Timer expired, trigger interrupt
			wakeup_time = 0x7fffffffffffffff;
			uint32 flags_before = InterruptFlags;
			SetInterruptFlag(INTFLAG_TIMER);
			tm_trace_expired(flags_before);
			TriggerInterrupt();
		}
		release_sem(wakeup_time_sem);
	}
	return 0;
}
#endif

#ifdef PRECISE_TIMING_MACH
static void *timer_func(void *arg)
{
	/* Hold wakeup_time_lock from reading wakeup_time until entering the
	 * condition wait so PrimeTime/RmvTime/TimerExit cannot miss a wake-up
	 * (invariablyafk c338b1edab / kanjitalk755 2d6e326e9e; thread join &
	 * port cleanup: Alexei Svitkine (asvitkine) 92f6dd6a75). */
	pthread_mutex_lock(&wakeup_time_lock);
	while (timer_thread_active) {
		tm_time_t system_time;
		timer_current_time(system_time);
		if (timer_cmp_time(wakeup_time, system_time) <= 0) {
			wakeup_time = wakeup_time_max;
			pthread_mutex_unlock(&wakeup_time_lock);
			uint32 flags_before = InterruptFlags;
			SetInterruptFlag(INTFLAG_TIMER);
			tm_trace_expired(flags_before);
			TriggerInterrupt();
			pthread_mutex_lock(&wakeup_time_lock);
			continue;
		}
		if (wakeup_time.tv_sec == wakeup_time_max.tv_sec &&
		    wakeup_time.tv_nsec == wakeup_time_max.tv_nsec) {
			pthread_cond_wait(&wakeup_time_cond, &wakeup_time_lock);
		} else {
			tm_time_t rem;
			timer_sub_time(rem, wakeup_time, system_time);
			struct timespec rel;
			rel.tv_sec = rem.tv_sec;
			rel.tv_nsec = rem.tv_nsec;
			if (TimerPacedClockActive()) {
				/* #1981 NS_GUEST_CLOCK=cpu: wakeup_time is in the paced guest
				 * domain, which runs at or behind host time, so bound the wait
				 * to 10 ms and re-check on the same condition wait.  A paced
				 * clock never advances faster than wall, so this cannot fire
				 * early, only up to one re-check late; PrimeTime/RmvTime/TimerExit
				 * wake the condition variable immediately. */
				if (rel.tv_sec > 0 || rel.tv_nsec > 10000000) {
					rel.tv_sec = 0;
					rel.tv_nsec = 10000000;
				}
			}
			pthread_cond_timedwait_relative_np(&wakeup_time_cond, &wakeup_time_lock, &rel);
		}
	}
	pthread_mutex_unlock(&wakeup_time_lock);
	return NULL;
}
#endif

#ifdef PRECISE_TIMING_POSIX
static void *timer_func(void *arg)
{
	while (!timer_thread_cancel) {
		// Wait until time specified by wakeup_time
		if (TimerPacedClockActive()) {
			/* #1981: bounded relative re-check sleep in the paced guest domain; see the
			 * PRECISE_TIMING_MACH timer_func above for why. */
			tm_time_t now, rem;
			timer_current_time(now);
			struct timespec rel = { 0, 10000000 };
			if (timer_cmp_time(wakeup_time, now) > 0) {
				timer_sub_time(rem, wakeup_time, now);
				if (rem.tv_sec == 0 && rem.tv_nsec < 10000000)
					rel.tv_nsec = rem.tv_nsec;
			} else {
				rel.tv_nsec = 0;
			}
			if (rel.tv_nsec)
				nanosleep(&rel, NULL);
		} else
		clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &wakeup_time, NULL);

		tm_time_t system_time;
		timer_current_time(system_time);
		if (timer_cmp_time(wakeup_time, system_time) < 0) {

			// Timer expired, trigger interrupt
			pthread_mutex_lock(&wakeup_time_lock);
			wakeup_time = wakeup_time_max;
			pthread_mutex_unlock(&wakeup_time_lock);
			uint32 flags_before = InterruptFlags;
			SetInterruptFlag(INTFLAG_TIMER);
			tm_trace_expired(flags_before);
			TriggerInterrupt();
		}
	}
	return NULL;
}
#endif


/*
 *  Timer interrupt function (executed as part of 60Hz interrupt)
 */

void TimerInterrupt(void)
{
	if (tm_trace_enabled) {
		uint32 n = tm_trace_increment(&tm_trace_interrupt);
		if (n <= 32)
			fprintf(stderr, "[TM-TRACE] INTERRUPT #%u flags=%08x\n",
			        n, (uint32)InterruptFlags);
	}
	{
		// Keep removed descriptors linked until the outermost TimerInterrupt()
		// walk finishes so callbacks calling RmvTime() on any task (including the
		// next one) cannot invalidate desc->next, and skip removed entries so
		// RmvTime() + InsTime() address reuse never aliases a dead descriptor.
		TimerInterruptDepthGuard depth_guard;

		// Look for active TMTasks that have expired
		tm_time_t now;
		timer_current_time(now);
		/* #1953 (NS_DETLOG, default off): how many tasks this consumption finds expired is a
		 * host-clock comparison (desc->wakeup vs now), and it decides which 68k callbacks run.
		 * Counted with the SAME predicate and the SAME `now` as the loop below -- no extra clock
		 * read -- before any callback can re-prime a task.  aux = first expired task.  NOT
		 * established: that every counted task's callback ran (a tmAddr of 0 runs nothing, and a
		 * callback may RmvTime a later task first). */
		if (ns_detlog_armed()) {
			uint32 expired = 0, first = 0;
			for (TMDesc *d = tmDescList; d; d = d->next)
				if (!d->removed && (ReadMacInt16(d->task + qType) & 0x8000) && timer_cmp_time(d->wakeup, now) <= 0) {
					if (!expired)
						first = d->task;
					expired++;
				}
			ns_detlog_cpu_here(NS_DETLOG_K_TM_INTERRUPT, expired, first, 1);
		}
		TMDesc *desc = tmDescList;
		while (desc) {
			if (!desc->removed) {
				uint32 tm = desc->task;
				if ((ReadMacInt16(tm + qType) & 0x8000) && timer_cmp_time(desc->wakeup, now) <= 0) {

					// Found one, mark as inactive and remove it from the Time Manager queue
					WriteMacInt16(tm + qType, ReadMacInt16(tm + qType) & 0x7fff);
					dequeue_tm(tm);

					// Call timer function
					uint32 addr = ReadMacInt32(tm + tmAddr);
					if (addr) {
						if (tm_trace_enabled) {
							uint32 n = tm_trace_increment(&tm_trace_callback);
							if (n <= 32) {
								fprintf(stderr, "[TM-TRACE] CALLBACK #%u task=%08x "
								        "callback=%08x qtype=%04x\n", n, tm, addr,
								        ReadMacInt16(tm + qType));
								fflush(stderr);
							}
						}
						D(bug("Calling TimeTask %08lx, addr %08lx\n", tm, addr));
						M68kRegisters r = {};
						r.a[0] = addr;
						r.a[1] = tm;
						Execute68k(r.a[0], &r);
						D(bug(" returned from TimeTask\n"));
					}
				}
			}
			desc = desc->next;
		}
	}

#if PRECISE_TIMING
	// Look for next task to be called and set wakeup_time
#if PRECISE_TIMING_BEOS
	while (acquire_sem(wakeup_time_sem) == B_INTERRUPTED) ;
	suspend_thread(timer_thread);
#endif
#if PRECISE_TIMING_MACH
	pthread_mutex_lock(&wakeup_time_lock);
#endif
#if PRECISE_TIMING_POSIX
	pthread_mutex_lock(&wakeup_time_lock);
	timer_thread_suspend();
#endif
	wakeup_time = wakeup_time_max;
	for (TMDesc *d = tmDescList; d; d = d->next)
		if (!d->removed && (ReadMacInt16(d->task + qType) & 0x8000))
			if (timer_cmp_time(d->wakeup, wakeup_time) < 0)
				wakeup_time = d->wakeup;
#if PRECISE_TIMING_BEOS
	release_sem(wakeup_time_sem);
	thread_info info;
	do {
		resume_thread(timer_thread);			// This will unblock the thread
		get_thread_info(timer_thread, &info);
	} while (info.state == B_THREAD_SUSPENDED);	// Sometimes, resume_thread() doesn't work (BeOS bug?)
#endif
#if PRECISE_TIMING_MACH
	pthread_cond_signal(&wakeup_time_cond);
	pthread_mutex_unlock(&wakeup_time_lock);
#endif
#if PRECISE_TIMING_POSIX
	pthread_mutex_unlock(&wakeup_time_lock);
	timer_thread_resume();
	assert(suspend_count == 0);
#endif
#endif
}
