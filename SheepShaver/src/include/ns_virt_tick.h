/*
 *  ns_virt_tick.h -- NS_VIRT_TICK=icount: the 60 Hz tick at retired-work deadlines
 *                    on the CPU thread (#1950, #1938 Stage B, first increment)
 *
 *  WHY (technical): the host tick thread (tick_func in Unix/main_unix.cpp) raises the 60 Hz
 *  interrupt, bumps Ticks at 0x16a, writes Time at 0x20c and (through SetInterruptFlag) the
 *  0x3f00 vector byte at host-clock instants, so the guest instruction boundary at which a
 *  tick lands is chosen by the host scheduler.  The first #1938 determinism diff (ROM 9.0.1 x
 *  VM off x q314 COW clone, loaded host, exploratory) split two pinned runs at an interrupt
 *  poll where the tick thread had delivered 24 vs 19 ticks by the same guest point.  With
 *  NS_VIRT_TICK=icount the tick thread stops doing those four things and the CPU thread does
 *  them instead, when a deterministic work counter crosses the next deadline.
 *  WHY (plain): a tick should arrive after the same amount of guest work in every run, not
 *  after the same number of host milliseconds, or two identical boots take different paths.
 *
 *  THE UNIT.  "Nominal 60 Hz" under this switch is 60.15 ticks per NOMINAL GUEST SECOND of
 *  work, where one nominal guest second is NS_VIRT_TICK_NOMINAL_UNITS_PER_SEC work units.
 *  It is not wall time: a fast host sees more ticks per wall second, a slow or stopped host
 *  fewer.  One work unit is, per lane:
 *    lane 0 legacy JIT     one compiled-block BODY ENTRY (after the entry spcflags poll
 *                          admitted it), counted by generated code, so chained entries
 *                          count too.  NOT a dispatcher return: those depend on when host
 *                          threads set spcflags and on chain-site saturation.
 *    lane 1 cached interp  one decode-cache block dispatch in the skip_jit loop (the site
 *                          that also bumps rgn_interp_blocks[]).
 *    lane 2 ijit           one do_instruction_jit loop iteration.  VM-on only; counted so an
 *                          armed VM-on run does not starve, NOT validated in this increment.
 *    lane 3 do_interpret   one instruction (the site that bumps LANE_INTERP_INSN).
 *    warp                  units added by an idle nap (see below).
 *  Units of different lanes are not equal amounts of guest work.  The sum is still a
 *  deterministic function of the executed guest path, which is all a deadline needs.
 *
 *  NOMINAL RATE (a choice, stated so it is not mistaken for a measurement):
 *  NS_VIRT_TICK_NOMINAL_UNITS_PER_SEC = 6,015,000, so the default is exactly 100,000 units
 *  per tick at 60.15 Hz.  It was picked near the #1938 C1 run's overall 4.85M legacy
 *  dispatches per wall second ([RATE-HEALTH], loaded host), which is a different unit
 *  (dispatcher returns, not body entries).  NS_VIRT_TICK_UNITS overrides units per tick.
 *
 *  IDLE.  A guest that naps (execute_mtmsr MSR[POW] -> pownap_wait) retires no work, so it
 *  would never reach a deadline.  When armed, every nap WARPS the counter to the next
 *  deadline, unconditionally, so the tick fires at the first poll after the nap.  The host
 *  sleep inside the nap stays, as a real-time CEILING only: it never changes the counter, so
 *  it cannot move where the tick lands.  The MMIO idle usleep in region_read is untouched:
 *  a guest polling a device register keeps retiring work, so its counter still advances.
 *
 *  WHAT THIS DOES NOT MAKE DETERMINISTIC (all still host-paced in this increment):
 *    - TB and DEC (VirtClock), the DEC one-shot and its expiry kick -- UNLESS the sibling
 *      NS_VIRT_TB=icount is also armed (increment 2, below), which moves exactly those;
 *    - tick_func's other duties: the ADB autopoll and bridge sync, the PIC vwin replay,
 *      disk-repair service, the DEC/deferred-EE backstop kicks, health/rate receipts;
 *    - the pump-thread device timers (VBL, USB, ATI vblank, Cuda SR) -- UNLESS NS_VIRT_EVENTS=cpu
 *      (#2000) is also armed, which fires them on the CPU thread at a work deadline folded
 *      into `deadline` (timer_deadline, below);
 *    - the HLE Time Manager, audio, input, display, and every other SetInterruptFlag caller;
 *    - the VALUE written to 0x20c (CudaCurrentMacTime / TimerDateTime is host-clock time),
 *      only the instruction boundary at which it is written;
 *    - legacy-JIT block extents are assumed to be a function of the guest code bytes and
 *      the PC (no hotness threshold exists in this dispatcher); a code-cache flush recompiles
 *      the same extents.  SUSPECTED, not measured.
 *
 *  This header is pure arithmetic and parsing plus the one runtime-state accessor; the env
 *  read and boot-log lines live in main_unix.cpp.  machine/test_ns_virt_tick.cpp tests it.
 */
