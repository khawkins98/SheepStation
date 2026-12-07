/*
 *  ns_virt_events.h -- NS_VIRT_EVENTS=cpu: host threads enqueue guest-visible writes, the
 *                      CPU thread applies them and services the EventScheduler
 *                      (#1999 + #2000, epic #1997)
 *
 *  WHY (technical): host threads write guest state directly.  SetInterruptFlag writes the
 *  0x3f00+vector byte, re-stages the IRP cells and raises a PIC input from whichever thread
 *  called it (tick, audio, ether, serial, redraw/ADB, Time Manager); tick_func does an
 *  unsynchronised read-modify-write of Ticks at 0x16a and writes Time at 0x20c; and every
 *  EventScheduler device timer (VBL, USB, ATI vblank, Cuda SR, VIA T1/T2, the DEC one-shot)
 *  runs on the pump thread against pthread_cond_timedwait.  So WHICH guest instruction
 *  boundary sees each write is chosen by the host scheduler, and the 0x16a RMW can lose a
 *  concurrent guest write.  Armed, those producers push a (kind, payload) record into one
 *  lock-free ring and raise SPCFLAG_CPU_VIRT_EVENTS; check_spcflags drains the ring on the
 *  CPU thread, and the CPU thread (not the pump) calls run_due_events.  This is QEMU's
 *  BQL + cpu_exit shape and Dolphin's CoreTiming MoveEvents: other threads only queue and
 *  kick; one thread mutates guest state, at a poll.
 *  WHY (plain): a guest write should land between two guest instructions chosen by the
 *  CPU, never in the middle of whatever the guest happens to be doing on another core.
 *
 *  THE NAME.  NS_VIRT_EVENTS belongs to the NS_VIRT_* family of #1938/#1997 switches.  The
 *  value `cpu` names the thread that owns application -- "events are applied by the CPU
 *  thread" -- which is the epic's outcome ("CPU-thread ownership").  It is NOT `icount`
 *  because this switch by itself makes nothing work-paced: the ring is drained at the first
 *  poll after a host thread pushed, and that poll is still chosen by host timing.  (Do not
 *  read it as NS_GUEST_CLOCK=cpu, which means CPU-time pacing; the two are separate switches
 *  with separate parsers.)
 *
 *  THE TIMER HALF (#2000).  Armed, the pump thread never calls run_due_events:
 *    - With NS_VIRT_TICK=icount also armed, the next due scheduler deadline is converted to a
 *      work-counter deadline (nominal rate: units_per_tick x 60.15 units per guest second,
 *      rounded UP) and folded into ns_virt_tick_rt.deadline, so the run budget is
 *      min(tick, DEC, next timer) exactly as QEMU's qemu_clock_deadline_ns_all bounds a TB
 *      run.  The unit that crosses it raises SPCFLAG_CPU_VIRT_TICK and the CPU calls
 *      run_due_events with now = VirtClockNowNS read on the CPU thread.  A nap warps to that
 *      deadline.  The pump only sleeps to the next deadline and calls idle_resume(): it wakes
 *      a 68k idle wait, and changes no guest state.
 *      IDLE (the #1999 follow-up): a POW nap takes every deadline of that budget INSIDE the
 *      nap (warp, the same poll check_spcflags would run, continue) until a source is pending
 *      or the 25 ms cap; queued ring records are drained inside the nap too, and the pump's
 *      "a timer is due by the seam" request is honoured only there.  WHY: an armed nap that
 *      ended with nothing pending left the guest in its `b .` loop until a host-timed device
 *      interrupt, and every iteration was a work unit, so guest time ran ~23x (then 6.7x)
 *      the icount-only control after [READY].  Measured after the change (ROM 9.0.1 x VM off
 *      x q314, n=1, loaded host): work to [READY] 0.97x the control, whole run 0.74x, every
 *      nap woke on a pending source.
 *    - Without NS_VIRT_TICK, there is no work counter, so the pump still decides WHEN (host
 *      time): at a due deadline it raises SPCFLAG_CPU_VIRT_EVENTS, and the CPU thread fires the
 *      callbacks.  Callbacks then run on the CPU thread, in order with the ring, but at a
 *      host-chosen poll.
 *
 *  WHAT THIS DOES NOT MAKE DETERMINISTIC OR CPU-OWNED (stated so nobody widens a claim):
 *    - WHEN a host event is applied: the first poll after the push.  Input, audio, ether and
 *      serial arrive on host time; only their application point moves to the CPU thread.
 *    - Input STAMPING (SDL/VNC event times, ADB key/mouse buffers filled on the redraw
 *      thread), the audio DRAIN (the SDL stream callback and its semaphores), display
 *      presentation, the tick thread's ADB autopoll / bridge sync, disk-repair service and
 *      the DEC / deferred-EE backstop KICKS (kicks request a poll; they write no guest state).
 *    - Host threads that still write guest MEMORY directly: serial input_func/output_func
 *      (read() into the guest buffer, ioActCount/serdtResult), and any bus-master DMA.  Only
 *      their SetInterruptFlag goes through the ring.
 *    - Host-thread READS that decide an enqueue (tick_func's XLM_IRQ_NEST gate and the
 *      ticks_guest_owner test are sampled on the tick thread; the latter is re-checked on
 *      apply).
 *    - The scheduler's `now` is VirtClockNowNS.  It is a function of the work counter only
 *      when the seam itself is (NS_GUEST_CLOCK=work in its nominal composition); on the host
 *      seam the CPU fires a timer when host time says it is due, at a work-chosen poll.
 *    - The EventScheduler yield (fire_while_yielded) is PRESERVED: which timers are eligible
 *      is unchanged, only the thread and the poll that fire them.
 *    - Coalesced overflow (below) loses relative order, never an effect.
 *
 *  OVERFLOW.  The ring holds NS_VE_RING_CAP records.  A producer that finds it full does not
 *  drop: it folds the event into a per-kind coalescing accumulator (OR of interrupt flags, sum
 *  of Ticks deltas, latest Time value, count of PIC edges), counts it, and prints one warning
 *  line the first time.  The CPU drains the accumulators after the ring.  Order within the
 *  coalesced set is lost and is reported as `overflowed=` in the exit receipt.
 *
 *  This header is the ring, the parse contract and the timer-deadline arithmetic; the env
 *  read, the apply functions and the receipts live in Unix/main_unix.cpp.
 *  machine/test_ns_virt_events.cpp tests it.
 */
