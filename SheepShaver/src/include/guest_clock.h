/*
 *  guest_clock.h -- NS_GUEST_CLOCK=cpu|work|clamp: a load-paced guest clock (#1981, epic #1938).
 *  mode=cpu is described first; mode=work (round 2) is the block after enum GuestClockMode;
 *  mode=clamp (the 2026-09-25 design (A)) is the block after that.
 *
 *  WHY (technical): with the switch unset, every guest-visible clock -- TB, DEC (lazy and
 *  the scheduler one-shot), VIA T1/T2, the pump-thread device timers, Microseconds, the RTC
 *  at 0x20c -- derives from VirtClock, whose injected now_ns is host SYSTEM_CLOCK uptime
 *  (main_unix.cpp vclk_host_now_ns).  When the host deschedules or SIGSTOPs the emulator,
 *  host time keeps running, so on resume the guest sees a burst of expired timers and a
 *  jump in TB.  #1608 reproduced a load-only failure that way (a SIGSTOP throttle stopped a
 *  VM-on boot at 64 pages mid-PIO, then SysError 113), and #1883 measured the first sel 9
 *  arriving 179-461 s after launch at a near-fixed $FE06 ordinal: guest progress was
 *  invariant, wall arrival moved ~2x with load.
 *  This module is the replacement now_ns.  Guest time advances only by what the CPU thread
 *  can account for: at each checkpoint it credits min(thread-CPU delta + noted idle,
 *  wall delta).  A stopped or descheduled CPU thread accrues no CPU time, so it earns no
 *  guest time.
 *  WHY (plain): if the host stops running us for 50 ms, the Mac should not wake up to find
 *  50 ms of timers expired at once.  Its clock should have stopped too.
 *
 *  THE CONTRACT (each part is unit-tested in machine/test_guest_clock.cpp):
 *    - ONE WRITER.  Only the owner thread (the emulator's CPU thread) calls Checkpoint and
 *      ReadOwner.  NoteIdle and ReadPublished are safe from any thread.
 *    - CREDIT.  Checkpoint(wall, cpu) credits min(cpu_delta + drained_idle, wall_delta).
 *      Credit can never exceed the wall time that passed, and time the thread did not run
 *      (blocked in pread, a lock, the SDL pump, stopped, preempted) is not credited unless
 *      it was noted as guest idle.
 *    - IDLE.  NoteIdle(kind, slept) is how guest-requested waiting earns time: a POW nap
 *      slice, an MMIO idle-poll usleep.  Each note is capped at idle_ceiling_ns (2 ms), so a
 *      SIGSTOP landing inside one sleep leaks at most one ceiling.  Notes go to an atomic
 *      mailbox that the next checkpoint drains, so a note from the Mach exception thread
 *      (CPU thread suspended at its MMIO load) never writes owner state.
 *    - INTERPOLATION.  Owner reads between checkpoints return credited + min(wall since the
 *      checkpoint, interp_cap_ns = 2 ms), so TB keeps moving inside a checkpoint interval
 *      but can lead the credit by at most the cap.
 *    - MONOTONIC.  Every owner read returns max(interpolated, last_returned), and each
 *      publish is max(credited, last_returned).  A later credit that is smaller than an
 *      earlier interpolation makes time stand still, never go backwards.
 *    - CROSS-THREAD.  Other threads read only the published value (the latest checkpoint or
 *      owner read).  They never extrapolate, so they can lag the owner but never lead it.
 *
 *  WHAT THIS DOES NOT DO (stated so a later reader cannot widen it by accident):
 *    - It is NOT determinism.  Where a timer lands relative to guest instructions still
 *      depends on how much CPU time each instruction cost on this run; #1950/#1951 own that.
 *      It will not close a run-to-run race such as #1937.
 *    - Thermal throttling, battery mode, E-core placement and JIT compile time are all CPU
 *      time the thread really spent, so they are credited as guest time.  A slow core makes
 *      a slow Mac, not a paused one.
 *    - The guest's own CPU work is credited as wall-clock-equivalent time: this is not an
 *      instruction-count clock and the ratio of guest time to guest work is still host-paced.
 *    - Blocked time the guest would have spent waiting anyway (ATA pread completion, SDL
 *      pump, lock contention) is NOT credited; a guest waiting on those sees less time pass
 *      than a real Mac would.
 *
 *  Pure arithmetic with injected wall/CPU readings: no clock reads, no threads.  The host
 *  glue (the wall/CPU readers, the owner identity, the spcflag checkpoint) lives in
 *  Unix/main_unix.cpp under "#1981 NS_GUEST_CLOCK".
 */
