/*
 *  event_sched.cpp - Host-side event/timer scheduler for the SheepShaver
 *                    machine layer (Operation NewSheep).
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
 *  behavioural reference only, no code copied (full note in event_sched.h).  Replaces an earlier DingusPPC-ported scheduler (GPL-3.0)
 *  that was removed; shares no data structures or control flow with it, and
 *  no identifiers beyond C++ keywords, standard-library names and trivial
 *  locals (API and field names were renamed for #3646).  Behavior reconstructed from this project's own consumers and
 *  unit tests; DingusPPC, QEMU and Dolphin informed only the required behavior,
 *  with thanks.  The data structures and control flow are this author's own work.
 *  --------------------------------------------------------------------------
 *
 *  Implementation notes
 *  --------------------
 *  This design is deliberately tuned to THIS project's workload, which differs
 *  from a general-purpose emulator's: we run only a handful of live timers (the
 *  VIA T1/T2 one-shots, a couple of Cuda/main-loop timers), but they are
 *  re-armed very frequently and sometimes from a memory-fault handler.  So the
 *  cost that matters here is per-arm overhead and reentrancy safety, not
 *  large-N ordering.  That shapes two choices:
 *
 *  1. A flat vector of records with a fresh linear scan per pump, NOT a
 *     std::priority_queue / binary heap.  At our N a linear scan is already
 *     optimal, and -- crucially -- the pump must tolerate callbacks that add OR
 *     cancel timers (including a sibling still in the current batch) mid-flight;
 *     a heap's internal ordering would be invalidated by such reentrant edits.
 *     Records are heap-allocated so the vector may reallocate (from a reentrant
 *     add) without dangling the record a callback is touching.  Ties break by
 *     ascending event_id == insertion order => stable FIFO.  The lock is released
 *     around every callback, so a callback re-entering add/cancel just
 *     re-acquires it without deadlock.
 *
 *  2. Spent records are RECYCLED through a small freelist instead of being
 *     freed, so the frequently re-armed VIA timers don't churn the allocator
 *     on the fault path (see dev_via6522.cpp).  new/delete happens only when
 *     the live+free set grows past what we've seen before.
 */

#include "event_sched.h"

#include <atomic>
#include <cstddef>
#include <limits>
#include <mutex>
#include <vector>

// ---------------------------------------------------------------------------
// Process-global cooperative-yield flag (free function, affects all instances).
// ---------------------------------------------------------------------------
static std::atomic<bool> g_event_sched_yielded(false);

void EventSchedulerYield(bool on)
{
	g_event_sched_yielded.store(on, std::memory_order_relaxed);
}

// Default true: while yielded, report the slice to the next FIRE-ELIGIBLE
// deadline rather than the idle sentinel (#416; see event_sched.h).
static std::atomic<bool> g_event_sched_slice_while_yielded(true);

void EventSchedulerSliceWhileYielded(bool on)
{
	g_event_sched_slice_while_yielded.store(on, std::memory_order_relaxed);
}

// #1953 (NS_DETLOG, default off): see event_sched.h.
static std::atomic<EventSchedulerFireObserver> g_event_sched_fire_observer(nullptr);

void EventSchedulerSetFireObserver(EventSchedulerFireObserver fn)
{
	g_event_sched_fire_observer.store(fn, std::memory_order_release);
}

// ---------------------------------------------------------------------------

namespace {

// Upper bound on a reported slice.  The pump thread in main_unix re-arms its
// wait at least this often; matches the documented "cap 10ms".
const uint64_t kMaxSliceNs = 10000000ull; // 10 ms

// Cap on recycled (spent) records retained for reuse.  Comfortably above our
// live-timer count; anything beyond this is freed rather than pooled so an
// unusual burst can't pin memory forever.
const size_t kFreelistCap = 32;

struct TimerRec {
	uint32_t  event_id;
	uint64_t  deadline;          // absolute, ns
	uint64_t  period;            // 0 => one-shot
	bool      fire_while_yielded;
	bool      dead;              // cancelled / spent; swept lazily
	EventScheduler::EventFn fn;
};

} // namespace

