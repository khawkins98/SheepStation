/* Unit tests for NS_VIRT_EVENTS=cpu (ns_virt_events.h, #1999/#2000): the host-event ring and
 * CPU-thread EventScheduler servicing.
 *
 * WHY THESE EXIST.  The switch moves guest-visible writes from host threads to the CPU thread
 * through a lock-free ring, and moves run_due_events from the pump to the CPU thread.  It is
 * only safe if (a) a malformed setting refuses, (b) the ring is FIFO per producer under
 * concurrent producers and a concurrent consumer, (c) a full ring never loses an effect and
 * always COUNTS what it coalesced, (d) a timer's work deadline is never early and always ahead
 * of the counter (so a poll cannot re-enter itself), and (e) CPU-thread servicing fires the
 * same callbacks at the same work values on every run of the same work sequence.
 *
 * WHAT THEY DO NOT ESTABLISH: that main_unix.cpp routes every producer through the ring, that
 * check_spcflags drains it, or that a boot's writes came from the CPU thread.  The boot-log
 * receipts `[VIRT-EVENTS] REPORT ... polls=` and `[VIRT-EVENTS] WITNESS ... other=0` are the
 * in-band evidence for that.  The servicing model below mirrors ns_virt_tick_cpu_poll's timer
 * block and ve_timer_recompute by hand; it is a model, not the emulator's code path.
 */
#include "ns_virt_tick.h"
#include "ns_virt_events.h"
#include "event_sched.h"

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void test_parse_mode(void)
{
	CHECK(ns_virt_events_parse_mode(NULL) == NS_VIRT_EVENTS_UNSET);
	CHECK(ns_virt_events_parse_mode("") == NS_VIRT_EVENTS_UNSET);
	CHECK(ns_virt_events_parse_mode("off") == NS_VIRT_EVENTS_UNSET);
	CHECK(ns_virt_events_parse_mode("0") == NS_VIRT_EVENTS_UNSET);
	CHECK(ns_virt_events_parse_mode("cpu") == NS_VIRT_EVENTS_ARMED);
	CHECK(ns_virt_events_parse_mode("CPU") == NS_VIRT_EVENTS_INVALID);
	CHECK(ns_virt_events_parse_mode("1") == NS_VIRT_EVENTS_INVALID);
	CHECK(ns_virt_events_parse_mode("icount") == NS_VIRT_EVENTS_INVALID);
	CHECK(ns_virt_events_parse_mode("cpu ") == NS_VIRT_EVENTS_INVALID);
}

static ns_ve_ring g_ring;   /* static: 24 KiB of slots */

static void test_fifo_single_thread(void)
{
	g_ring.init();
	for (uint64_t i = 0; i < 100; i++)
		CHECK(g_ring.push(NS_VE_TICKS_16A, i));
	CHECK(g_ring.maybe_nonempty());
	uint64_t expect = 0, bad = 0;
	g_ring.drain([&](uint8_t k, uint64_t p, bool c) {
		if (k != NS_VE_TICKS_16A || p != expect || c) bad++;
		expect++;
	});
	CHECK(bad == 0);
	CHECK(expect == 100);
	CHECK(g_ring.applied[NS_VE_TICKS_16A] == 100);
	CHECK(g_ring.pushed[NS_VE_TICKS_16A].load() == 100);
	CHECK(!g_ring.maybe_nonempty());
	CHECK(g_ring.total_overflowed() == 0);
}

/* Slot sequences wrap many times; the ring must stay FIFO and never report a full ring that
 * is not full. */
static void test_wraparound(void)
{
	g_ring.init();
	uint64_t next_push = 0, next_pop = 0, bad = 0;
	for (int round = 0; round < 20; round++) {
		for (uint32_t i = 0; i < NS_VE_RING_CAP - 3; i++)
			if (!g_ring.push(NS_VE_TIME_20C, next_push++)) bad++;
		g_ring.drain([&](uint8_t, uint64_t p, bool c) {
			if (c || p != next_pop) bad++;
			next_pop++;
		});
	}
	CHECK(bad == 0);
	CHECK(next_pop == next_push);
	CHECK(g_ring.total_overflowed() == 0);
}