#ifndef GUEST_CLOCK_H
#define GUEST_CLOCK_H

#include <stdint.h>
#include <atomic>
#include <cstddef>

enum GuestClockMode {
	GUEST_CLOCK_MODE_HOST    = 0,   /* "host", "0", "off", "false", "no" (or unset beside a determinism switch): host SYSTEM_CLOCK */
	GUEST_CLOCK_MODE_CPU     = 1,   /* "cpu": this module drives VirtClock, credit = thread CPU */
	GUEST_CLOCK_MODE_INVALID = 2,   /* anything else: the caller refuses (exit 2), never guesses */
	GUEST_CLOCK_MODE_WORK    = 3,   /* "work": this module drives VirtClock, credit = guest work */
	GUEST_CLOCK_MODE_CLAMP   = 4    /* "clamp", and the default when unset: wall clock, freezes capped at max_step */
};

/* ---- NS_GUEST_CLOCK=work (#1981 round 2, epic #1938) -------------------------------------
 *
 *  WHY (technical): the #1938 arm-1 acceptance (main 674cad1d0, n=3 per cell) scored
 *  NS_GUEST_CLOCK=cpu PASS under a 50/50 SIGSTOP but FAIL under CPU contention (12 busy
 *  loops): the CPU thread was not descheduled ([GCLK] ratio 1.03-1.05) yet needed 23.9-29.3
 *  CPU-s to reach [READY] against 15.5-19.9 quiet, because a contended core retires fewer
 *  guest instructions per CPU-second (blocks/s ~4.3M -> ~3.5M).  CPU time cannot see that.
 *  WHY (plain): under contention the Mac got the same number of CPU seconds but did less
 *  with each one, so its clock must be paid by what it did, not by how long it was on-core.
 *
 *  THE CREDIT (mode=work).
 *      guest time = sum over lanes (units_lane x ps_per_unit[lane]) / 1000  +  noted idle
 *  units_lane = the #1950 per-lane work counter (ns_virt_tick.h; nap warps excluded), which
 *  the glue keeps counting under this mode even when NS_VIRT_TICK is unset.  Idle = the POW
 *  nap slices and MMIO idle sleeps mode=cpu already notes (wall time slept, 2 ms ceiling per
 *  note), so an idle guest is not slowed.  A SIGSTOPped emulator retires no work and sleeps
 *  in no nap: it earns ~nothing.  Under contention it earns in proportion to the work it
 *  actually retired.
 *
 *  PER-LANE WEIGHTS.  A unit is not equal work across lanes: one legacy-JIT block body, one
 *  cached-interpreter block, one ijit session, or ONE do_interpret instruction.  VM-off boot
 *  is lane-0-heavy while VM-on post-publish arena code runs in do_interpret, so one scalar
 *  would mis-pace whichever lane it was not fitted on.  Each lane has its own ps_per_unit
 *  (defaults and how they were fitted: main_unix.cpp GCLK_WORK_DEFAULT_PS_*).  Within a lane
 *  block length still varies (short-block phases earn more per retired instruction); that is
 *  a fixed function of the guest path, so it biases the quiet RATE of guest time against
 *  wall, not its load-invariance.
 *
 *  WORK-BASED INTERPOLATION.  Owner reads return credited + the work retired since the last
 *  checkpoint (the live lane counters x weights), never wall time, so a guest spinning on
 *  TB/DEC (e.g. the Trampoline calibration spin at 0x20fed4) sees time advance by its own
 *  work only.  The checkpoint's jobs are draining idle notes, publishing to other threads and
 *  the receipts.  Reads stay monotonic (max with last_returned) as in mode=cpu.
 *
 *  NO WALL CAP BY DEFAULT.  A cap would make quiet arms wall-paced (every fast phase clipped)
 *  and loaded arms work-paced: two regimes that differ for calibration reasons, not load.  So
 *  the ceiling is a SHADOW by default: a token bucket (wall refills it, credit drains it,
 *  capped at ceiling_slack_ns = 50 ms, started full) is computed at every checkpoint and
 *  ceiling_hits counts the checkpoints where credit exceeded it; lead_max is the largest
 *  guest-minus-wall lead since arming.  enforce_ceiling (NS_GUEST_CLOCK_WORK_CEILING=1) clips
 *  credit to the bucket instead, so total credit <= wall since arming + slack and a stop's
 *  unused wall cannot be spent later as a burst; clipped_ns then sums the drop.
 *
 *  WHAT mode=work DOES NOT DO: it is not determinism (the checkpoint instant that credits idle
 *  and publishes to other threads is still host-chosen); host time the CPU thread spends
 *  outside guest code (JIT compile, device emulation, a blocked pread) earns nothing unless
 *  noted as idle -- the opposite bias to mode=cpu, which credits compile time; and the idle
 *  credit is still wall time, so a SIGSTOP landing inside one nap slice leaks up to one idle
 *  ceiling (2 ms), as in mode=cpu. */
