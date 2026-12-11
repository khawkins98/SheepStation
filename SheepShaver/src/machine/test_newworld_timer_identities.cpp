/* Static ownership witness: production NewWorldMachine is linked unchanged
 * against this non-virtual EventScheduler substitute. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "newworld_machine.h"
#include "event_sched.h"

static uint32_t added[6], cancelled[6], next_id;
static unsigned add_count, cancel_count;
static void reset_scheduler(uint32_t first) { add_count = cancel_count = 0; next_id = first; }

EventScheduler::EventScheduler() : m(NULL) {}
EventScheduler::~EventScheduler() {}
uint32_t EventScheduler::schedule_at(uint64_t, uint64_t, EventFn, bool)
{ assert(add_count < 6); uint32_t id = next_id; added[add_count++] = id; next_id += 0x27u; return id; }
void EventScheduler::cancel_event(uint32_t id) { assert(cancel_count < 6); cancelled[cancel_count++] = id; }
void EventScheduler::set_clock_source(const std::function<uint64_t()> &) {}
void EventScheduler::set_queue_changed_hook(const QueueChangedFn &) {}
void EventScheduler::set_time_scale(uint32_t) {}
uint32_t EventScheduler::schedule_in(uint64_t, EventFn, bool) { return 0; }
uint32_t EventScheduler::schedule_next_pass(EventFn) { return 0; }
uint32_t EventScheduler::schedule_repeating(uint64_t, EventFn) { return 0; }
uint32_t EventScheduler::schedule_repeating(uint64_t, uint64_t, EventFn) { return 0; }
void EventScheduler::cancel_all_events() {}
bool EventScheduler::reschedule_event(uint32_t, uint64_t, uint64_t) { return false; }
uint64_t EventScheduler::run_due_events(bool *) { return 0; }

static uint64_t now_ns(void *) { return 1000; }
static bool locked_call(uint32_t, void (*fn)(void *), void *opaque) { fn(opaque); return true; }
static void configure(NewWorldMachine &m, bool display, bool usb, bool hid, EventScheduler *s)
{
	NewWorldDisplayConfig dc = {}; dc.enabled = display; assert(m.ConfigureDisplay(dc));
	NewWorldUSBConfig uc = {}; uc.enabled = usb; uc.hid_mouse_enabled = hid; uc.now_ns = now_ns;
	assert(m.ConfigureUSB(uc));
	NewWorldProducerConfig pc = {}; pc.scheduler = s; pc.now_ns = now_ns; pc.locked_call = locked_call;
	assert(m.ConfigureProducers(pc));
}
static void expect(const uint32_t *ids, unsigned n)
{
	assert(add_count == n && cancel_count == n);
	for (unsigned i = 0; i < n; ++i) { assert(added[i] != 0); assert(cancelled[i] == ids[i]); }
}
int main()
{
	EventScheduler scheduler;
	reset_scheduler(0x1357u); NewWorldMachine full; configure(full, true, true, true, &scheduler);
	assert(full.StartProducers()); full.StopProducers();
	const uint32_t full1[] = {0x1357u, 0x137eu, 0x13a5u}; expect(full1, 3);
	full.StopProducers(); assert(cancel_count == 3);
	reset_scheduler(0x2468u); assert(full.StartProducers()); full.StopProducers();
	const uint32_t full2[] = {0x2468u, 0x248fu, 0x24b6u}; expect(full2, 3);
	reset_scheduler(0x3521u); NewWorldMachine no_hid; configure(no_hid, false, true, false, &scheduler);
	assert(no_hid.StartProducers()); no_hid.StopProducers(); const uint32_t frame[] = {0x3521u}; expect(frame, 1);
	reset_scheduler(0x4a13u); NewWorldMachine display; configure(display, true, false, false, &scheduler);
	assert(display.StartProducers()); display.StopProducers(); const uint32_t vbl[] = {0x4a13u}; expect(vbl, 1);
	reset_scheduler(0x5b29u); NewWorldMachine disabled; configure(disabled, false, false, false, &scheduler);
	assert(disabled.StartProducers()); disabled.StopProducers(); assert(add_count == 0 && cancel_count == 0);
	reset_scheduler(0x6c31u); NewWorldMachine one, two; configure(one, true, true, false, &scheduler); configure(two, true, true, false, &scheduler);
	assert(one.StartProducers() && two.StartProducers()); one.StopProducers();
	assert(add_count == 4); const uint32_t one_ids[] = {0x6c31u, 0x6c58u};
	assert(cancel_count == 2 && cancelled[0] == one_ids[0] && cancelled[1] == one_ids[1]);
	two.StopProducers(); assert(cancel_count == 4); assert(cancelled[2] == 0x6c7fu && cancelled[3] == 0x6ca6u);
	puts("newworld timer identity fixture: PASS"); return 0;
}