/* A full ring folds, counts, and still delivers every effect: OR of flags, SUM of Ticks
 * deltas, the LATEST Time, one PIC edge per batch. */
static void test_overflow_never_loses_an_effect(void)
{
	g_ring.init();
	uint64_t ring_ok = 0;
	for (uint32_t i = 0; i < NS_VE_RING_CAP; i++)
		ring_ok += g_ring.push(NS_VE_TICKS_16A, 1) ? 1 : 0;
	CHECK(ring_ok == NS_VE_RING_CAP);
	/* The ring is now full: everything below must coalesce. */
	CHECK(!g_ring.push(NS_VE_TICKS_16A, 5));
	CHECK(!g_ring.push(NS_VE_TICKS_16A, 7));
	CHECK(!g_ring.push(NS_VE_INTFLAG, 0x10));
	CHECK(!g_ring.push(NS_VE_INTFLAG, 0x01));
	CHECK(!g_ring.push(NS_VE_INTFLAG, 0));
	CHECK(!g_ring.push(NS_VE_TIME_20C, 1000));
	CHECK(!g_ring.push(NS_VE_TIME_20C, 1001));
	CHECK(!g_ring.push(NS_VE_SYNTH_PIC, 0));
	CHECK(!g_ring.push(NS_VE_SYNTH_PIC, 0));
	CHECK(g_ring.overflowed[NS_VE_TICKS_16A].load() == 2);
	CHECK(g_ring.overflowed[NS_VE_INTFLAG].load() == 3);
	CHECK(g_ring.overflowed[NS_VE_TIME_20C].load() == 2);
	CHECK(g_ring.overflowed[NS_VE_SYNTH_PIC].load() == 2);
	CHECK(g_ring.total_overflowed() == 9);
	uint64_t ticks = 0, n_ring = 0, n_coal = 0, time_v = 0, pic = 0;
	uint32_t flags = 0, zero_flag_applies = 0;
	g_ring.drain([&](uint8_t k, uint64_t p, bool c) {
		(c ? n_coal : n_ring)++;
		if (k == NS_VE_TICKS_16A) ticks += p;
		if (k == NS_VE_INTFLAG) { flags |= (uint32_t)p; if (!p) zero_flag_applies++; }
		if (k == NS_VE_TIME_20C) time_v = p;
		if (k == NS_VE_SYNTH_PIC) pic++;
	});
	CHECK(n_ring == NS_VE_RING_CAP);
	CHECK(ticks == NS_VE_RING_CAP + 12);          /* every delta kept */
	CHECK(flags == 0x11);                         /* every flag kept */
	CHECK(zero_flag_applies == 1);                /* SetInterruptFlag(0) re-check kept */
	CHECK(time_v == 1001);                        /* the latest Time wins */
	CHECK(pic == 1);                              /* edges collapse to one per batch */
	CHECK(n_coal == 5);                           /* flags, zero, ticks, time, pic */
	CHECK(g_ring.coalesced_applied == 5);
	CHECK(!g_ring.maybe_nonempty());
	/* After a drain the ring accepts records again. */
	CHECK(g_ring.push(NS_VE_TICKS_16A, 1));
}

/* MPSC under contention: 4 producers, a consumer draining concurrently.  Per producer, records
 * that went through the ring arrive in push order; nothing is lost (ring + coalesced sums to
 * everything pushed); the counters agree with what the consumer saw. */