enum {
	/* The four ns_virt_tick lanes (asserted in the glue) plus slot 4, the icount nap-warp
	 * units.  The warp weighs 0 in the load-fix configuration (a nap earns its wall time as
	 * idle instead); it carries the nominal weight only under NS_VIRT_TB (see the glue). */
	GUEST_CLOCK_GUEST_LANES = 4,
	GUEST_CLOCK_WARP_SLOT   = 4,
	GUEST_CLOCK_WORK_LANES  = 5,
	GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS = 50000000u   /* 50 ms token bucket (mode=work) */
};

/* ---- NS_GUEST_CLOCK=clamp (#1938 design (A), decided 2026-09-25) ----------------------------
 *
 *  WHY (technical): the one load failure ever proven on this project is the VM-off
 *  `sigstop:50/50` wedge (#1970), and the 2026-09-25 step-2 sweep (#1938, n=3 per cell) showed
 *  its trigger is a guest-visible time JUMP, not rate: NS_TIME_SCALE=2 (2x rate, no jumps) was
 *  clean 3/3, while SIGSTOP 30/60 (shorter stops than 50/50) wedged 3/3 and 200/200 was clean.
 *  The loop is the Trampoline bus-clock calibration (MacOS.elf 0x20fea0): it repeats until two
 *  consecutive VIA T1 measurements agree, and a host stall that lands inside one measurement
 *  pass hands that pass a multi-ms jump, so alternate passes disagree and the loop resonates
 *  with the stop/run period.  The sweep's model (clamp_model3.py) predicts no wedge in any
 *  tested cell for a per-gap step <= 2 ms, and resonance at 5 ms.
 *  WHY (plain): on a quiet host the Mac's clock is simply real time.  If the host freezes us
 *  for 50 ms, the Mac sees at most one millisecond pass instead of a 50 ms leap.
 *
 *  THE RULE (revised after the 2026-09-25 acceptance, #1938 comment 5833346041).  The first
 *  build clipped EVERY gap between CPU-thread clock observations at max_step, and a quiet host
 *  lost 12-15% of guest time: ~1450 gaps of 2-20 ms and one ~1 s start-up gap in which the CPU
 *  thread was busy or blocked in legitimate host work, not frozen.  Only a WHOLE-PROCESS freeze
 *  (SIGSTOP, or the host descheduling every thread) is the stall that resonates, so only that
 *  time is discarded now:
 *    - A heartbeat thread (the glue's, ~0.5 ms nanosleep loop) calls GuestClockHeartbeat.  When
 *      its own inter-stamp gap exceeds hb_threshold_ns (2 ms), it records the span
 *      [previous stamp + period, now) as FROZEN in a small ring.
 *    - Each owner observation with wall gap G credits G, except that when G > max_step, the
 *      frozen time H inside this gap (recorded spans, plus the heartbeat's still-open span if
 *      it is stale right now, e.g. the CPU thread woke from SIGCONT first) is cut to max_step:
 *          credit = G - max(0, H - max_step),   H <= G by construction.
 *  So busy/blocked CPU-thread gaps earn wall time in full, and a frozen span reaches the guest
 *  as at most one max_step.  Nothing discarded is repaid.  Idle notes are drained but do not
 *  enter the rule.  The fast path (G <= max_step) touches no heartbeat state.
 *
 *  WHAT mode=clamp DOES NOT ESTABLISH (stated so a later reader cannot widen it by accident):
 *    - It is NOT determinism: where a timer lands relative to guest instructions is still
 *      host-timed (#1950/#1951).  It will not close a run-to-run race such as #1937.
 *    - It LOSES real time across every whole-process freeze longer than max_step, by design.
 *    - A heartbeat descheduled ALONE for > hb_threshold_ns while the CPU thread is inside its
 *      own gap > max_step is mis-read as a freeze; the discard is bounded by the overlap with
 *      the CPU thread's gap.  A freeze shorter than hb_threshold_ns is not detected at all, so
 *      a guest-visible jump of up to ~hb_threshold_ns + period can still occur.
 *    - The ring holds GUEST_CLOCK_CLAMP_FREEZE_RING spans; an owner gap spanning more freezes
 *      than that under-counts H (credits more).  A span overwritten while being read can tear.
 *    - It does not fix a guest path that wedges on RATE rather than on a jump.
 *    - It has not been tested on VM-on (only the VM-off sweep and its model back it). */