#ifndef NS_VIRT_TICK_H
#define NS_VIRT_TICK_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define NS_VIRT_TICK_NOMINAL_HZ_MILLI        60150ull     /* 60.15 Hz, tick_func's 16625 us period */
#define NS_VIRT_TICK_NOMINAL_UNITS_PER_SEC   6015000ull   /* see NOMINAL RATE above */
#define NS_VIRT_TICK_UNITS_MAX               1000000000000ull

enum ns_virt_tick_lane {
	NS_VIRT_TICK_LANE_JIT    = 0,
	NS_VIRT_TICK_LANE_CACHED = 1,
	NS_VIRT_TICK_LANE_IJIT   = 2,
	NS_VIRT_TICK_LANE_INTERP = 3,
	NS_VIRT_TICK_LANE_N      = 4
};

enum ns_virt_tick_parse_result {
	NS_VIRT_TICK_UNSET   = 0,   /* absent or empty: host tick thread, unchanged */
	NS_VIRT_TICK_ARMED   = 1,
	NS_VIRT_TICK_INVALID = 2    /* present but not a recognised value: the caller refuses */
};

/* NS_VIRT_TICK: only "icount" arms.  "off" and "0" are accepted spellings of unset so a
 * wrapper can pass an explicit off; anything else is INVALID rather than silently off,
 * because a typo would otherwise run the host tick while the caller believes it did not. */
static inline enum ns_virt_tick_parse_result ns_virt_tick_parse_mode(const char *s)
{
	if (!s || !*s)
		return NS_VIRT_TICK_UNSET;
	if (strcmp(s, "icount") == 0)
		return NS_VIRT_TICK_ARMED;
	if (strcmp(s, "off") == 0 || strcmp(s, "0") == 0)
		return NS_VIRT_TICK_UNSET;
	return NS_VIRT_TICK_INVALID;
}

/* Units per tick, rounded UP (QEMU's rule for deadlines: never fire early). */
static inline uint64_t ns_virt_tick_units_per_tick(uint64_t units_per_sec, uint64_t hz_milli)
{
	if (!hz_milli)
		return 0;
	return (units_per_sec * 1000ull + hz_milli - 1ull) / hz_milli;
}

static inline uint64_t ns_virt_tick_default_units(void)
{
	return ns_virt_tick_units_per_tick(NS_VIRT_TICK_NOMINAL_UNITS_PER_SEC,
	                                   NS_VIRT_TICK_NOMINAL_HZ_MILLI);
}

/* NS_VIRT_TICK_UNITS: decimal units per tick in [1, NS_VIRT_TICK_UNITS_MAX].  Unset/empty
 * keeps the default; anything malformed is INVALID. */
static inline enum ns_virt_tick_parse_result ns_virt_tick_parse_units(const char *s, uint64_t *out)
{
	if (!s || !*s)
		return NS_VIRT_TICK_UNSET;
	if (!(s[0] >= '0' && s[0] <= '9'))
		return NS_VIRT_TICK_INVALID;
	char *end = NULL;
	errno = 0;
	const unsigned long long v = strtoull(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v == 0 || v > NS_VIRT_TICK_UNITS_MAX)
		return NS_VIRT_TICK_INVALID;
	if (out)
		*out = (uint64_t)v;
	return NS_VIRT_TICK_ARMED;
}