static void test_mpsc_stress(void)
{
	g_ring.init();
	const int P = 4;
	const uint64_t N = 200000;
	std::atomic<int> done(0);
	std::vector<std::thread> prod;
	for (int p = 0; p < P; p++) {
		prod.emplace_back([p, &done]() {
			for (uint64_t i = 0; i < N; i++) {
				/* Alternate kinds: TICKS carries a unit delta (checkable as a sum even when
				 * coalesced); TIME carries (producer, seq) for the per-producer FIFO check. */
				if (i & 1)
					g_ring.push(NS_VE_TICKS_16A, 1);
				else
					g_ring.push(NS_VE_TIME_20C, ((uint64_t)p << 32) | i);
			}
			done.fetch_add(1);
		});
	}
	uint64_t last_seq[P];
	bool seen[P] = { false, false, false, false };
	uint64_t ticks = 0, time_ring = 0, time_coal = 0, order_bad = 0;
	auto apply = [&](uint8_t k, uint64_t pl, bool c) {
		if (k == NS_VE_TICKS_16A) { ticks += pl; return; }
		if (k != NS_VE_TIME_20C) { order_bad++; return; }
		if (c) { time_coal++; return; }
		time_ring++;
		const int who = (int)(pl >> 32);
		const uint64_t seq = pl & 0xffffffffull;
		if (who < 0 || who >= P) { order_bad++; return; }
		if (seen[who] && seq <= last_seq[who]) order_bad++;
		seen[who] = true;
		last_seq[who] = seq;
	};
	while (done.load() < P)
		g_ring.drain(apply);
	for (auto &t : prod)
		t.join();
	g_ring.drain(apply);
	const uint64_t time_pushed = g_ring.pushed[NS_VE_TIME_20C].load();
	const uint64_t time_ovf = g_ring.overflowed[NS_VE_TIME_20C].load();
	CHECK(order_bad == 0);
	CHECK(ticks == (uint64_t)P * N / 2);                        /* no Ticks delta lost */
	CHECK(time_pushed + time_ovf == (uint64_t)P * N / 2);       /* every push accounted */
	CHECK(time_ring == time_pushed);                           /* every ring record applied */
	CHECK((time_ovf == 0) == (time_coal == 0));                /* overflow <=> a coalesced apply */
	CHECK(!g_ring.maybe_nonempty());
	printf("test_ns_virt_events: mpsc %d x %llu pushes, ring=%llu coalesced(time)=%llu "
	       "overflowed=%llu\n", P, (unsigned long long)N,
	       (unsigned long long)(g_ring.pushed[NS_VE_TIME_20C].load() +
	                            g_ring.pushed[NS_VE_TICKS_16A].load()),
	       (unsigned long long)time_ovf, (unsigned long long)g_ring.total_overflowed());
}

/* The deadline conversion is the rounded-UP inverse of the nominal units->ns conversion that
 * pownap_wait uses, so a work deadline never lands before the nominal clock reaches ns. */
static void test_units_conversion_never_early(void)
{
	CHECK(NS_VE_HZ_MILLI == NS_VIRT_TICK_NOMINAL_HZ_MILLI);
	const uint64_t upts[] = { 1, 7, 100000, 250000, 1000003 };
	for (uint64_t upt : upts) {
		uint64_t x = 1;
		for (int i = 0; i < 2000; i++) {
			x = x * 6364136223846793005ull + 1442695040888963407ull;
			const uint64_t ns = x % 5000000000ull;    /* up to 5 s */
			const uint64_t u = ns_virt_events_ns_to_units_ceil(ns, upt);
			CHECK(ns_virt_tick_units_to_nominal_ns(u, upt) >= ns);        /* not early */
			if (u > 0)
				CHECK(ns_virt_tick_units_to_nominal_ns(u - 1, upt) < ns); /* the smallest */
		}
	}
	CHECK(ns_virt_events_ns_to_units_ceil(0, 100000) == 0);
	CHECK(ns_virt_events_ns_to_units_ceil(1, 0) == UINT64_MAX);
}