#ifndef NS_VIRT_EVENTS_H
#define NS_VIRT_EVENTS_H

#include <stdint.h>
#include <string.h>

enum ns_virt_events_parse_result {
	NS_VIRT_EVENTS_UNSET   = 0,   /* absent/empty/"off"/"0": host threads write, pump fires */
	NS_VIRT_EVENTS_ARMED   = 1,
	NS_VIRT_EVENTS_INVALID = 2    /* anything else: the caller refuses rather than guess */
};

/* Only "cpu" arms.  "off"/"0" are accepted spellings of unset so a wrapper can pass an
 * explicit off; anything else is INVALID (a typo must not silently run the host path while
 * the caller believes the CPU owns the writes). */
static inline enum ns_virt_events_parse_result ns_virt_events_parse_mode(const char *s)
{
	if (!s || !*s)
		return NS_VIRT_EVENTS_UNSET;
	if (strcmp(s, "cpu") == 0)
		return NS_VIRT_EVENTS_ARMED;
	if (strcmp(s, "off") == 0 || strcmp(s, "0") == 0)
		return NS_VIRT_EVENTS_UNSET;
	return NS_VIRT_EVENTS_INVALID;
}

/* Record kinds.  Part of the NS_DETLOG VEVENT record's aux byte; append, never renumber. */
enum ns_virt_events_kind {
	NS_VE_NONE      = 0,
	NS_VE_INTFLAG   = 1,   /* payload = InterruptFlags bits; apply = SetInterruptFlag's body
	                          (flag OR, 0x3f00 vector byte, IRP cells, host PIC edge, kick) */
	NS_VE_TICKS_16A = 2,   /* payload = delta added to Ticks at 0x16a (g_time_scale)        */
	NS_VE_TIME_20C  = 3,   /* payload = Mac seconds written to Time at 0x20c                 */
	NS_VE_SYNTH_PIC = 4,   /* the tick's synthetic PIC source-0x19 edge (poke #14)           */
	NS_VE_PIC_VWIN  = 5,   /* the tick's PIC virtual-window replay (#137/#138)               */
	NS_VE_KIND_N    = 6
};

