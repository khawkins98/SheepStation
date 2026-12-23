/*
 *  event_sched.h - Host-side event/timer scheduler for the SheepShaver
 *                  machine layer (Operation NewSheep).
 *
 *  Copyright (C) 2026 Ken Hawkins (macemu-jit / NewSheep fork)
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
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA
 *
 *  --------------------------------------------------------------------------
 *  PROVENANCE: independent implementation; DingusPPC (GPL-3.0) consulted as a
 *  behavioural reference only, no code copied.  This file replaces
 *  an earlier scheduler in this tree that had been ported from DingusPPC's
 *  TimerManager (GPL-3.0); that ported code was removed and none of it survives
 *  here.  This file and event_sched.cpp share no data structures or control
 *  flow with the prior port, and no identifiers with DingusPPC's
 *  timermanager.h/.cpp other than C++ keywords, standard-library names and
 *  trivial locals: the API, typedef, parameter and private field names are
 *  this project's own (renamed for the 1.0 licensing review, #3646).  The behavioral contract was reconstructed from this project's own
 *  in-tree consumers and unit tests; the required behavior was informed by
 *  prior study of DingusPPC, QEMU and Dolphin, but none of their code appears
 *  here.  With thanks to the DingusPPC project, whose TimerManager was the
 *  behavioral reference for this scheduler.
 *  --------------------------------------------------------------------------
 *
 *  Model: a set of timed callbacks ("timers"), each with an absolute deadline
 *  (in nanoseconds, as reported by an injected time source) and an optional
 *  re-arm interval (0 = one-shot).  run_due_events() fires every timer whose
 *  deadline has passed, in ascending-deadline order (FIFO on ties), then
 *  reports the nanoseconds remaining until the next pending deadline.
 */

#ifndef EVENT_SCHED_H
#define EVENT_SCHED_H

#include <cstddef>
#include <cstdint>
#include <functional>

// Process-global cooperative-yield flag.  While yielded, run_due_events() runs
// no callbacks for ordinary timers; only timers registered with
// fire_while_yielded == true keep firing.  Default = off.
extern void EventSchedulerYield(bool on);

// Process-global: while yielded, does run_due_events() report the slice until
// the next FIRE-ELIGIBLE deadline (true, default) or the idle sentinel 0
// (false, pre-#416 legacy)?
//
// Legacy reported 0 unconditionally, so the pump slept its 10ms cap and every
// fire_while_yielded timer landed up to 10ms late.  On the HEAVY NewWorld path
// the yield is latched for the whole post-boot life, so this quantised every
// Cuda SR byte: fixing it moved ADB Talk-R0 service 25/s -> 55/s and mean input
// drain age 29ms -> 8.6ms (#416).  It costs idle CPU (~20% -> ~80% of one core)
// because the guest's timers then actually run on schedule.  main_unix flips
// this from NS_ESCHED_YIELD_SLICE so machine/ stays gate-symbol-free.
extern void EventSchedulerSliceWhileYielded(bool on);

// Process-global fire observer (#1953, NS_DETLOG).  When set, run_due_events() calls it on
// the pumping thread immediately before each callback runs, with the timer's id and re-arm
// interval (0 = one-shot).  Default nullptr: one atomic load per fire.  It is
// an observer only: it cannot cancel, delay or reorder a fire.  It does NOT name the device
// (ids are registration order), and "fired" is not "the guest saw an interrupt".
typedef void (*EventSchedulerFireObserver)(uint32_t event_id, uint64_t period_ns);
extern void EventSchedulerSetFireObserver(EventSchedulerFireObserver fn);

class EventScheduler {
public:
	typedef std::function<void()> EventFn;
	typedef std::function<void()> QueueChangedFn;

	EventScheduler();
	~EventScheduler();

	// Injected dependencies (set once, right after construction).
	void set_clock_source(const std::function<uint64_t()> &now_fn);  // "now", in ns
	void set_queue_changed_hook(const QueueChangedFn &hook);          // queue-changed wake
	void set_time_scale(uint32_t scale);                          // guest ns per host ns

	// Registration.  Every variant returns a unique, monotonically increasing id.
	//   deadline_ns : ABSOLUTE first deadline (ns).
	//   period_ns   : re-arm period (ns); 0 => one-shot.
	uint32_t schedule_at(uint64_t deadline_ns, uint64_t period_ns, EventFn fn,
	                     bool fire_while_yielded = false);
	// delay_ns is RELATIVE to "now".
	uint32_t schedule_in(uint64_t delay_ns, EventFn fn, bool fire_while_yielded = false);
	// Fires on the very next run_due_events().
	uint32_t schedule_next_pass(EventFn fn);
	// First fire at now+period_ns, then every period_ns.
	uint32_t schedule_repeating(uint64_t period_ns, EventFn fn);
	// First fire at now+first_delay_ns, then every period_ns.
	uint32_t schedule_repeating(uint64_t period_ns, uint64_t first_delay_ns, EventFn fn);

	void cancel_event(uint32_t event_id);
	void cancel_all_events();

	// Update a live timer's deadline and re-arm period in-place without allocating
	// or copying its callback (safe from Mach exception/MMIO write paths under a
	// device lock). Notifies the pump outside the lock iff new_deadline_ns moves
	// the timer earlier than its previous deadline.
	bool reschedule_event(uint32_t event_id, uint64_t new_deadline_ns, uint64_t new_period_ns);

	// Snapshot/restore support: clear all queued timers and reset event_id
	// allocation before devices re-arm their own timers from restored state.
	// Preserves wired host dependencies (clock_fn, notify hook, time_scale).
	void ResetAndClearAll();

	// Read-only inspection helpers for snapshot capture and tests.
	size_t PendingCount() const;
	bool GetTimerDeadline(uint32_t event_id, uint64_t *out_deadline_ns,
	                      uint64_t *out_period_ns = nullptr) const;
	uint64_t CurrentTimeNS() const;
	uint32_t TimeScale() const;

	// Fire all due timers; return HOST ns until the next pending deadline (0 if
	// none pending or while yielded). Timer deadlines remain in the injected
	// guest-ns domain. Safe to call schedule_*/cancel_* from inside a callback.
	// `pump_again` (optional) disambiguates the 0 return, which historically
	// meant BOTH "nothing pending, sleep as long as you like" and "a deadline is
	// already due but was suppressed this pass -- re-pump now". A consumer that
	// cannot tell them apart must assume the former and sleep, which delays the
	// due timer by its whole idle cap. Set true only for the re-pump case.
	uint64_t run_due_events(bool *pump_again = nullptr);

	// #2000 (NS_VIRT_EVENTS=cpu): the earliest deadline, in the injected guest-ns domain,
	// among the timers run_due_events() would fire right now -- the same yield eligibility
	// (while yielded, only fire_while_yielded timers).  Fires nothing and changes nothing.
	// Returns false when no eligible timer is pending.  `now_ns` (optional) receives the
	// injected "now" sampled under the same lock, so a caller can compute the distance
	// without a second clock read.  Used by the CPU thread to set its work deadline and by
	// the armed pump to decide how long to sleep.
	bool next_deadline(uint64_t *deadline_ns, uint64_t *now_ns = nullptr);

private:
	struct Impl;
	Impl *m;

	// Non-copyable: consumers hold raw pointers / stack instances, never copy.
	EventScheduler(const EventScheduler &);
	EventScheduler &operator=(const EventScheduler &);
};

#endif // EVENT_SCHED_H