struct EventScheduler::Impl {
	std::mutex                  lock;        // guards everything below
	std::vector<TimerRec *>     timers;
	std::vector<TimerRec *>     recycled;    // freelist of spent records
	std::function<uint64_t()>   clock_fn;
	QueueChangedFn           notify;
	uint32_t                    next_id;
	uint32_t                    time_scale;

	Impl() : next_id(1), time_scale(1) {}

	uint64_t now_ns() {
		return clock_fn ? clock_fn() : 0;
	}

	// Caller must hold `lock`.  Appends a timer (reusing a recycled record when
	// one is available), returns its event_id.
	uint32_t insert_locked(uint64_t deadline, uint64_t period,
	                       EventScheduler::EventFn fn, bool fwy) {
		TimerRec *t;
		if (!recycled.empty()) {
			t = recycled.back();
			recycled.pop_back();
		} else {
			t = new TimerRec();
		}
		t->event_id = next_id++;
		t->deadline = deadline;
		t->period = period;
		t->fire_while_yielded = fwy;
		t->dead = false;
		t->fn = fn;
		timers.push_back(t);
		return t->event_id;
	}

	// Drop every record flagged dead, recycling it onto the freelist (capped).
	// Caller must hold `lock`.
	void sweep_dead_locked() {
		size_t w = 0;
		for (size_t r = 0; r < timers.size(); ++r) {
			if (timers[r]->dead) {
				timers[r]->fn = NULL;       // release captured state now
				if (recycled.size() < kFreelistCap)
					recycled.push_back(timers[r]);
				else
					delete timers[r];
			} else {
				timers[w++] = timers[r];
			}
		}
		timers.resize(w);
	}
};

EventScheduler::EventScheduler() : m(new Impl()) {}

EventScheduler::~EventScheduler()
{
	for (size_t i = 0; i < m->timers.size(); ++i)
		delete m->timers[i];
	for (size_t i = 0; i < m->recycled.size(); ++i)
		delete m->recycled[i];
	delete m;
}

void EventScheduler::set_clock_source(const std::function<uint64_t()> &now_fn)
{
	std::lock_guard<std::mutex> g(m->lock);
	m->clock_fn = now_fn;
}

void EventScheduler::set_queue_changed_hook(const QueueChangedFn &hook)
{
	std::lock_guard<std::mutex> g(m->lock);
	m->notify = hook;
}

void EventScheduler::set_time_scale(uint32_t scale)
{
	std::lock_guard<std::mutex> g(m->lock);
	m->time_scale = (scale >= 1 && scale <= 16) ? scale : 1;
}

// All registration paths funnel through here so the "exactly one notify per
// add" contract lives in a single place.
uint32_t EventScheduler::schedule_at(uint64_t deadline_ns, uint64_t period_ns,
                                     EventFn fn, bool fire_while_yielded)
{
	QueueChangedFn notify_copy;
	uint32_t event_id;
	{
		std::lock_guard<std::mutex> g(m->lock);
		event_id = m->insert_locked(deadline_ns, period_ns, fn, fire_while_yielded);
		notify_copy = m->notify;
	}
	// Fire the wake outside our lock (it may take other locks / re-enter add).
	if (notify_copy)
		notify_copy();
	return event_id;
}

uint32_t EventScheduler::schedule_in(uint64_t delay_ns, EventFn fn,
                                     bool fire_while_yielded)
{
	uint64_t now;
	{
		std::lock_guard<std::mutex> g(m->lock);
		now = m->now_ns();
	}
	return schedule_at(now + delay_ns, 0, fn, fire_while_yielded);
}

uint32_t EventScheduler::schedule_next_pass(EventFn fn)
{
	uint64_t now;
	{
		std::lock_guard<std::mutex> g(m->lock);
		now = m->now_ns();
	}
	// Deadline == now => due on the next pump.
	return schedule_at(now, 0, fn, false);
}

uint32_t EventScheduler::schedule_repeating(uint64_t period_ns, EventFn fn)
{
	return schedule_repeating(period_ns, period_ns, fn);
}