/* Timer deadline arithmetic (#2000).  One nominal guest second is units_per_tick x 60.15
 * work units (ns_virt_tick.h NOMINAL RATE); these are the exact inverse of
 * ns_virt_tick_units_to_nominal_ns, rounded UP so a timer is never taken before a read of
 * the same nominal clock could see it due (QEMU's deadline rule). */
#define NS_VE_HZ_MILLI 60150ull   /* == NS_VIRT_TICK_NOMINAL_HZ_MILLI; asserted in the test */

static inline uint64_t ns_virt_events_ns_to_units_ceil(uint64_t ns, uint64_t units_per_tick)
{
	if (!units_per_tick)
		return UINT64_MAX;
	const unsigned __int128 num = (unsigned __int128)ns * units_per_tick * NS_VE_HZ_MILLI;
	const unsigned __int128 den = (unsigned __int128)1000000000ull * 1000ull;
	const unsigned __int128 u = (num + den - 1) / den;
	return u > (unsigned __int128)UINT64_MAX ? UINT64_MAX : (uint64_t)u;
}

/* The work value at which the CPU should next call run_due_events, given the counter now,
 * the scheduler's `now` (guest ns) and its next eligible deadline.  Always strictly ahead
 * of `work` (at least one unit), because the caller has just serviced the heap at `work`:
 * a deadline that is already due (a callback added an immediate timer) is taken by the next
 * unit's compare, never re-entered at this same poll.  `has_next` false => UINT64_MAX. */
static inline uint64_t ns_virt_events_timer_work_deadline(uint64_t work, uint64_t now_ns,
                                                          int has_next, uint64_t next_ns,
                                                          uint64_t units_per_tick)
{
	if (!has_next)
		return UINT64_MAX;
	uint64_t units = next_ns > now_ns
	               ? ns_virt_events_ns_to_units_ceil(next_ns - now_ns, units_per_tick) : 1;
	if (units == 0)
		units = 1;
	return work > UINT64_MAX - units ? UINT64_MAX : work + units;
}

/* Re-arm floor (#2000 follow-up).  When the counter reached a timer's work deadline but the
 * scheduler's `now` (VirtClockNowNS) had not reached the timer yet -- the seam runs slower
 * than the nominal work rate, e.g. host time while the JIT retires ~50x nominal -- the plain
 * recompute gives a smaller and smaller distance and the CPU re-polls in a Zeno sequence
 * (measured: 34.4M services for 168k fires in one 150 s boot).  So when a service fired
 * nothing, the next deadline is at least `units_per_tick / NS_VE_REARM_FLOOR_DIV` ahead
 * (1,000 units = ~166 us nominal at the default).  Cost, stated: on a seam that lags, a timer
 * can fire up to that much WORK late; on a seam that matches the nominal rate (NS_GUEST_CLOCK
 * =work nominal) the deadline is exact, so a service always fires and the floor never
 * applies.  Never applied after a service that fired something. */
#define NS_VE_REARM_FLOOR_DIV 100ull

static inline uint64_t ns_virt_events_rearm_floor(uint64_t work, uint64_t deadline,
                                                  int fired_any, uint64_t units_per_tick)
{
	if (fired_any || deadline == UINT64_MAX)
		return deadline;
	uint64_t floor_units = units_per_tick / NS_VE_REARM_FLOOR_DIV;
	if (floor_units == 0)
		floor_units = 1;
	const uint64_t min_dl = work > UINT64_MAX - floor_units ? UINT64_MAX : work + floor_units;
	return deadline < min_dl ? min_dl : deadline;
}

/* Host ns to sleep for a guest-ns distance under NS_TIME_SCALE (guest ns per host ns),
 * rounded up, capped: the same conversion run_due_events applies to its returned slice. */
static inline uint64_t ns_virt_events_host_slice(uint64_t guest_ns, uint32_t time_scale,
                                                 uint64_t cap_ns)
{
	uint64_t s = guest_ns;
	if (time_scale > 1)
		s = s / time_scale + (s % time_scale != 0);
	if (s == 0 || s > cap_ns)
		s = cap_ns;
	return s;
}

#ifdef __cplusplus
#include <atomic>

#define NS_VE_RING_CAP 1024u      /* power of two */

