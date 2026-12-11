/* Standalone unit test for the independently implemented EventScheduler. Fake time source;
 * asserts ordering, one-shot/cyclic semantics, drift correction, cancel, and the
 * no-lock-during-callback contract (cancel/add from inside a callback). */
#include "event_sched.h"
#include "virt_clock.h"
#include "../../../shared/include/timer_scale.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static uint64_t fake_ns = 0;
static uint64_t fake_clock_now(void *) { return fake_ns; }

int main()
{
	EventScheduler es;
	es.set_clock_source([]() { return fake_ns; });
	int notifies = 0;
	es.set_queue_changed_hook([&]() { notifies++; });

	// Empty queue: slice 0.
	CHECK(es.run_due_events() == 0);

	// --- Ordering + one-shot fires exactly once ---
	std::vector<int> fired;
	es.schedule_in(300, [&]() { fired.push_back(3); });
	es.schedule_in(100, [&]() { fired.push_back(1); });
	es.schedule_in(200, [&]() { fired.push_back(2); });
	CHECK(notifies == 3);
	uint64_t slice = es.run_due_events();
	CHECK(fired.empty() && slice == 100);     // nothing expired; next expiry in 100ns
	fake_ns = 250;
	slice = es.run_due_events();
	CHECK(fired.size() == 2 && fired[0] == 1 && fired[1] == 2);
	CHECK(slice == 50);                       // 300 - 250
	fake_ns = 300;
	CHECK(es.run_due_events() == 0);          // last one fired; queue empty
	CHECK(fired.size() == 3 && fired[2] == 3);
	fake_ns = 400;
	es.run_due_events();
	CHECK(fired.size() == 3);                 // one-shots never re-fire

	// --- Cyclic timer with drift correction: a missed beat collapses (re-arm at now+interval) ---
	fake_ns = 0;
	int cyc = 0;
	uint32_t cid = es.schedule_repeating(100, [&]() { cyc++; });
	fake_ns = 100; es.run_due_events(); CHECK(cyc == 1);
	fake_ns = 200; es.run_due_events(); CHECK(cyc == 2);
	fake_ns = 550; es.run_due_events();       // missed beats: fires once, re-arms at now+interval
	CHECK(cyc == 3);
	uint64_t s2 = es.run_due_events();
	CHECK(s2 == 100);                          // next at 650, not at 400
	es.cancel_event(cid);
	fake_ns = 1000; es.run_due_events(); CHECK(cyc == 3);

	// --- cancel by id: cancel a MIDDLE timer first, then the head (both removal paths) ---
	fired.clear();
	uint32_t a = es.schedule_in(100, [&]() { fired.push_back(10); });
	uint32_t b = es.schedule_in(200, [&]() { fired.push_back(20); });
	uint32_t cd = es.schedule_in(300, [&]() { fired.push_back(30); });
	(void)cd;
	es.cancel_event(b);                        // cancel the middle timer while a is still head
	es.cancel_event(a);                        // then cancel the head
	fake_ns += 1000; es.run_due_events();
	CHECK(fired.size() == 1 && fired[0] == 30);

	// --- add/cancel from INSIDE a callback (no deadlock; lock released during callbacks) ---
	fired.clear();
	es.schedule_in(10, [&]() {
		es.schedule_in(5, [&]() { fired.push_back(99); });
	});
	fake_ns += 10; es.run_due_events();        // outer fires, schedules inner at +5
	fake_ns += 5;  es.run_due_events();
	CHECK(fired.size() == 1 && fired[0] == 99);

	// --- immediate timer fires on the next run_due_events ---
	int imm = 0;
	es.schedule_next_pass([&]() { imm++; });
	es.run_due_events();
	CHECK(imm == 1);

	// --- cancel a SIBLING from inside a callback ---
	fired.clear();
	uint32_t sib = es.schedule_in(20, [&]() { fired.push_back(2); });
	es.schedule_in(10, [&]() { es.cancel_event(sib); fired.push_back(1); });
	fake_ns += 1000; es.run_due_events();
	CHECK(fired.size() == 1 && fired[0] == 1);   // sibling cancelled before its deadline scan

	// --- same-deadline tiebreak: FIFO by insertion id ---
	fired.clear();
	es.schedule_in(50, [&]() { fired.push_back(1); });
	es.schedule_in(50, [&]() { fired.push_back(2); });
	es.schedule_in(50, [&]() { fired.push_back(3); });
	fake_ns += 50; es.run_due_events();
	CHECK(fired.size() == 3 && fired[0] == 1 && fired[1] == 2 && fired[2] == 3);

	// --- Guest-time dilation returns a host-domain pump wait ---
	es.set_time_scale(4);
	int scaled = 0;
	es.schedule_in(40, [&]() { scaled++; });
	CHECK(es.run_due_events() == 10);
	fake_ns += 39;
	CHECK(es.run_due_events() == 1 && scaled == 0);
	fake_ns += 1;
	CHECK(es.run_due_events() == 0 && scaled == 1);

	// --- Integrated VirtClock + scheduler: one host wait reaches guest deadline ---
	VirtClock vc;
	fake_ns = 1000;
	VirtClockInit(&vc, 25000000u, fake_clock_now, NULL);
	VirtClockSetTimeScale(&vc, 4);
	EventScheduler integrated;
	integrated.set_clock_source([&]() { return VirtClockNowNS(&vc); });
	integrated.set_time_scale(4);
	int integrated_fired = 0;
	integrated.schedule_in(41, [&]() { integrated_fired++; });
	uint64_t host_wait = integrated.run_due_events();
	CHECK(host_wait == 11);
	fake_ns += host_wait;
	CHECK(integrated.run_due_events() == 0 && integrated_fired == 1);
	CHECK(TimerScaleGuestDurationToHost(41, 4) == 11);
	CHECK(TimerScaleHostDurationToGuest(11, 4) == 44);

	// --- #1953 fire observer (NS_DETLOG's HOST_SCHED_FIRE source) ---
	// Called once per fire, BEFORE the callback, with the id and interval; it observes only
	// (clearing it restores the silent path, and it never changes what fires).
	{
		static std::vector<std::pair<uint32_t, uint64_t> > seen;
		static int cb_count_at_observe = -1;
		static int cb_count = 0;
		seen.clear();
		EventScheduler obs_es;
		uint64_t obs_ns = 0;
		obs_es.set_clock_source([&]() { return obs_ns; });
		EventSchedulerSetFireObserver([](uint32_t id, uint64_t interval) {
			seen.push_back(std::make_pair(id, interval));
			cb_count_at_observe = cb_count;
		});
		const uint32_t one = obs_es.schedule_in(10, [&]() { cb_count++; });
		const uint32_t cyc = obs_es.schedule_repeating(40, []() {});
		obs_es.run_due_events();
		CHECK(seen.empty());                          // nothing due: no record
		obs_ns = 10;
		obs_es.run_due_events();
		CHECK(seen.size() == 1 && seen[0].first == one && seen[0].second == 0);
		CHECK(cb_count_at_observe == 0 && cb_count == 1);   // observed before the callback
		obs_ns = 40;
		obs_es.run_due_events();
		CHECK(seen.size() == 2 && seen[1].first == cyc && seen[1].second == 40);
		EventSchedulerSetFireObserver(nullptr);
		obs_ns = 80;
		obs_es.run_due_events();
		CHECK(seen.size() == 2);                      // cleared: the cyclic fire is not reported
	}

	/* --- reschedule_event: in-place deadline/period update + notify only on earlier --- */
	{
		EventScheduler rs;
		uint64_t rnow = 0;
		unsigned notifies = 0, fires = 0;
		rs.set_clock_source([&]() { return rnow; });
		rs.set_queue_changed_hook([&]() { notifies++; });
		const uint32_t id = rs.schedule_at(1000, 1000, [&]() { fires++; }, true);
		CHECK(notifies == 1);
		/* Moving later (1 ms -> 16 ms quiet) does NOT spuriously kick the pump. */
		CHECK(rs.reschedule_event(id, 16000, 16000));
		CHECK(notifies == 1);
		rnow = 5000;
		rs.run_due_events();
		CHECK(fires == 0);
		/* Moving earlier (immediate wake at now=5000, 1 ms period) kicks the pump. */
		CHECK(rs.reschedule_event(id, rnow, 1000));
		CHECK(notifies == 2);
		rs.run_due_events();
		CHECK(fires == 1);
		rnow = 6000;
		rs.run_due_events();
		CHECK(fires == 2);
		rs.cancel_event(id);
		CHECK(!rs.reschedule_event(id, 7000, 1000));
	}

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