static void test_timer_work_deadline(void)
{
	/* No eligible timer: no deadline. */
	CHECK(ns_virt_events_timer_work_deadline(50, 1000, 0, 0, 100000) == UINT64_MAX);
	/* Already due (a callback added an immediate timer): the NEXT unit, never this poll. */
	CHECK(ns_virt_events_timer_work_deadline(50, 1000, 1, 1000, 100000) == 51);
	CHECK(ns_virt_events_timer_work_deadline(50, 1000, 1, 10, 100000) == 51);
	/* In the future: work + ceil(distance in units), at least one unit. */
	CHECK(ns_virt_events_timer_work_deadline(50, 1000, 1, 1001, 100000) == 51);
	const uint64_t d = ns_virt_events_timer_work_deadline(0, 0, 1, 16625000, 100000);
	CHECK(d == ns_virt_events_ns_to_units_ceil(16625000, 100000));
	CHECK(d > 0);
	/* Saturation instead of wrap. */
	CHECK(ns_virt_events_timer_work_deadline(UINT64_MAX - 1, 0, 1, 1000000000ull, 100000) ==
	      UINT64_MAX);
	/* host slice: time scale rounding, and the cap. */
	CHECK(ns_virt_events_host_slice(1000, 1, 10000000) == 1000);
	CHECK(ns_virt_events_host_slice(1001, 2, 10000000) == 501);
	CHECK(ns_virt_events_host_slice(0, 1, 10000000) == 10000000);
	CHECK(ns_virt_events_host_slice(50000000, 1, 10000000) == 10000000);
}

/* The combined budget: rearm takes min(tick, DEC, timer), and timer_armed=0 leaves the old
 * min(tick, DEC) exactly. */
static void test_rearm_budget(void)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	*s = ns_virt_tick_rt();
	s->units = 100;
	s->tick_deadline = 100;
	s->dec_deadline = 80;
	s->tb_armed = 1;
	s->timer_deadline = 30;
	ns_virt_tick_rearm(s);
	CHECK(s->deadline == 80);          /* timer not armed: ignored */
	s->timer_armed = 1;
	ns_virt_tick_rearm(s);
	CHECK(s->deadline == 30);
	s->timer_deadline = UINT64_MAX;
	ns_virt_tick_rearm(s);
	CHECK(s->deadline == 80);
	s->tb_armed = 0;
	ns_virt_tick_rearm(s);
	CHECK(s->deadline == 100);
	*s = ns_virt_tick_rt();
}

/* ---- CPU-thread timer servicing, modelled -------------------------------------------------
 * A virtual seam that is an exact function of the work counter (the nominal rate, floored as
 * ns_virt_tick_units_to_nominal_ns does), an EventScheduler reading it, and a CPU loop that
 * adds one unit at a time and, at each crossing of min(tick, timer), runs the model of
 * ns_virt_tick_cpu_poll's timer block + ve_timer_recompute.  Records (timer id, work) per
 * fire. */
struct Fire { uint32_t id; uint64_t work; uint64_t now_ns; uint64_t due_ns; };

static uint64_t g_work = 0;
static const uint64_t UPT = 100000;   /* the NS_VIRT_TICK default units per tick */

static uint64_t seam_ns(void) { return ns_virt_tick_units_to_nominal_ns(g_work, UPT); }