/* The deadline of the next tick once `consumed` deadlines have been taken: tick n (1-based)
 * is due when work >= n * units.  Saturates instead of wrapping. */
static inline uint64_t ns_virt_tick_next_deadline(uint64_t consumed, uint64_t units)
{
	if (units && consumed + 1ull > UINT64_MAX / units)
		return UINT64_MAX;
	return (consumed + 1ull) * units;
}

/* Whole ticks elapsed by `work` (a read rounds DOWN). */
static inline uint64_t ns_virt_tick_elapsed(uint64_t work, uint64_t units)
{
	return units ? work / units : 0;
}

/* Idle warp: the counter value a nap moves to.  Never moves backwards. */
static inline uint64_t ns_virt_tick_warp_target(uint64_t work, uint64_t deadline)
{
	return work < deadline ? deadline : work;
}

/* ---- #1950 increment 2: NS_VIRT_TB=icount, TB and DEC on the same work counter ----------
 *
 *  WHY (technical): with only the tick on work time, the #1938 armed-tick matrix (ROM 9.0.1 x
 *  VM off x q314 COW, quiet host, n=1 per arm) split two runs at CPU record 188,697 on a
 *  DEC_READ value in the Trampoline DEC spin at 0x20fed4: TB/DEC were still host ns x
 *  TimebaseSpeed, so the value the guest read, and the iteration at which the spin ended,
 *  were chosen by the host clock.  Armed, TB = muldiv(work, tb_freq, units_per_sec) + offset
 *  (QEMU's derived-never-stored rule, #1938 research), DEC counts down from its write on the
 *  same raw TB, and DEC expiry is a work-counter deadline taken on the CPU thread by the same
 *  spcflag poll as the tick, instead of an EventScheduler one-shot on the pump thread.
 *  WHY (plain): the guest should see the same timer values, and take the same timer interrupt,
 *  after the same amount of its own work in every run.
 *
 *  A SIBLING SWITCH, NOT A NEW MEANING OF NS_VIRT_TICK=icount: the tick-only arm is the scored
 *  control of the #1938 matrix (V1/V2, first divergence 188,697).  Folding TB/DEC into the
 *  same value would make that arm unrunnable on any later binary, so a before/after pair could
 *  not be taken on one build.  NS_VIRT_TB=icount REQUIRES NS_VIRT_TICK=icount (it shares the
 *  counter, the spcflag and the nap warp); alone it is refused, not silently ignored.
 *
 *  NOMINAL RATE (a choice, derived so the tick and the timebase agree): one nominal guest
 *  second is units_per_tick x 60.15 work units (6,015,000 at the default 100,000 units per
 *  tick), and TimebaseSpeed TB ticks elapse per nominal second.  At the default 25 MHz that is
 *  25e6 / 6.015e6 = ~4.156 TB ticks per unit; exactly 60.15 virtual ticks per 25e6 TB ticks.
 *  NS_VIRT_TICK_UNITS rescales both together.
 *
 *  ROUNDING (QEMU's rule): a TB read rounds DOWN (floor), a DEC deadline rounds UP (ceil), so
 *  a DEC can never be seen to expire by the deadline before a read at the same work value
 *  could see it, and the lazy read-side expiry and the deadline agree exactly (tested).
 */

/* NS_VIRT_TB: only "icount" arms; "off"/"0"/empty are unset; anything else is INVALID. */
static inline enum ns_virt_tick_parse_result ns_virt_tb_parse_mode(const char *s)
{
	return ns_virt_tick_parse_mode(s);
}

/* The work->TB ratio as a fraction num/den: TB ticks per unit = num / den, with
 * num = tb_freq_hz * 1000 and den = units_per_tick * NS_VIRT_TICK_NOMINAL_HZ_MILLI.  Returns
 * 0 on a zero input (the caller refuses to arm). */
static inline int ns_virt_tb_rate(uint64_t tb_freq_hz, uint64_t units_per_tick,
                                   uint64_t *num, uint64_t *den)
{
	if (!tb_freq_hz || !units_per_tick || units_per_tick > NS_VIRT_TICK_UNITS_MAX)
		return 0;
	*num = tb_freq_hz * 1000ull;
	*den = units_per_tick * NS_VIRT_TICK_NOMINAL_HZ_MILLI;
	return 1;
}