/* One ring slot.  `seq` is Vyukov's per-slot sequence: pos when free for the producer that
 * claims position pos, pos+1 once published, pos+CAP once the consumer has taken it. */
struct ns_ve_slot {
	std::atomic<uint64_t> seq;
	uint8_t  kind;
	uint64_t payload;
};

/* Bounded MPSC queue (multiple host producers, the CPU thread the only consumer).  Lock-free
 * for producers: a CAS on `head` claims a slot, a release store on the slot's seq publishes
 * it.  NOT wait-free: a producer preempted between claim and publish holds back the consumer
 * at that slot (later slots wait); the consumer then reports "empty" and the producer's own
 * kick, issued after its publish, brings the consumer back.  So the kick MUST follow the push
 * and the consumer MUST clear its flag BEFORE draining (a push during the drain re-raises
 * it). */
struct ns_ve_ring {
	ns_ve_slot            slot[NS_VE_RING_CAP];
	std::atomic<uint64_t> head;      /* next position a producer will claim */
	uint64_t              tail;      /* next position the consumer will take (consumer-owned) */
	/* Overflow accumulators: written by producers that found the ring full, taken by the
	 * consumer after the ring.  Never lossy; order within them is lost. */
	std::atomic<uint32_t> ovf_intflags;
	std::atomic<uint32_t> ovf_intflag_zero;   /* SetInterruptFlag(0): edge re-check only */
	std::atomic<uint64_t> ovf_ticks;
	std::atomic<uint64_t> ovf_time;           /* value | 1<<63 when set */
	std::atomic<uint32_t> ovf_synth_pic;
	std::atomic<uint32_t> ovf_pic_vwin;
	/* Receipts (relaxed; exact once producers have stopped). */
	std::atomic<uint64_t> pushed[NS_VE_KIND_N];
	std::atomic<uint64_t> overflowed[NS_VE_KIND_N];
	std::atomic<int>      overflow_warned;
	uint64_t              applied[NS_VE_KIND_N];   /* consumer-owned */
	uint64_t              coalesced_applied;       /* consumer-owned */

	void init()
	{
		for (uint32_t i = 0; i < NS_VE_RING_CAP; i++) {
			slot[i].seq.store(i, std::memory_order_relaxed);
			slot[i].kind = NS_VE_NONE;
			slot[i].payload = 0;
		}
		head.store(0, std::memory_order_relaxed);
		tail = 0;
		ovf_intflags.store(0, std::memory_order_relaxed);
		ovf_intflag_zero.store(0, std::memory_order_relaxed);
		ovf_ticks.store(0, std::memory_order_relaxed);
		ovf_time.store(0, std::memory_order_relaxed);
		ovf_synth_pic.store(0, std::memory_order_relaxed);
		ovf_pic_vwin.store(0, std::memory_order_relaxed);
		for (int k = 0; k < NS_VE_KIND_N; k++) {
			pushed[k].store(0, std::memory_order_relaxed);
			overflowed[k].store(0, std::memory_order_relaxed);
			applied[k] = 0;
		}
		overflow_warned.store(0, std::memory_order_relaxed);
		coalesced_applied = 0;
		std::atomic_thread_fence(std::memory_order_release);
	}