static std::vector<Fire> run_cpu_model(bool yield, uint64_t total_units, uint64_t *polls_out,
                                       uint64_t *max_late_units)
{
	g_work = 0;
	EventSchedulerYield(yield);
	EventScheduler sched;
	sched.set_clock_source([]() { return seam_ns(); });
	ns_virt_tick_rt *s = ns_virt_tick_state();
	*s = ns_virt_tick_rt();
	s->units = UPT;
	s->armed = 1;
	s->tick_deadline = ns_virt_tick_next_deadline(0, UPT);
	s->timer_armed = 1;
	s->timer_deadline = UINT64_MAX;
	ns_virt_tick_rearm(s);

	std::vector<Fire> fires;
	/* 1 kHz frame (fire_while_yielded, like the USB frame producer), 60.15 Hz VBL (fwy), and a
	 * non-fwy 300 us cyclic (like VIA/SCC: silenced while yielded), plus a one-shot that adds
	 * an immediate timer from inside its callback (the "already due" path). */
	uint64_t due_1k = 1000000, due_vbl = 16625000, due_via = 300000;
	uint32_t id_1k = 0, id_vbl = 0, id_via = 0, id_one = 0;
	id_1k = sched.schedule_at(1000000, 1000000, [&]() {
		fires.push_back({ id_1k, g_work, seam_ns(), due_1k }); due_1k += 1000000; }, true);
	id_vbl = sched.schedule_at(16625000, 16625000, [&]() {
		fires.push_back({ id_vbl, g_work, seam_ns(), due_vbl }); due_vbl += 16625000; }, true);
	id_via = sched.schedule_at(300000, 300000, [&]() {
		fires.push_back({ id_via, g_work, seam_ns(), due_via }); due_via += 300000; }, false);
	id_one = sched.schedule_at(5000000, 0, [&]() {
		fires.push_back({ id_one, g_work, seam_ns(), 5000000 });
		sched.schedule_next_pass([&]() { fires.push_back({ 999, g_work, seam_ns(), 0 }); });
	}, true);

	auto recompute = [&]() {
		uint64_t next = 0, now = 0;
		const bool any = sched.next_deadline(&next, &now);
		s->timer_deadline = ns_virt_events_timer_work_deadline(s->work, now, any ? 1 : 0, next,
		                                                        s->units);
		ns_virt_tick_rearm(s);
		CHECK(s->timer_deadline > s->work);   /* never re-enters this poll */
	};
	recompute();   /* the first CPU poll (main_unix raises it at CPU start) */
	uint64_t polls = 0;
	for (uint64_t i = 0; i < total_units; i++) {
		/* ns_virt_tick_add: one unit, compare against the combined deadline. */
		s->work++;
		g_work = s->work;
		if (s->work < s->deadline)
			continue;
		polls++;
		/* ns_virt_tick_cpu_poll's timer block, then the tick (DEC unarmed here). */
		if (s->timer_armed && s->work >= s->timer_deadline) {
			s->timer_deadline = UINT64_MAX;
			s->timer_taken++;
			ns_virt_tick_rearm(s);
			sched.run_due_events(nullptr);
			recompute();
		}
		if (s->work >= s->tick_deadline) {
			s->consumed++;
			s->tick_deadline = ns_virt_tick_next_deadline(s->consumed, s->units);
			ns_virt_tick_rearm(s);
		}
		CHECK(s->deadline > s->work);
	}
	*polls_out = polls;
	uint64_t late = 0;
	for (const Fire &f : fires) {
		if (f.id == 999)
			continue;
		CHECK(f.now_ns >= f.due_ns);   /* never early on the seam */
		const uint64_t earliest = ns_virt_events_ns_to_units_ceil(f.due_ns, UPT);
		CHECK(f.work >= earliest);
		if (f.work - earliest > late)
			late = f.work - earliest;
	}
	*max_late_units = late;
	EventSchedulerYield(false);
	*s = ns_virt_tick_rt();
	return fires;
}

static void test_cpu_servicing_is_deterministic(void)
{
	const uint64_t UNITS = 6015000ull * 2;   /* two nominal guest seconds */
	uint64_t polls_a = 0, polls_b = 0, late_a = 0, late_b = 0;
	const std::vector<Fire> a = run_cpu_model(false, UNITS, &polls_a, &late_a);
	const std::vector<Fire> b = run_cpu_model(false, UNITS, &polls_b, &late_b);
	CHECK(a.size() == b.size());
	bool same = a.size() == b.size();
	for (size_t i = 0; same && i < a.size(); i++)
		same = a[i].id == b[i].id && a[i].work == b[i].work;
	CHECK(same);                 /* the same callbacks at the same work values */
	CHECK(polls_a == polls_b);
	/* Two seconds: ~2000 frame fires, ~120 VBLs, ~6666 VIA fires, the one-shot and its child. */
	size_t n1k = 0, nvbl = 0, nvia = 0, none = 0, nchild = 0;
	for (const Fire &f : a) {
		n1k += (f.id == 1);   /* ids are registration order: 1 frame, 2 VBL, 3 VIA, 4 one-shot */
		nvbl += (f.id == 2);
		nvia += (f.id == 3);
		none += (f.id == 4);
		nchild += (f.id == 999);
	}
	CHECK(n1k >= 1990 && n1k <= 2000);
	CHECK(nvbl >= 119 && nvbl <= 121);
	CHECK(nvia >= 6600 && nvia <= 6667);
	CHECK(none == 1);
	CHECK(nchild == 1);          /* the immediate timer fired at the next unit's poll */
	/* Relative ceil can overshoot the absolute earliest unit by one (floor of `now`). */
	CHECK(late_a <= 1);
	printf("test_ns_virt_events: cpu servicing %zu fires, %llu polls, max_late=%llu unit\n",
	       a.size(), (unsigned long long)polls_a, (unsigned long long)late_a);
}