enum {
	GUEST_CLOCK_DEFAULT_MAX_STEP_NS = 1000000u,   /* 1 ms: <= 2 ms per the #1938 sweep model */
	GUEST_CLOCK_MIN_MAX_STEP_NS     = 100000u,    /* 100 us: override range, NS_GUEST_CLOCK_MAX_STEP_US */
	GUEST_CLOCK_MAX_MAX_STEP_NS     = 20000000u,  /* 20 ms */
	GUEST_CLOCK_CLAMP_HB_PERIOD_NS    = 500000u,  /* heartbeat nanosleep, 0.5 ms */
	GUEST_CLOCK_CLAMP_HB_THRESHOLD_NS = 2000000u, /* a heartbeat gap above this is a freeze */
	GUEST_CLOCK_CLAMP_FREEZE_RING     = 64
};

/* NS_GUEST_CLOCK parse.  A typo must not silently run the host clock while the caller
 * believes the paced clock ran, so unknown spellings are INVALID rather than off.  This is
 * the EXPLICIT-value parser: unset or empty returns HOST here, meaning "nobody asked".  Use
 * GuestClockResolveMode for the mode a boot actually runs. */
extern GuestClockMode GuestClockParseMode(const char *s);

/* The mode a boot runs (#1938 default flip).  An explicit value wins, exactly as parsed.
 * Unset or empty resolves to CLAMP -- the default since the #1938 decision's step 3 checks
 * (PR #2048) -- EXCEPT when a determinism switch is armed (NS_VIRT_TICK / NS_VIRT_TB), which
 * resolves to HOST.
 *
 * WHY the exception (technical): clamp is wall time, so it would put a host-timing input
 * back under tick_func's non-delivery duties and the HLE timer on a run whose whole point is
 * that guest time follows guest work; the RTC resolver (ns_rtc_clock.h) makes the same call,
 * "a determinism switch wins over a load fix".  Plain terms: a determinism A/B that did not
 * name NS_GUEST_CLOCK must keep running the clock it ran before the flip.
 *
 * What this does NOT establish: that clamp and a determinism switch are incompatible -- an
 * explicit NS_GUEST_CLOCK=clamp beside NS_VIRT_TICK=icount still arms both, as before.
 * NS_VIRT_CLOCK=icount is not an input here: it is resolved first and, when armed, the guest
 * clock is never initialised, so an unset NS_GUEST_CLOCK cannot collide with it.
 * Opt out with NS_GUEST_CLOCK=host (or off / 0). */
extern GuestClockMode GuestClockResolveMode(const char *s, bool determinism_armed);

enum GuestClockIdleKind {
	GUEST_CLOCK_IDLE_NAP  = 0,   /* MSR[POW] nap slice (ppc-execute.cpp pownap_wait) */
	GUEST_CLOCK_IDLE_MMIO = 1,   /* MMIO idle-poll usleep (mmio_bus.cpp region_read) */
	GUEST_CLOCK_IDLE_N    = 2
};

enum {
	GUEST_CLOCK_DEFAULT_INTERP_CAP_NS   = 2000000u,   /* 2 ms (#1981 design) */
	GUEST_CLOCK_DEFAULT_IDLE_CEILING_NS = 2000000u    /* 2 ms per idle note (2x the nap slice) */
};

/* Checkpoint-gap histogram bucket upper bounds (ms): <2, <5, <20, <100, >=100. */
enum { GUEST_CLOCK_GAP_BUCKETS = 5 };

class DeviceStateWriter;
class DeviceStateReader;

struct GuestClock {
	/* Configuration, written once by GuestClockInit before any other thread reads. */
	uint64_t interp_cap_ns;
	uint64_t idle_ceiling_ns;
	uint64_t base_guest_ns, base_wall_ns, base_cpu_ns;
	/* mode=work configuration (GuestClockConfigureWork); mode is CPU after GuestClockInit. */
	int      mode;                  /* GUEST_CLOCK_MODE_CPU, _WORK or _CLAMP */
	int      enforce_ceiling;       /* mode=work: clip credit to the bucket (default: shadow) */
	int      credit_idle;           /* mode=work: 1 = noted idle earns wall time (default) */
	uint64_t ps_per_unit[GUEST_CLOCK_WORK_LANES];   /* picoseconds of guest time per unit */
	uint64_t ceiling_slack_ns;      /* token-bucket cap */
	uint64_t base_units[GUEST_CLOCK_WORK_LANES];
	uint64_t clamp_max_step_ns;     /* mode=clamp (GuestClockConfigureClamp); 0 otherwise */
	uint64_t clamp_hb_period_ns, clamp_hb_threshold_ns;   /* mode=clamp */