/* TB ticks elapsed after `work` units: floor(work * num / den) (a read rounds DOWN). */
static inline uint64_t ns_virt_tb_from_work(uint64_t work, uint64_t num, uint64_t den)
{
	return den ? (uint64_t)(((unsigned __int128)work * num) / den) : 0;
}

/* The smallest work value whose TB (per ns_virt_tb_from_work) is >= target_tb:
 * ceil(target_tb * den / num) (a deadline rounds UP).  Saturates at UINT64_MAX. */
static inline uint64_t ns_virt_tb_work_deadline(uint64_t target_tb, uint64_t num, uint64_t den)
{
	if (!num)
		return UINT64_MAX;
	const unsigned __int128 w = ((unsigned __int128)target_tb * den + (num - 1ull)) / num;
	return w > (unsigned __int128)UINT64_MAX ? UINT64_MAX : (uint64_t)w;
}

/* The one deadline the JIT and the lanes compare against: the earlier of the tick and DEC
 * deadlines.  UINT64_MAX means "no DEC deadline armed". */
static inline uint64_t ns_virt_tick_combined_deadline(uint64_t tick_deadline, uint64_t dec_deadline)
{
	return dec_deadline < tick_deadline ? dec_deadline : tick_deadline;
}

/* Nominal nanoseconds for `units` of work, floor (a read rounds DOWN, like the TB).
 * units_per_tick x 60.15 units = 1e9 ns.  Two users: the nap's real-time pacing CEILING (it
 * never feeds the counter), and, under NS_VIRT_CLOCK=icount (#1998), VirtClock's now_ns
 * itself -- so the seam and ns_virt_tb_from_work advance at the one nominal rate from the same
 * origin 0 (tested against each other in test_ns_virt_tick). */
static inline uint64_t ns_virt_tick_units_to_nominal_ns(uint64_t units, uint64_t units_per_tick)
{
	if (!units_per_tick)
		return 0;
	const unsigned __int128 ns = ((unsigned __int128)units * 1000000000ull * 1000ull) /
	                             ((unsigned __int128)units_per_tick * NS_VIRT_TICK_NOMINAL_HZ_MILLI);
	return ns > (unsigned __int128)UINT64_MAX ? UINT64_MAX : (uint64_t)ns;
}

#ifdef __cplusplus
/* Runtime state.  Written only on the CPU thread once armed (the arming write happens before
 * the CPU runs guest code); the JIT reads the addresses of `work`, `lane[0]` and `deadline`
 * at compile time and emits loads/stores against them.  Other threads may read it for
 * reports only, and then approximately.  A function-local static gives one instance across
 * every translation unit (the ns_arena_work::counters idiom). */