/* While yielded, only fire_while_yielded timers fire, and the budget ignores the others (a
 * suppressed timer must not shorten it -- that would poll for nothing). */
static void test_cpu_servicing_honours_yield(void)
{
	uint64_t polls = 0, late = 0;
	const std::vector<Fire> f = run_cpu_model(true, 6015000ull, &polls, &late);
	size_t nvia = 0, n1k = 0;
	for (const Fire &x : f) {
		nvia += (x.id == 3);
		n1k += (x.id == 1);
	}
	CHECK(nvia == 0);
	CHECK(n1k >= 995);
	CHECK(late <= 1);
}

static void test_next_deadline_peek(void)
{
	EventSchedulerYield(false);
	EventScheduler sched;
	uint64_t clock = 100;
	sched.set_clock_source([&]() { return clock; });
	uint64_t d = 0, now = 0;
	CHECK(!sched.next_deadline(&d, &now));
	CHECK(now == 100);
	int fired = 0;
	const uint32_t a = sched.schedule_at(500, 0, [&]() { fired++; });
	sched.schedule_at(900, 0, [&]() { fired++; });
	CHECK(sched.next_deadline(&d, &now) && d == 500);
	CHECK(fired == 0);                   /* a peek fires nothing */
	sched.cancel_event(a);
	CHECK(sched.next_deadline(&d) && d == 900);   /* dead timers are not a deadline */
	EventSchedulerYield(true);
	CHECK(!sched.next_deadline(&d));     /* non-fwy timers are suppressed while yielded */
	EventSchedulerYield(false);
	clock = 1000;
	sched.run_due_events(nullptr);
	CHECK(fired == 1);
	CHECK(!sched.next_deadline(&d));
}

/* ---- #1999 follow-up: sum_check=MISMATCH was a read race, not an accounting error ---------
 * A writer thread stores lane[0] and then work, in that order, as the JIT's generated code
 * does; a reader on another thread (the NS_TERM_DUMP drain thread on the timeout exit) can
 * land between the two.  The naive single read is allowed to see the +1; the stable read must
 * never report a mismatch for it, and must report MISMATCH for a real one. */