	/* Owner-thread state.  Plain fields: only the owner reads or writes them. */
	uint64_t credited_ns;        /* absolute guest ns: base_guest_ns + all credit */
	uint64_t ckpt_wall_ns;       /* wall reading at the last checkpoint */
	uint64_t ckpt_cpu_ns;        /* thread-CPU reading at the last checkpoint */
	uint64_t last_returned_ns;   /* largest value any owner read has returned */
	uint64_t ckpt_units[GUEST_CLOCK_WORK_LANES];   /* mode=work: counters at the last checkpoint */
	uint64_t allowance_ns;       /* mode=work: token bucket, <= ceiling_slack_ns */
	uint64_t ps_carry;           /* mode=work: sub-ns remainder carried between checkpoints */

	/* Published to other threads (relaxed atomics; single writer = the owner). */
	std::atomic<uint64_t> published_ns;
	/* Report counters: written by the owner, read approximately by the reporters. */
	std::atomic<uint64_t> checkpoints;
	std::atomic<uint64_t> cpu_credit_ns;     /* credit that came from thread CPU time */
	std::atomic<uint64_t> clipped_ns;        /* (cpu + idle) that exceeded wall and was dropped */
	std::atomic<uint64_t> cpu_seen_ns;       /* thread CPU time elapsed since init, at the last checkpoint */
	std::atomic<uint64_t> max_gap_ns;        /* largest wall gap between two checkpoints */
	std::atomic<uint64_t> gap_hist[GUEST_CLOCK_GAP_BUCKETS];
	std::atomic<uint64_t> interp_capped;     /* owner reads whose interpolation hit the cap */
	std::atomic<uint64_t> units_seen[GUEST_CLOCK_WORK_LANES];   /* mode=work: since init, at the last checkpoint */
	std::atomic<uint64_t> work_credit_ns;    /* mode=work: credit that came from work units */
	std::atomic<uint64_t> ceiling_hits;      /* mode=work: checkpoints whose credit exceeded the bucket */
	std::atomic<uint64_t> lead_max_ns;       /* mode=work: max(guest - wall) since init */
	std::atomic<uint64_t> clamp_observations;   /* mode=clamp: owner reads + checkpoints that advanced */
	std::atomic<uint64_t> clamp_clips;          /* mode=clamp: observations that discarded frozen time */
	std::atomic<uint64_t> clamp_max_gap_ns;     /* mode=clamp: largest single wall gap between observations */
	std::atomic<uint64_t> clamp_busy_gaps;      /* mode=clamp: gaps > max_step credited in full (not frozen) */
	std::atomic<uint64_t> clamp_busy_gaps_ckpt; /* ... of which ended at a checkpoint (else an owner read) */
	std::atomic<uint64_t> clamp_busy_ns;        /* mode=clamp: wall time in those gaps */
	std::atomic<uint64_t> clamp_busy_hist[GUEST_CLOCK_GAP_BUCKETS];   /* same buckets as gap_hist */
	/* Heartbeat side (single writer = the heartbeat thread; the owner reads). */
	std::atomic<uint64_t> hb_last_ns;           /* last heartbeat stamp */
	std::atomic<uint64_t> hb_beats, hb_max_gap_ns;
	std::atomic<uint64_t> fz_count;             /* freeze spans ever recorded */
	std::atomic<uint64_t> fz_start[GUEST_CLOCK_CLAMP_FREEZE_RING], fz_end[GUEST_CLOCK_CLAMP_FREEZE_RING];
	std::atomic<uint64_t> frozen_ns;            /* sum of recorded freeze spans */

	/* Any-thread idle mailbox and its per-kind receipts. */
	std::atomic<uint64_t> pending_idle_ns;
	std::atomic<uint64_t> idle_noted_ns[GUEST_CLOCK_IDLE_N];   /* after the ceiling */
	std::atomic<uint64_t> idle_notes[GUEST_CLOCK_IDLE_N];
	std::atomic<uint64_t> idle_ceiled[GUEST_CLOCK_IDLE_N];     /* notes the ceiling cut */