	/* Producer side, any thread.  Returns true when the record went into the ring, false
	 * when the ring was full and the event was folded into the overflow accumulators
	 * instead (still delivered, counted in overflowed[]).  Never drops. */
	bool push(uint8_t kind, uint64_t payload)
	{
		if (kind >= NS_VE_KIND_N)
			kind = NS_VE_NONE;
		uint64_t pos = head.load(std::memory_order_relaxed);
		for (;;) {
			ns_ve_slot &s = slot[pos & (NS_VE_RING_CAP - 1)];
			const uint64_t seq = s.seq.load(std::memory_order_acquire);
			const int64_t diff = (int64_t)(seq - pos);
			if (diff == 0) {
				if (head.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed,
				                               std::memory_order_relaxed)) {
					s.kind = kind;
					s.payload = payload;
					s.seq.store(pos + 1, std::memory_order_release);
					pushed[kind].fetch_add(1, std::memory_order_relaxed);
					return true;
				}
				/* CAS failure reloaded pos; retry */
			} else if (diff < 0) {
				fold_overflow(kind, payload);
				return false;
			} else {
				pos = head.load(std::memory_order_relaxed);
			}
		}
	}

	void fold_overflow(uint8_t kind, uint64_t payload)
	{
		switch (kind) {
		case NS_VE_INTFLAG:
			if ((uint32_t)payload)
				ovf_intflags.fetch_or((uint32_t)payload, std::memory_order_release);
			else
				ovf_intflag_zero.fetch_add(1, std::memory_order_release);
			break;
		case NS_VE_TICKS_16A: ovf_ticks.fetch_add(payload, std::memory_order_release); break;
		case NS_VE_TIME_20C:
			ovf_time.store((payload & 0xffffffffull) | (1ull << 63), std::memory_order_release);
			break;
		case NS_VE_SYNTH_PIC: ovf_synth_pic.fetch_add(1, std::memory_order_release); break;
		case NS_VE_PIC_VWIN:  ovf_pic_vwin.fetch_add(1, std::memory_order_release); break;
		default: break;
		}
		overflowed[kind].fetch_add(1, std::memory_order_relaxed);
	}

	/* Consumer side, the CPU thread only.  Takes the oldest published record.  False when
	 * the next slot is empty or claimed-but-unpublished. */
	bool pop(uint8_t *kind, uint64_t *payload)
	{
		ns_ve_slot &s = slot[tail & (NS_VE_RING_CAP - 1)];
		const uint64_t seq = s.seq.load(std::memory_order_acquire);
		if (seq != tail + 1)
			return false;
		*kind = s.kind;
		*payload = s.payload;
		s.seq.store(tail + NS_VE_RING_CAP, std::memory_order_release);
		tail++;
		return true;
	}

	/* True when a producer has claimed a slot the consumer has not taken, or an overflow
	 * accumulator is non-empty.  Any thread; approximate (used to end a nap early). */
	bool maybe_nonempty() const
	{
		return head.load(std::memory_order_acquire) != tail ||
		       ovf_intflags.load(std::memory_order_relaxed) ||
		       ovf_intflag_zero.load(std::memory_order_relaxed) ||
		       ovf_ticks.load(std::memory_order_relaxed) ||
		       ovf_time.load(std::memory_order_relaxed) ||
		       ovf_synth_pic.load(std::memory_order_relaxed) ||
		       ovf_pic_vwin.load(std::memory_order_relaxed);
	}

	/* Consumer side: drain every published record through `apply(kind, payload, coalesced)`,
	 * then the overflow accumulators (coalesced=true).  Returns records applied. */
	template <class F>
	uint64_t drain(F &&apply)
	{
		uint64_t n = 0;
		uint8_t k;
		uint64_t p;
		while (pop(&k, &p)) {
			if (k < NS_VE_KIND_N)
				applied[k]++;
			apply(k, p, false);
			n++;
		}
		/* Accumulators after the ring: every record they hold was pushed while the ring
		 * was full, i.e. after the records just drained were claimed. */
		const uint32_t fl = ovf_intflags.exchange(0, std::memory_order_acquire);
		if (fl) { applied[NS_VE_INTFLAG]++; coalesced_applied++; apply(NS_VE_INTFLAG, fl, true); n++; }
		const uint32_t z = ovf_intflag_zero.exchange(0, std::memory_order_acquire);
		if (z) { applied[NS_VE_INTFLAG]++; coalesced_applied++; apply(NS_VE_INTFLAG, 0, true); n++; }
		const uint64_t t = ovf_ticks.exchange(0, std::memory_order_acquire);
		if (t) { applied[NS_VE_TICKS_16A]++; coalesced_applied++; apply(NS_VE_TICKS_16A, t, true); n++; }
		const uint64_t tm = ovf_time.exchange(0, std::memory_order_acquire);
		if (tm) {
			applied[NS_VE_TIME_20C]++; coalesced_applied++;
			apply(NS_VE_TIME_20C, tm & 0xffffffffull, true); n++;
		}
		/* PIC edges: one application per coalesced batch.  An edge-sensitive source cannot
		 * tell two back-to-back edges from one, so N folded edges are delivered as one. */
		if (ovf_synth_pic.exchange(0, std::memory_order_acquire)) {
			applied[NS_VE_SYNTH_PIC]++; coalesced_applied++; apply(NS_VE_SYNTH_PIC, 0, true); n++;
		}
		if (ovf_pic_vwin.exchange(0, std::memory_order_acquire)) {
			applied[NS_VE_PIC_VWIN]++; coalesced_applied++; apply(NS_VE_PIC_VWIN, 0, true); n++;
		}
		return n;
	}

	uint64_t total_overflowed() const
	{
		uint64_t t = 0;
		for (int k = 0; k < NS_VE_KIND_N; k++)
			t += overflowed[k].load(std::memory_order_relaxed);
		return t;
	}
};