struct ns_virt_tick_rt {
	int      armed;
	/* #1981 round 2: nonzero when the lanes COUNT, i.e. NS_VIRT_TICK=icount or
	 * NS_GUEST_CLOCK=work is armed.  Count-only (work without icount) leaves `armed` 0 and
	 * `deadline` at UINT64_MAX, so no lane ever raises SPCFLAG_CPU_VIRT_TICK and nothing
	 * about tick delivery changes; NS_GUEST_CLOCK=work reads sum(lane) at its checkpoints. */
	int      counting;
	uint64_t units;          /* units per tick */
	uint64_t work;           /* the counter: sum(lane) + warp_units */
	uint64_t deadline;       /* work value of the next due event: min(tick_deadline,
	                            dec_deadline).  THE field the JIT and lanes compare against;
	                            equal to tick_deadline unless NS_VIRT_TB=icount is armed */
	uint64_t consumed;       /* deadlines taken (delivered + inhibited) */
	uint64_t delivered;      /* ticks whose guest-visible body ran on the CPU thread */
	uint64_t inhibited;      /* deadlines taken while tick_inhibit was set: no body ran */
	uint64_t spurious;       /* polls that found the flag set but work below the deadline */
	uint64_t warps;          /* naps that moved the counter */
	uint64_t warp_units;
	uint64_t lane[NS_VIRT_TICK_LANE_N];
	uint64_t last_host_us;   /* host time of the last CPU-thread tick: nap pacing ONLY */
	/* #1950 increment 2 (NS_VIRT_TB=icount).  Appended so the fields above keep the addresses
	 * the JIT captured; all CPU-thread-owned. */
	uint64_t tick_deadline;  /* work value at which the next 60 Hz tick is due */
	int      tb_armed;
	uint32_t dec_gen;        /* VirtClock DEC generation the pending deadline belongs to */
	uint64_t dec_deadline;   /* work value of the armed DEC expiry; UINT64_MAX = none */
	uint64_t dec_arms;       /* deadlines set by mtspr DEC */
	uint64_t dec_taken;      /* DEC deadlines reached on the CPU thread */
	uint64_t dec_fired;      /* ...of which latched the condition here (not already latched by
	                            a lazy read, and the generation still current) */
	uint64_t dec_kicks;      /* TriggerInterrupt at a taken DEC deadline (DEC pending) */
	uint64_t dec_backstop;   /* #436 retry kicks at a tick deadline (DEC still pending) */
	uint64_t dec_warps;      /* naps whose warp target was the DEC deadline */
	/* #2000 NS_VIRT_EVENTS=cpu composed with this switch: the EventScheduler's next eligible
	 * deadline, converted to work units (ns_virt_events.h), so the run budget is
	 * min(tick, DEC, next timer).  Appended (JIT-captured addresses above stay put); all
	 * CPU-thread-owned.  timer_armed 0 (the zero-initialised default) leaves `deadline`
	 * exactly min(tick, DEC) as before. */
	int      timer_armed;
	uint64_t timer_deadline; /* work value of the next scheduler service; UINT64_MAX = none */
	uint64_t timer_taken;    /* timer deadlines reached on the CPU thread */
};

/* Recompute the combined deadline after any component changed (CPU thread). */
static inline void ns_virt_tick_rearm(ns_virt_tick_rt *s)
{
	s->deadline = ns_virt_tick_combined_deadline(s->tick_deadline,
	                                             s->tb_armed ? s->dec_deadline : UINT64_MAX);
	if (s->timer_armed && s->timer_deadline < s->deadline)
		s->deadline = s->timer_deadline;
}

/* `inline`, NOT `static inline`: a static function gets one copy -- and one `s` -- per
 * translation unit.  That was the first build of this switch: main_unix.cpp armed its copy,
 * ppc-cpu.cpp/ppc-jit.cpp read theirs (never armed), and an armed boot counted 0 units and
 * delivered 0 ticks ([VIRT-TICK] REPORT work=0).  External linkage gives one instance. */
inline ns_virt_tick_rt *ns_virt_tick_state(void)
{
	static ns_virt_tick_rt s;
	return &s;
}

static inline bool ns_virt_tick_armed(void)
{
	return __builtin_expect(ns_virt_tick_state()->armed != 0, 0);
}

/* The lane-increment gate (#1981 round 2).  True when icount is armed OR NS_GUEST_CLOCK=work
 * needs the counter.  Resolved before the first compile, like `armed`, so an unarmed launch
 * emits no counter code and pays the same one not-taken branch at each C lane site. */
static inline bool ns_virt_tick_counting(void)
{
	return __builtin_expect(ns_virt_tick_state()->counting != 0, 0);
}

/* Count-only arming for NS_GUEST_CLOCK=work.  Idempotent, and order-free against
 * ns_virt_tick_init_from_env: when icount is (or later becomes) armed it owns `deadline`;
 * otherwise the deadline is parked at UINT64_MAX so ns_virt_tick_add never reports a
 * crossing and the JIT's armed-only deadline compare is not emitted anyway. */
static inline void ns_virt_tick_enable_counting(void)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->armed)
		s->deadline = UINT64_MAX;
	s->counting = 1;
}

/* Guest work units retired on all lanes, EXCLUDING nap warps (a warp is idle, which
 * NS_GUEST_CLOCK credits separately as wall time).  CPU thread for an exact value. */
static inline uint64_t ns_virt_tick_lane_units(const ns_virt_tick_rt *s)
{
	uint64_t t = 0;
	for (int i = 0; i < NS_VIRT_TICK_LANE_N; i++)
		t += s->lane[i];
	return t;
}