static void test_stable_read_race(void)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	*s = ns_virt_tick_rt();
	std::atomic<bool> stop(false);
	std::thread writer([&]() {
		while (!stop.load(std::memory_order_relaxed)) {
			__atomic_store_n(&s->lane[NS_VIRT_TICK_LANE_JIT],
			                 __atomic_load_n(&s->lane[NS_VIRT_TICK_LANE_JIT], __ATOMIC_RELAXED) + 1,
			                 __ATOMIC_RELAXED);
			__atomic_store_n(&s->work, __atomic_load_n(&s->work, __ATOMIC_RELAXED) + 1,
			                 __ATOMIC_RELAXED);
		}
	});
	/* #2247: a stable read can only fail here if the writer is PREEMPTED between its two
	 * stores and stays off-CPU for every retry -- the counter is then frozen at
	 * lane = work + 1, which reading alone cannot tell from a real error (see
	 * ns_virt_tick_stable_read).  A contended CI runner did exactly that once.  So the
	 * scheduling-independent claim is narrower: every stable failure this writer can cause is
	 * that frozen +1 window.  Any other disagreement (in particular sum < work, the direction
	 * a real "work moved without a lane" error takes, pinned below) is a genuine defect. */
	uint64_t naive_mismatch = 0, frozen_window = 0, other_fail = 0;
	for (int i = 0; i < 20000; i++) {
		const uint64_t l = __atomic_load_n(&s->lane[NS_VIRT_TICK_LANE_JIT], __ATOMIC_RELAXED);
		const uint64_t w = __atomic_load_n(&s->work, __ATOMIC_RELAXED);
		if (l != w) naive_mismatch++;
		uint64_t rw = 0, rs = 0;
		unsigned dis = 0;
		if (!ns_virt_tick_stable_read(s, 100000u, &rw, &rs, &dis) && dis == 100000u) {
			if (rs == rw + 1)
				frozen_window++;
			else
				other_fail++;
		}
	}
	stop.store(true);
	writer.join();
	CHECK(other_fail == 0);   /* the race only ever reads as the in-flight +1 window */
	printf("test_ns_virt_events: read race: naive single reads disagreed %llu/20000 times, "
	       "stable read 0 non-window mismatches (%llu frozen-writer windows)\n",
	       (unsigned long long)naive_mismatch, (unsigned long long)frozen_window);
	/* A real accounting error (work moved without a lane) is still caught. */
	*s = ns_virt_tick_rt();
	s->lane[NS_VIRT_TICK_LANE_JIT] = 10;
	s->work = 11;
	uint64_t rw = 0, rs = 0;
	unsigned dis = 0;
	CHECK(ns_virt_tick_stable_read(s, 50u, &rw, &rs, &dis) == 0);
	CHECK(dis == 50u && rw == 11 && rs == 10);
	s->work = 10;
	CHECK(ns_virt_tick_stable_read(s, 50u, &rw, &rs, &dis) == 1);
	*s = ns_virt_tick_rt();
}

static void test_rearm_floor(void)
{
	/* After a service that fired something: untouched. */
	CHECK(ns_virt_events_rearm_floor(100, 101, 1, 100000) == 101);
	/* After an empty service: at least units/100 ahead. */
	CHECK(ns_virt_events_rearm_floor(100, 101, 0, 100000) == 1100);
	CHECK(ns_virt_events_rearm_floor(100, 5000, 0, 100000) == 5000);
	CHECK(ns_virt_events_rearm_floor(100, UINT64_MAX, 0, 100000) == UINT64_MAX);
	CHECK(ns_virt_events_rearm_floor(100, 101, 0, 50) == 101);   /* floor >= 1 unit */
	CHECK(ns_virt_events_rearm_floor(UINT64_MAX - 3, UINT64_MAX - 2, 0, 100000) == UINT64_MAX);
}

/* ---- #1999 follow-up: the 23x mechanism, modelled -------------------------------------------
 * An idle guest: it naps (mtmsr POW), and when the nap returns with nothing pending it spins
 * in its `b .` safety loop, one work unit per iteration, until an interrupt.  Only the 60 Hz
 * tick interrupts it; a 1 kHz scheduler timer (the USB frame) interrupts nothing.  A nap sleeps
 * the NOMINAL wall time of the distance to the earliest deadline (pownap_wait's ceiling).
 *   BREAK (first version): the nap ends at the timer deadline, the guest spins to the tick.
 *   STEP (fixed): the nap takes timer deadlines inside itself and sleeps on to the tick.
 * Both reach the same work per tick (the counter defines the tick); what differs is how much
 * of it is spin and how much WALL time the host sleeps per tick.  BREAK sleeps ~1 ms per
 * 16.6 ms of guest time, so guest time runs ~16x wall on this model: the boot ran 23x (more
 * timers than one).  Returns wall ns slept; spin units via *spin. */