uint32_t EventScheduler::schedule_repeating(uint64_t period_ns, uint64_t first_delay_ns, EventFn fn)
{
	uint64_t now;
	{
		std::lock_guard<std::mutex> g(m->lock);
		now = m->now_ns();
	}
	return schedule_at(now + first_delay_ns, period_ns, fn, false);
}

void EventScheduler::cancel_event(uint32_t event_id)
{
	std::lock_guard<std::mutex> g(m->lock);
	for (size_t i = 0; i < m->timers.size(); ++i) {
		if (m->timers[i]->event_id == event_id && !m->timers[i]->dead) {
			// Flag-only: a pump may be mid-batch (we could be inside a
			// callback). The next scan skips it; it is reclaimed on sweep.
			m->timers[i]->dead = true;
			break;
		}
	}
}

void EventScheduler::cancel_all_events()
{
	std::lock_guard<std::mutex> g(m->lock);
	for (size_t i = 0; i < m->timers.size(); ++i)
		m->timers[i]->dead = true;
	m->sweep_dead_locked();
}

bool EventScheduler::reschedule_event(uint32_t event_id, uint64_t new_deadline_ns,
                                      uint64_t new_period_ns)
{
	QueueChangedFn notify_copy;
	bool found = false;
	bool earlier = false;
	{
		std::lock_guard<std::mutex> g(m->lock);
		for (size_t i = 0; i < m->timers.size(); ++i) {
			TimerRec *t = m->timers[i];
			if (t->event_id == event_id && !t->dead) {
				earlier = new_deadline_ns < t->deadline;
				t->deadline = new_deadline_ns;
				t->period = new_period_ns;
				found = true;
				if (earlier)
					notify_copy = m->notify;
				break;
			}
		}
	}
	if (earlier && notify_copy)
		notify_copy();
	return found;
}

void EventScheduler::ResetAndClearAll()
{
	std::lock_guard<std::mutex> g(m->lock);
	for (size_t i = 0; i < m->timers.size(); ++i)
		m->timers[i]->dead = true;
	m->sweep_dead_locked();
	m->next_id = 1;
}

size_t EventScheduler::PendingCount() const
{
	std::lock_guard<std::mutex> g(m->lock);
	size_t count = 0;
	for (size_t i = 0; i < m->timers.size(); ++i) {
		if (!m->timers[i]->dead)
			++count;
	}
	return count;
}

bool EventScheduler::GetTimerDeadline(uint32_t event_id,
                                      uint64_t *out_deadline_ns,
                                      uint64_t *out_period_ns) const
{
	if (!event_id)
		return false;
	std::lock_guard<std::mutex> g(m->lock);
	for (size_t i = 0; i < m->timers.size(); ++i) {
		const TimerRec *t = m->timers[i];
		if (!t->dead && t->event_id == event_id) {
			if (out_deadline_ns)
				*out_deadline_ns = t->deadline;
			if (out_period_ns)
				*out_period_ns = t->period;
			return true;
		}
	}
	return false;
}

uint64_t EventScheduler::CurrentTimeNS() const
{
	std::lock_guard<std::mutex> g(m->lock);
	return m->now_ns();
}

uint32_t EventScheduler::TimeScale() const
{
	std::lock_guard<std::mutex> g(m->lock);
	return m->time_scale;
}