/* Add n units on lane `lane`.  Returns true when the counter has reached the deadline, in
 * which case the caller (the CPU thread) raises SPCFLAG_CPU_VIRT_TICK so the next poll
 * delivers.  Call only when counting (a count-only deadline is UINT64_MAX: never true). */
static inline bool ns_virt_tick_add(int lane, uint64_t n)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->lane[lane] += n;
	s->work += n;
	return s->work >= s->deadline;
}

/* A consistent read of the counter from a thread that is NOT the counter's owner.
 *
 * WHY (technical): the #1999 armed+icount boot printed sum_check=MISMATCH with lanes + warps =
 * work + 1.  The report runs from atexit, and on the slot wrapper's timeout the exit is issued
 * by the NS_TERM_DUMP drain THREAD (ns_term_dump_drain) while the CPU thread keeps executing;
 * the JIT's lane-0 increment stores lane[0] and then work (two separate STRs,
 * emit_virt_tick_body_entry), so a read landing between them sees exactly one unit more in
 * the lanes than in `work`.  The window is two instructions, so it is only caught when the JIT
 * runs flat out at exit, which is what that run was doing.
 * WHY (plain): a report read in the middle of an update is not an accounting error; retry
 * until work did not move across the read of the lanes.  Returns the number of attempts (1 =
 * first read was consistent), or 0 when none of `max_tries` attempts was; `*sum_out` and
 * `*work_out` then hold the last attempt.  0 with stable_disagree == max_tries (work never
 * moved, sum never matched) is a real MISMATCH; 0 otherwise means the counter kept moving
 * (UNSTABLE), which is not a verdict. */
static inline unsigned ns_virt_tick_stable_read(const ns_virt_tick_rt *s, unsigned max_tries,
                                                uint64_t *work_out, uint64_t *sum_out,
                                                unsigned *stable_disagree)
{
	/* stable_disagree counts attempts where `work` did not move across the lane reads and the
	 * sum still disagreed.  Because the JIT stores lane[0] BEFORE work, such an attempt can
	 * still be the +1 window (lane stored, work not yet); it is only evidence of a real error
	 * when EVERY attempt is one. */
	*stable_disagree = 0;
	for (unsigned i = 1; i <= max_tries; i++) {
		const uint64_t w1 = __atomic_load_n(&s->work, __ATOMIC_ACQUIRE);
		uint64_t t = __atomic_load_n(&s->warp_units, __ATOMIC_RELAXED);
		for (int k = 0; k < NS_VIRT_TICK_LANE_N; k++)
			t += __atomic_load_n(&s->lane[k], __ATOMIC_RELAXED);
		const uint64_t w2 = __atomic_load_n(&s->work, __ATOMIC_ACQUIRE);
		*work_out = w2;
		*sum_out = t;
		if (w1 == w2 && t == w2)
			return i;
		if (w1 == w2)
			(*stable_disagree)++;
	}
	return 0;
}

/* The in-band consistency witness: the lanes plus warps must sum to the counter. */
static inline bool ns_virt_tick_lanes_consistent(const ns_virt_tick_rt *s)
{
	uint64_t t = s->warp_units;
	for (int i = 0; i < NS_VIRT_TICK_LANE_N; i++)
		t += s->lane[i];
	return t == s->work;
}
#endif /* __cplusplus */

#ifdef __cplusplus
extern "C" {
#endif
/* Defined in Unix/main_unix.cpp.  Called by check_spcflags on the CPU thread when
 * SPCFLAG_CPU_VIRT_TICK is set; pc/gpr only feed the NS_DETLOG VTICK record.  Takes at
 * most one deadline; returns true when another
 * deadline is already due (the caller re-raises the flag, so catch-up is one tick per poll). */
int ns_virt_tick_cpu_poll(uint32_t pc, const uint32_t *gpr);
/* Defined in Unix/main_unix.cpp.  Called by execute_mtmsr after a POW nap: warps the counter
 * to the next deadline.  Returns true when a deadline is now due. */
int ns_virt_tick_cpu_nap_warp(void);
#ifdef __cplusplus
}
#endif

#endif /* NS_VIRT_TICK_H */