/* Runtime state.  `armed` is written once on the main (= CPU) thread before any other thread
 * that could push exists, and before the first JIT compile (the entry poll's TBNZ #9 is
 * emitted only when armed).  A function-local static in an `inline` (external-linkage)
 * function gives one instance across translation units -- the ns_virt_tick_state lesson: a
 * `static inline` accessor gave each TU its own, never-armed copy. */
struct ns_virt_events_rt {
	int        armed;
	std::atomic<uint32_t> kick;       /* set by every request; ends a POW nap early */
	std::atomic<uint32_t> timers_dirty;  /* scheduler queue changed: recompute the deadline */
	std::atomic<uint32_t> timer_service; /* the pump saw a due deadline (host-kicked mode) */
	uint64_t   polls;                 /* CPU polls that found the flag (consumer-owned) */
	uint64_t   timer_services;        /* run_due_events calls on the CPU thread */
	uint64_t   timer_fires;           /* callbacks fired on the CPU thread */
	uint64_t   timer_recomputes;      /* work-deadline recomputes (icount mode) */
	uint64_t   timer_empty_services;  /* services that fired nothing (seam lagged the work) */
	uint64_t   timer_floored;         /* recomputes raised to the re-arm floor */
	uint64_t   nap_timer_steps;       /* deadlines (any kind) taken inside a POW nap */
	uint64_t   nap_tick_steps;        /* ...of which delivered at least one 60 Hz tick */
	uint64_t   nap_seam_services;     /* icount: in-nap services on the pump's seam request */
	ns_ve_ring ring;
};

inline ns_virt_events_rt *ns_virt_events_state(void)
{
	static ns_virt_events_rt s;
	return &s;
}

static inline bool ns_virt_events_armed(void)
{
	return __builtin_expect(ns_virt_events_state()->armed != 0, 0);
}
#endif /* __cplusplus */

#ifdef __cplusplus
extern "C" {
#endif
/* Defined in Unix/main_unix.cpp.  check_spcflags on SPCFLAG_CPU_VIRT_EVENTS (CPU thread):
 * drain the ring, then (host-kicked mode) service the scheduler.  pc/gpr feed NS_DETLOG. */
void ns_virt_events_cpu_poll(uint32_t pc, const uint32_t *gpr);
/* Defined in Unix/main_unix.cpp.  ns_virt_tick_cpu_poll when the work counter crossed the
 * timer deadline (NS_VIRT_TICK=icount mode): service the scheduler on the CPU thread. */
void ns_virt_events_cpu_timer_deadline(uint32_t pc, const uint32_t *gpr);
/* Defined in Unix/main_unix.cpp.  pownap_wait (CPU thread), when the nap's host ceiling ran
 * out (icount mode): warp to the combined deadline, take it (timer, DEC, tick) exactly as the
 * next poll would, and return the nominal ns to the next deadline so the nap can continue;
 * 0 when not armed. */
uint64_t ns_virt_events_nap_timer_step(uint32_t pc, const uint32_t *gpr);
/* Defined in Unix/main_unix.cpp.  pownap_wait's in-nap poll: the ring drain, and in icount
 * mode the pump's seam-due timer request (a running CPU does not honour that request). */
void ns_virt_events_nap_poll(uint32_t pc, const uint32_t *gpr);
/* Defined in kpx_cpu/sheepshaver_glue.cpp.  Raise SPCFLAG_CPU_VIRT_EVENTS (any thread).  A
 * no-op before the CPU object exists; queued records then wait for the next request, and
 * main_unix.cpp re-raises once at CPU start if the ring is non-empty. */
void ns_request_cpu_virt_events(void);
#ifdef __cplusplus
}
#endif

#endif /* NS_VIRT_EVENTS_H */