	/* Owner-driven host sleep/wake suspension: owner writes, heartbeat reads. */
	std::atomic<bool>     suspend_active;
	std::atomic<uint64_t> suspend_resume_wall_ns;

	/* Owner-driven idle/nap relaxation (NS_GCLK_IDLE_RELAX=1, mode=clamp only;
	 * tracker #36, census #394). Seqlock idle_seq (% 4 == 0 inactive, 1 writing,
	 * 2 active idle): while idle, non-owner readers extrapolate monotonically up to
	 * idle_max_wall_ns so EventScheduler/DEC/tick timers advance without 1 kHz owner
	 * checkpoints or 2 kHz heartbeat wakeups; idle_resume_wall_ns prevents false
	 * freeze spans on wake. Never touched in mode=cpu|work or deterministic runs. */
	std::atomic<uint64_t> idle_seq;
	std::atomic<uint64_t> idle_base_guest_ns;
	std::atomic<uint64_t> idle_start_wall_ns;
	std::atomic<uint64_t> idle_max_wall_ns;
	std::atomic<uint64_t> idle_resume_wall_ns;
	std::atomic<uint64_t> idle_relax_entries;
	std::atomic<uint64_t> idle_relax_parks;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r, uint64_t fresh_wall_ns,
	               uint64_t fresh_cpu_ns, const uint64_t *fresh_units = NULL);
	bool LoadState(DeviceStateReader &r);
};

/* Initialise.  base_guest_ns is the guest-ns value the clock starts at (the glue passes the
 * host clock's value at arming, so absolute magnitudes match the unarmed domain); wall_ns
 * and cpu_ns are the owner's first readings.  Caps of 0 select the defaults. */
extern void     GuestClockInit(GuestClock *c, uint64_t base_guest_ns, uint64_t wall_ns,
                               uint64_t cpu_ns, uint64_t interp_cap_ns,
                               uint64_t idle_ceiling_ns);

/* Switch an initialised clock to mode=work.  `units` are the lane counters at arming; a
 * weight of 0 makes that slot earn nothing; a slack of 0 selects the default.  credit_idle =
 * false drops idle notes (they are still counted for the receipt) -- the NS_VIRT_TB
 * composition, where naps earn through the warp slot instead.  Call once, right after
 * GuestClockInit, before any other thread reads. */
extern void     GuestClockConfigureWork(GuestClock *c,
                                        const uint64_t units[GUEST_CLOCK_WORK_LANES],
                                        const uint64_t ps_per_unit[GUEST_CLOCK_WORK_LANES],
                                        uint64_t ceiling_slack_ns, bool enforce_ceiling,
                                        bool credit_idle);

/* Switch an initialised clock to mode=clamp (THE RULE above).  0 selects each default.  The
 * heartbeat's first stamp is the init wall reading.  Call once, right after GuestClockInit,
 * before any other thread reads or the heartbeat starts.  clipped_ns sums the time discarded. */
extern void     GuestClockConfigureClamp(GuestClock *c, uint64_t max_step_ns,
                                         uint64_t hb_period_ns, uint64_t hb_threshold_ns);

/* HEARTBEAT THREAD ONLY (mode=clamp): stamp `now_ns`; a gap since the previous stamp above the
 * threshold records [previous + period, now) as a freeze span. */
extern void     GuestClockHeartbeat(GuestClock *c, uint64_t now_ns);

/* OWNER ONLY: quiesce clock across a host-initiated VM suspend/wake window without
 * crediting sleep time or charging clamp freeze clips on resume. */
extern void     GuestClockSuspendBegin(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                                       const uint64_t *units);
extern void     GuestClockSuspendEnd(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                                     const uint64_t *units);

/* OWNER ONLY (mode=clamp, NS_GCLK_IDLE_RELAX=1): mark the CPU thread parked in a bounded
 * host nap (pownap_wait / idle_wait) so the clamp heartbeat thread can sleep on a condvar
 * instead of waking at 2 kHz, and non-owner readers can advance monotonically up to
 * wall_ns + max_sleep_ns.  Oversleeps beyond max_sleep_ns + clamp_hb_threshold_ns are
 * still detected and clamped at GuestClockIdleEnd. */
extern void     GuestClockIdleBegin(GuestClock *c, uint64_t wall_ns, uint64_t max_sleep_ns);
extern uint64_t GuestClockIdleEnd(GuestClock *c, uint64_t wall_ns);

/* ANY THREAD: true while the owner is inside a relaxed mode=clamp idle window.
 * Uses seq_cst so the heartbeat thread's Dekker park protocol cannot miss a wake. */