uint64_t EventScheduler::run_due_events(bool *pump_again)
{
	if (pump_again)
		*pump_again = false;
	const bool yielded = g_event_sched_yielded.load(std::memory_order_relaxed);

	std::unique_lock<std::mutex> g(m->lock);
	if (!m->clock_fn)
		return 0;
	const uint64_t now = m->now_ns();

	// Fire every due, eligible timer, earliest-deadline first (FIFO on ties).
	for (;;) {
		TimerRec *best = NULL;
		for (size_t i = 0; i < m->timers.size(); ++i) {
			TimerRec *t = m->timers[i];
			if (t->dead)
				continue;
			if (yielded && !t->fire_while_yielded)
				continue;                  // suppressed, but kept queued
			if (t->deadline > now)
				continue;                  // not due yet
			if (best == NULL ||
			    t->deadline < best->deadline ||
			    (t->deadline == best->deadline && t->event_id < best->event_id))
				best = t;
		}
		if (best == NULL)
			break;

		EventScheduler::EventFn fn = best->fn;   // copy before unlock/realloc
		const uint32_t fired_id = best->event_id;
		const uint64_t fired_period = best->period;
		if (best->period != 0) {
			// Cyclic re-arm with missed-beat COLLAPSE: advance by one
			// period, but if that is still in the past, jump to
			// now+period (no catch-up loop => one fire per pump).
			uint64_t next = best->deadline + best->period;
			if (next <= now)
				next = now + best->period;
			best->deadline = next;
		} else {
			best->dead = true;            // one-shot: spent
		}

		// Run the callback with the lock released so it may re-enter
		// schedule_*/cancel_* on this instance.
		g.unlock();
		// #1953: report the fire before the callback runs, so the record precedes any
		// SetInterruptFlag/0x3f00 record the callback itself produces.  Outside the lock,
		// like the callback: the observer may take its own (lock-free) path.
		if (EventSchedulerFireObserver obs =
		        g_event_sched_fire_observer.load(std::memory_order_acquire))
			obs(fired_id, fired_period);
		fn();
		g.lock();
		// `best` may now be dead (cancelled by the callback) but is still a
		// valid pointer until we sweep; the next scan re-reads live state.
	}

	m->sweep_dead_locked();

	// Report the slice until the next pending deadline.
	if (yielded && !g_event_sched_slice_while_yielded.load(std::memory_order_relaxed))
		return 0;                          // pre-#416 legacy: idle sentinel
	//
	// While yielded this scan must consider exactly the timers the loop above is
	// willing to FIRE (fire_while_yielded), and no others. Reporting 0 here — the
	// historical behaviour — told the pump "idle", so it slept its 10ms cap and a
	// 20us fire_while_yielded re-arm landed up to 10ms late. On the HEAVY NewWorld
	// path EventSchedulerYield(true) is latched for the whole post-boot life
	// (sheepshaver_glue T3+T4), so EVERY Cuda SR byte paid that quantisation:
	// measured ~7.5ms/byte, ~41.5ms per 6-byte ADB packet, capping mouse delivery
	// at ~45%. Suppressed timers are still skipped, so they neither fire nor
	// shorten the slice.
	uint64_t next_deadline = std::numeric_limits<uint64_t>::max();
	bool any = false;
	for (size_t i = 0; i < m->timers.size(); ++i) {
		TimerRec *t = m->timers[i];
		if (t->dead)
			continue;
		if (yielded && !t->fire_while_yielded)
			continue;                  // suppressed: cannot fire, must not gate the slice
		any = true;
		if (t->deadline < next_deadline)
			next_deadline = t->deadline;
	}
	if (!any)
		return 0;
	if (next_deadline <= now) {
		// Due-but-suppressed edge: the deadline has passed but the timer did not
		// fire this pass. The caller must re-pump promptly, NOT treat this as an
		// idle window -- conflating the two delayed every such timer by the
		// pump's 10ms idle cap (measured: Cuda SR re-arm, ~20us intended, landed
		// bimodally at <50us or >=10ms).
		if (pump_again)
			*pump_again = true;
		return 0;
	}

	uint64_t slice = next_deadline - now;
	if (m->time_scale > 1)
		slice = slice / m->time_scale + (slice % m->time_scale != 0);
	if (slice > kMaxSliceNs)
		slice = kMaxSliceNs;
	return slice;
}

bool EventScheduler::next_deadline(uint64_t *deadline_ns, uint64_t *now_ns)
{
	const bool yielded = g_event_sched_yielded.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> g(m->lock);
	if (now_ns)
		*now_ns = m->now_ns();
	// The same eligibility filter as run_due_events' fire loop and slice scan: a suppressed
	// timer can neither fire nor shorten the budget.
	uint64_t best = std::numeric_limits<uint64_t>::max();
	bool any = false;
	for (size_t i = 0; i < m->timers.size(); ++i) {
		const TimerRec *t = m->timers[i];
		if (t->dead)
			continue;
		if (yielded && !t->fire_while_yielded)
			continue;
		any = true;
		if (t->deadline < best)
			best = t->deadline;
	}
	if (any && deadline_ns)
		*deadline_ns = best;
	return any;
}