static uint64_t model_idle(bool step, int ticks_wanted, uint64_t *spin, uint64_t *fires)
{
	g_work = 0;
	EventSchedulerYield(false);
	EventScheduler sched;
	sched.set_clock_source([]() { return seam_ns(); });
	uint64_t nfire = 0;
	sched.schedule_at(1000000, 1000000, [&]() { nfire++; }, true);
	ns_virt_tick_rt *s = ns_virt_tick_state();
	*s = ns_virt_tick_rt();
	s->units = UPT;
	s->armed = 1;
	s->tick_deadline = ns_virt_tick_next_deadline(0, UPT);
	s->timer_armed = 1;
	auto recompute = [&](bool fired) {
		uint64_t next = 0, now = 0;
		const bool any = sched.next_deadline(&next, &now);
		const uint64_t dl = ns_virt_events_timer_work_deadline(s->work, now, any ? 1 : 0, next,
		                                                       s->units);
		s->timer_deadline = ns_virt_events_rearm_floor(s->work, dl, fired ? 1 : 0, s->units);
		ns_virt_tick_rearm(s);
	};
	auto take_timer = [&]() {
		s->timer_deadline = UINT64_MAX;
		ns_virt_tick_rearm(s);
		const uint64_t before = nfire;
		sched.run_due_events(nullptr);
		recompute(nfire != before);
	};
	/* One poll: returns true when a tick (the only interrupt) was delivered. */
	auto poll = [&]() -> bool {
		if (s->work >= s->timer_deadline) take_timer();
		if (s->work >= s->tick_deadline) {
			s->consumed++;
			s->tick_deadline = ns_virt_tick_next_deadline(s->consumed, s->units);
			ns_virt_tick_rearm(s);
			return true;
		}
		return false;
	};
	recompute(true);
	uint64_t wall = 0, spun = 0;
	while ((int)s->consumed < ticks_wanted) {
		/* the nap */
		wall += ns_virt_tick_units_to_nominal_ns(s->deadline - s->work, UPT);
		while (step && s->timer_deadline == s->deadline && s->timer_deadline < s->tick_deadline) {
			g_work = s->work = s->timer_deadline;   /* in-nap warp */
			take_timer();
			wall += ns_virt_tick_units_to_nominal_ns(s->deadline - s->work, UPT);
		}
		g_work = s->work = s->deadline;             /* ns_virt_tick_cpu_nap_warp */
		bool irq = poll();
		while (!irq) {                              /* the `b .` loop */
			s->work++; g_work = s->work; spun++;
			if (s->work >= s->deadline) irq = poll();
		}
	}
	*spin = spun;
	*fires = nfire;
	*s = ns_virt_tick_rt();
	return wall;
}

static void test_idle_nap_steps_timers(void)
{
	uint64_t spin_b = 0, spin_s = 0, fires_b = 0, fires_s = 0;
	const uint64_t wall_b = model_idle(false, 60, &spin_b, &fires_b);
	const uint64_t wall_s = model_idle(true, 60, &spin_s, &fires_s);
	/* Same guest time (60 ticks), same timer fires per guest second in both. */
	CHECK(fires_b == fires_s);
	CHECK(fires_s >= 990 && fires_s <= 1000);
	/* BREAK: the guest spins almost the whole tick; STEP: never. */
	CHECK(spin_s == 0);
	CHECK(spin_b > 50ull * UPT);
	/* STEP sleeps a tick's nominal wall time per tick (~16.6 ms); BREAK ~1 ms. */
	CHECK(wall_s >= 60ull * 16000000ull);
	CHECK(wall_s >= 15 * wall_b);
	printf("test_ns_virt_events: idle model 60 ticks: BREAK slept %.1f ms, spun %llu units; "
	       "STEP slept %.1f ms, spun %llu (ratio %.1fx)\n", wall_b / 1e6,
	       (unsigned long long)spin_b, wall_s / 1e6, (unsigned long long)spin_s,
	       (double)wall_s / (double)(wall_b ? wall_b : 1));
}

int main(void)
{
	test_parse_mode();
	test_fifo_single_thread();
	test_wraparound();
	test_overflow_never_loses_an_effect();
	test_mpsc_stress();
	test_units_conversion_never_early();
	test_timer_work_deadline();
	test_rearm_budget();
	test_next_deadline_peek();
	test_cpu_servicing_is_deterministic();
	test_cpu_servicing_honours_yield();
	test_stable_read_race();
	test_rearm_floor();
	test_idle_nap_steps_timers();
	if (failures) {
		fprintf(stderr, "test_ns_virt_events: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_virt_events: all passed\n");
	return 0;
}