static inline bool GuestClockIsIdle(const GuestClock *c)
{
	return (c->idle_seq.load(std::memory_order_seq_cst) & 3ull) == 2ull;
}

/* ANY THREAD: monotonic published read that extrapolates up to idle_max_wall_ns while
 * the owner is parked in a relaxed mode=clamp idle window; identical to
 * GuestClockReadPublished outside mode=clamp idle windows. */
extern uint64_t GuestClockReadPublishedAt(GuestClock *c, uint64_t wall_ns);

/* NS_GUEST_CLOCK_MAX_STEP_US: one decimal integer of microseconds within
 * [GUEST_CLOCK_MIN_MAX_STEP_NS, GUEST_CLOCK_MAX_MAX_STEP_NS].  NULL/empty returns `dflt_ns`;
 * anything else (sign, suffix, fraction, out of range) returns 0 and the caller refuses. */
extern uint64_t GuestClockParseMaxStepUs(const char *s, uint64_t dflt_ns);

/* One decimal number of nanoseconds (fraction allowed, e.g. "232.5") in (0, 1000000].
 * Returns picoseconds, or 0 for malformed/out of range (the caller refuses).  NULL/empty
 * returns `dflt_ps`. */
extern uint64_t GuestClockParseNsPerUnit(const char *s, uint64_t dflt_ps);

/* The NS_VIRT_TB=icount nominal weight: picoseconds per work unit when one nominal guest
 * second is units_per_tick x hz_milli / 1000 units, i.e. round(1e15 / (units_per_tick x
 * hz_milli)).  0 when the inputs are 0 or the weight rounds to 0 (the caller refuses). */
static inline uint64_t GuestClockNominalPsPerUnit(uint64_t units_per_tick, uint64_t hz_milli)
{
	if (!units_per_tick || !hz_milli || units_per_tick > UINT64_MAX / hz_milli)
		return 0;
	const uint64_t den = units_per_tick * hz_milli;
	return (1000000000000000ull + den / 2) / den;
}

/* NS_GUEST_CLOCK_NS_PER_UNIT: either ONE value (every guest lane) or FOUR comma-separated
 * values in lane order jit,cached,ijit,interp, where an empty field keeps that lane's
 * default.  NULL/empty keeps all defaults.  Fills out[0..3] (out[4], the warp slot, is set
 * to 0: it is never user-weighted).  Returns false on anything else. */
extern bool     GuestClockParseLaneWeights(const char *s,
                                           const uint64_t dflt_ps[GUEST_CLOCK_GUEST_LANES],
                                           uint64_t out[GUEST_CLOCK_WORK_LANES]);

/* OWNER ONLY.  mode=cpu: credit min(cpu delta + drained idle, wall delta); `units` is
 * ignored and may be NULL.  mode=work: credit the weighted work since the last checkpoint +
 * drained idle (clipped to the bucket only when enforce_ceiling).  mode=clamp: one clamp
 * observation (THE RULE); `cpu_ns` and `units` are ignored.  Publish
 * max(credited, last_returned); return the published value.  Readings that go backwards (a
 * clock quirk, a counter reset) credit 0 rather than wrapping. */
extern uint64_t GuestClockCheckpointAt(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                                       const uint64_t *units);
/* mode=cpu shorthand. */
extern uint64_t GuestClockCheckpoint(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns);

/* OWNER ONLY.  True when the owner's next read would hit the interpolation cap, i.e. the
 * caller should checkpoint first.  The glue uses it so a guest spinning on TB keeps being
 * credited even if the host thread that raises checkpoints is starved. */
extern bool     GuestClockOwnerCheckpointDue(const GuestClock *c, uint64_t wall_ns);

/* OWNER ONLY.  Interpolated read, recorded and published.  mode=cpu:
 * max(credited + min(wall since checkpoint, cap), last_returned); `units` ignored.
 * mode=work: max(credited + weighted work since the checkpoint, last_returned) -- wall does
 * not enter; `units` are the live lane counters (NULL = no interpolation).  mode=clamp: the
 * read IS an observation (THE RULE): it advances, records and publishes; no interpolation. */
extern uint64_t GuestClockReadOwnerAt(GuestClock *c, uint64_t wall_ns, const uint64_t *units);
/* mode=cpu shorthand. */
extern uint64_t GuestClockReadOwner(GuestClock *c, uint64_t wall_ns);

/* ANY THREAD.  The published value.  Never extrapolated. */
static inline uint64_t GuestClockReadPublished(const GuestClock *c)
{
	return c->published_ns.load(std::memory_order_relaxed);
}

/* ANY THREAD.  Note `slept_ns` of guest-requested idle of `kind`; credits
 * min(slept_ns, idle_ceiling_ns) at the owner's next checkpoint.  Returns that amount. */
extern uint64_t GuestClockNoteIdle(GuestClock *c, GuestClockIdleKind kind, uint64_t slept_ns);

/* A point-in-time summary for the [GCLK] receipt.  ANY THREAD, approximate (fields are read
 * one at a time while the owner may be mid-checkpoint). */
struct GuestClockReport {
	double guest_s, wall_s, cpu_s, nap_s, mmio_s, clipped_s, ratio, max_gap_ms;
	uint64_t checkpoints, interp_capped, nap_notes, mmio_notes, nap_ceiled, mmio_ceiled;
	int mode, enforce_ceiling;
	uint64_t units[GUEST_CLOCK_WORK_LANES], units_total, ceiling_hits;
	double ns_per_unit[GUEST_CLOCK_WORK_LANES], work_s, lead_max_ms;
	double max_step_ms, clamp_max_gap_ms;       /* mode=clamp */
	uint64_t clamp_observations, clamp_clips;   /* mode=clamp */
	double frozen_ms, busy_ms, hb_max_gap_ms;   /* mode=clamp */
	uint64_t frozen_events, busy_gaps, busy_gaps_ckpt, hb_beats;
	uint64_t idle_relax_entries, idle_relax_parks;
	uint64_t busy_hist[GUEST_CLOCK_GAP_BUCKETS];
	uint64_t gap_hist[GUEST_CLOCK_GAP_BUCKETS];
};
extern void     GuestClockSnapshot(const GuestClock *c, uint64_t wall_now_ns,
                                   GuestClockReport *out);

/* ---- Emulator glue (defined in Unix/main_unix.cpp; declared here so the CPU core and the
 * JIT need only this header) ------------------------------------------------------------ */

/* The arming word (nonzero for mode=cpu, mode=work and mode=clamp alike).  Written once, on the main
 * (= CPU) thread in VirtClockInitHost, before the tick thread, the pump and the first JIT compile exist; read everywhere after.
 * `inline`, NOT `static inline`: a static function would give each translation unit its own
 * copy, and the one main_unix.cpp arms would not be the one ppc-jit.cpp reads (the #1950
 * first-build bug, ns_virt_tick.h).  A function-local static also keeps the JIT's standalone
 * harness, which does not link main_unix.o, free of a link dependency. */
inline int *ns_guest_clock_armed_word(void)
{
	static int armed;
	return &armed;
}

static inline bool ns_guest_clock_armed(void)
{
	return __builtin_expect(*ns_guest_clock_armed_word() != 0, 0);
}

/* Nonzero only when NS_GUEST_CLOCK=clamp AND NS_GCLK_IDLE_RELAX=1 (default).
 * Same function-local static idiom as ns_guest_clock_armed_word() so standalone
 * harnesses that do not link main_unix.o stay link-clean. */
inline int *ns_guest_clock_idle_relax_word(void)
{
	static int relax;
	return &relax;
}

static inline bool ns_guest_clock_idle_relax_armed(void)
{
	return __builtin_expect(*ns_guest_clock_idle_relax_word() != 0, 0);
}

extern "C" {
/* CPU thread, from check_spcflags on SPCFLAG_CPU_CLOCK_CHECKPOINT: credit and publish. */
void ns_guest_clock_cpu_checkpoint(void);
/* CPU thread, from pownap_wait: sleep one nap slice, note it as guest idle, checkpoint. */
void ns_guest_clock_nap_sleep(long slice_ns);
/* CPU thread, from pownap_wait / idle_wait under mode=clamp + NS_GCLK_IDLE_RELAX=1:
 * relax gclk_heartbeat_main while napping and wake it immediately on exit. */
void ns_guest_clock_idle_begin(uint64_t max_sleep_ns);
void ns_guest_clock_idle_end(void);
/* Any host thread (sheepshaver_glue.cpp): raise SPCFLAG_CPU_CLOCK_CHECKPOINT on the CPU. */
void ns_request_cpu_clock_checkpoint(void);
/* CPU thread (emul_op.cpp, right after [SYSV] / [READY] print): a [GCLK] when=<name>
 * receipt so the harness can score cpu_s/units at the milestone, not only at exit.  Prints
 * nothing unless armed. */
void ns_guest_clock_milestone(const char *name);
}

#endif /* GUEST_CLOCK_H */
