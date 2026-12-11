/* Unit tests for the NS_GUEST_CLOCK=cpu|work|clamp paced clock (guest_clock.{h,cpp}, #1981).
 *
 * WHY THESE EXIST.  The clock only fixes host load if (a) a SIGSTOP-shaped interval (wall
 * moves, CPU does not) earns ~no guest time, (b) credit never exceeds either the CPU time or
 * the wall time that passed, (c) guest time never goes backwards on any thread even when an
 * interpolated read ran ahead of a later, smaller credit, (d) other threads never see a value
 * the owner has not already published, and (e) guest-requested idle earns time, but no more
 * than the ceiling per note.  Clock-model readings are injected; host time only bounds
 * test synchronization, not guest-clock expectations.
 *
 * WHAT THEY DO NOT SHOW: that the emulator calls Checkpoint at ~1 kHz, that pownap_wait and
 * the MMIO idle sleep reach NoteIdle, or that VirtClock actually uses this clock.  The
 * boot-log receipts `[GCLK] ARMED` and `[GCLK] ... checkpoints= nap_notes=` are the in-band
 * witnesses for those.
 */
#include "guest_clock.h"

#include <cstdio>
#include <thread>
#include <atomic>
#include <chrono>
#include <mutex>
#include <condition_variable>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const uint64_t MS = 1000000ull;
static const uint64_t BASE = 1000000000000ull;   /* arbitrary guest-ns origin */

static void init(GuestClock *c, uint64_t wall = 5 * MS, uint64_t cpu = 7 * MS)
{
	GuestClockInit(c, BASE, wall, cpu, 0, 0);
}

static void test_parse(void)
{
	CHECK(GuestClockParseMode(NULL) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("") == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("host") == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("off") == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("0") == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("cpu") == GUEST_CLOCK_MODE_CPU);
	/* A typo must refuse, not silently run the host clock. */
	CHECK(GuestClockParseMode("CPU") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseMode("1") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseMode("cpu ") == GUEST_CLOCK_MODE_INVALID);
	/* #1938 default flip: unset runs clamp, unless a determinism switch is armed; an
	 * explicit value (including the opt-out) always wins, and a typo still refuses. */
	CHECK(GuestClockResolveMode(NULL, false) == GUEST_CLOCK_MODE_CLAMP);
	CHECK(GuestClockResolveMode("", false) == GUEST_CLOCK_MODE_CLAMP);
	CHECK(GuestClockResolveMode(NULL, true) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("", true) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("host", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("off", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("0", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("clamp", true) == GUEST_CLOCK_MODE_CLAMP);
	CHECK(GuestClockResolveMode("cpu", false) == GUEST_CLOCK_MODE_CPU);
	CHECK(GuestClockResolveMode("work", true) == GUEST_CLOCK_MODE_WORK);
	CHECK(GuestClockResolveMode("CLAMP", false) == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockResolveMode("false", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("no", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("OFF", false) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockResolveMode("yes", false) == GUEST_CLOCK_MODE_INVALID);
	/* The explicit-value parser keeps "unset = nobody asked": the NS_VIRT_CLOCK conflict
	 * check relies on it, so an unset switch never collides with NS_VIRT_CLOCK=icount. */
	CHECK(GuestClockParseMode(NULL) == GUEST_CLOCK_MODE_HOST);
}

static void test_defaults_and_start(void)
{
	static GuestClock c;
	init(&c);
	CHECK(c.interp_cap_ns == GUEST_CLOCK_DEFAULT_INTERP_CAP_NS);
	CHECK(c.idle_ceiling_ns == GUEST_CLOCK_DEFAULT_IDLE_CEILING_NS);
	CHECK(GuestClockReadPublished(&c) == BASE);
	/* A read at the init instant returns the origin exactly. */
	CHECK(GuestClockReadOwner(&c, 5 * MS) == BASE);
}

/* Per-checkpoint credit = min(cpu delta, wall delta). */
static void test_credit_is_min(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	/* CPU-bound interval: cpu 3 ms of 5 ms wall -> 3 ms. */
	CHECK(GuestClockCheckpoint(&c, 5 * MS, 3 * MS) == BASE + 3 * MS);
	/* CPU delta larger than wall (accounting skew): capped at wall, 2 ms. */
	CHECK(GuestClockCheckpoint(&c, 7 * MS, 8 * MS) == BASE + 5 * MS);
	CHECK(c.clipped_ns.load() == 3 * MS);
	/* Equal: fully credited. */
	CHECK(GuestClockCheckpoint(&c, 8 * MS, 9 * MS) == BASE + 6 * MS);
	/* Readings going backwards credit nothing and do not wrap. */
	CHECK(GuestClockCheckpoint(&c, 6 * MS, 1 * MS) == BASE + 6 * MS);
	CHECK(GuestClockCheckpoint(&c, 9 * MS, 10 * MS) == BASE + 7 * MS);
	CHECK(c.checkpoints.load() == 5);
	CHECK(c.cpu_credit_ns.load() == 7 * MS);
}

/* The interpolation cap: owner reads between checkpoints lead the credit by <= 2 ms. */
static void test_interpolation_cap(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	GuestClockCheckpoint(&c, 10 * MS, 10 * MS);           /* credited = BASE + 10 ms */
	CHECK(!GuestClockOwnerCheckpointDue(&c, 11 * MS));
	CHECK(GuestClockReadOwner(&c, 11 * MS) == BASE + 11 * MS);
	CHECK(c.interp_capped.load() == 0);
	CHECK(GuestClockOwnerCheckpointDue(&c, 12 * MS));
	CHECK(GuestClockReadOwner(&c, 40 * MS) == BASE + 12 * MS);   /* capped at +2 ms */
	CHECK(c.interp_capped.load() == 1);
	/* Still capped, still not moving. */
	CHECK(GuestClockReadOwner(&c, 90 * MS) == BASE + 12 * MS);
}

/* Publish = max(credited, last_returned): an interpolated read that ran ahead of a smaller
 * credit makes time stand still, never go back. */
static void test_publish_is_max(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	CHECK(GuestClockReadOwner(&c, 2 * MS) == BASE + 2 * MS);   /* interpolated, 0 credit */
	/* The checkpoint credits only 0.5 ms of CPU. */
	CHECK(GuestClockCheckpoint(&c, 2 * MS, MS / 2) == BASE + 2 * MS);
	CHECK(c.credited_ns == BASE + MS / 2);
	CHECK(GuestClockReadPublished(&c) == BASE + 2 * MS);
	/* Next read: credited + since (0.5 ms) is below last_returned -> last_returned. */
	CHECK(GuestClockReadOwner(&c, 2 * MS + MS / 2) == BASE + 2 * MS);
	/* Once the credit overtakes, reads move again. */
	GuestClockCheckpoint(&c, 5 * MS, 3 * MS);
	CHECK(c.credited_ns == BASE + 3 * MS);
	CHECK(GuestClockReadOwner(&c, 5 * MS) == BASE + 3 * MS);
	/* Lead over credit is bounded by the cap at all times. */
	CHECK(c.last_returned_ns <= c.credited_ns + c.interp_cap_ns);
}

/* Nap credit with a per-note ceiling, drained at the next checkpoint. */
static void test_idle_credit_ceiling(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	CHECK(GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, MS) == MS);
	CHECK(GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, 50 * MS) == 2 * MS);   /* SIGSTOP inside a nap slice */
	CHECK(GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_MMIO, MS / 5) == MS / 5);
	CHECK(c.idle_ceiled[GUEST_CLOCK_IDLE_NAP].load() == 1);
	CHECK(c.idle_notes[GUEST_CLOCK_IDLE_NAP].load() == 2);
	CHECK(c.idle_noted_ns[GUEST_CLOCK_IDLE_MMIO].load() == MS / 5);
	CHECK(GuestClockNoteIdle(&c, (GuestClockIdleKind)7, MS) == 0);   /* bad kind: ignored */
	/* Nothing credited until the owner checkpoints; published unchanged. */
	CHECK(GuestClockReadPublished(&c) == BASE);
	/* 60 ms of wall, no CPU: credit = noted idle 3.2 ms. */
	CHECK(GuestClockCheckpoint(&c, 60 * MS, 0) == BASE + 3 * MS + MS / 5);
	CHECK(c.pending_idle_ns.load() == 0);
	/* Idle credit is also clamped by wall: 2 ms noted, 1 ms of wall. */
	GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, 2 * MS);
	GuestClockCheckpoint(&c, 61 * MS, 0);
	CHECK(c.credited_ns == BASE + 4 * MS + MS / 5);
	CHECK(c.clipped_ns.load() == MS);
}

/* The load case the switch exists for: 50 ms running, 50 ms stopped, repeated.  While
 * stopped nothing on the process runs, so the CPU thread's next checkpoint sees a 50 ms
 * wall gap with ~0 CPU. */
static void test_simulated_sigstop(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	uint64_t wall = 0, cpu = 0;
	uint64_t stop_credit_max = 0;
	for (int cycle = 0; cycle < 10; cycle++) {
		for (int i = 0; i < 50; i++) {                   /* running: 1 kHz checkpoints */
			wall += MS;
			cpu += MS - MS / 100;                        /* ~99% CPU-bound */
			GuestClockCheckpoint(&c, wall, cpu);
			GuestClockReadOwner(&c, wall + MS / 2);
		}
		/* SIGSTOP 50 ms, SIGCONT.  The first thing the owner does may be a read (the glue
		 * self-checkpoints when due; exercise the raw capped read too). */
		wall += 50 * MS;
		cpu += 1000;                                     /* 1 us of resume overhead */
		const uint64_t before = c.credited_ns;
		const uint64_t r = GuestClockReadOwner(&c, wall);
		CHECK(r <= before + c.interp_cap_ns);            /* the read cannot leak the stop */
		CHECK(GuestClockOwnerCheckpointDue(&c, wall));
		GuestClockCheckpoint(&c, wall, cpu);
		const uint64_t credit = c.credited_ns - before;
		if (credit > stop_credit_max)
			stop_credit_max = credit;
	}
	/* The stop interval earned ~0 (the 1 us of CPU), not 50 ms. */
	CHECK(stop_credit_max <= 1000);
	GuestClockReport rep;
	GuestClockSnapshot(&c, wall, &rep);
	CHECK(rep.wall_s > 0.99 && rep.wall_s < 1.01);
	CHECK(rep.guest_s > 0.48 && rep.guest_s < 0.52);
	CHECK(rep.ratio > 1.9 && rep.ratio < 2.1);
	CHECK(rep.max_gap_ms >= 50.0 && rep.max_gap_ms < 51.0);
	CHECK(rep.gap_hist[3] == 10);                        /* ten 50 ms gaps in [20,100) ms */
	CHECK(rep.checkpoints == 510);
	/* Control, same stimulus against a host-time clock: guest would equal wall (ratio 1). */
}

/* Quiet host: CPU-bound owner, 1 kHz checkpoints -> ratio ~1. */
static void test_quiet_ratio(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	uint64_t wall = 0, cpu = 0;
	for (int i = 0; i < 1000; i++) {
		wall += MS;
		cpu += MS;
		GuestClockCheckpoint(&c, wall, cpu);
	}
	GuestClockReport rep;
	GuestClockSnapshot(&c, wall, &rep);
	CHECK(rep.ratio > 0.999 && rep.ratio < 1.001);
	CHECK(rep.cpu_s > 0.999 && rep.cpu_s < 1.001);
}

/* Monotonic under an adversarial sequence: random interleaving of checkpoints, reads, idle
 * notes and backwards readings. */
static void test_monotonic_fuzz(void)
{
	static GuestClock c;
	init(&c, 100 * MS, 100 * MS);
	uint64_t wall = 100 * MS, cpu = 100 * MS, rng = 0x9e3779b97f4a7c15ull;
	uint64_t last_read = 0, last_pub = 0;
	for (int i = 0; i < 200000; i++) {
		rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
		const unsigned op = (unsigned)(rng & 7);
		const uint64_t step = (rng >> 8) % (3 * MS);
		if (op == 0 && wall > step) wall -= step / 4;   /* a backwards wall reading */
		else wall += step;
		if (op == 1 && cpu > step) cpu -= step / 4;
		else cpu += (rng >> 20) % (step + 1);
		if (op == 2)
			GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, (rng >> 30) % (5 * MS));
		if (op < 4)
			GuestClockCheckpoint(&c, wall, cpu);
		const uint64_t r = GuestClockReadOwner(&c, wall);
		CHECK(r >= last_read);
		last_read = r;
		const uint64_t p = GuestClockReadPublished(&c);
		CHECK(p >= last_pub);
		CHECK(p == r);                         /* an owner read is published at once */
		last_pub = p;
		CHECK(c.last_returned_ns <= c.credited_ns + c.interp_cap_ns);
		if (failures > 20)
			return;
	}
}

/* Cross-thread: a reader sees only published values -- monotonic, and never ahead of what
 * the owner has returned or credited. */
static void test_cross_thread(void)
{
	static GuestClock c;
	init(&c, 0, 0);
	static std::atomic<uint64_t> owner_high(0);   /* max value the owner has made visible */
	static std::atomic<bool> stop(false);
	static std::atomic<int> reader_bad(0);
	static std::atomic<uint64_t> reads(0);
	static std::atomic<uint64_t> reader_high(0);   /* latest value the reader observed */
	std::thread reader([] {
		uint64_t last = 0;
		while (!stop.load(std::memory_order_acquire)) {
			const uint64_t p = GuestClockReadPublished(&c);
			/* owner_high is stored AFTER the owner's publish, so it can lag p; the check is
			 * that p never exceeds what the owner will have published (see below) and never
			 * goes backwards. */
			if (p < last)
				reader_bad.fetch_add(1);
			last = p;
			reads.fetch_add(1, std::memory_order_relaxed);
			reader_high.store(p, std::memory_order_release);
		}
	});
	uint64_t wall = 0, cpu = 0;
	for (int i = 0; i < 200000; i++) {
		wall += 10000;
		cpu += (i % 3) ? 10000 : 2000;
		if (i % 10 == 0)
			GuestClockCheckpoint(&c, wall, cpu);
		const uint64_t r = GuestClockReadOwner(&c, wall);
		const uint64_t hi = r > c.credited_ns ? r : c.credited_ns;
		owner_high.store(hi, std::memory_order_release);
		if (i == 99999) {
			/* #2908, same gap #2447 closed in test_clamp_cross_thread: thread creation does
			 * not guarantee the reader is scheduled before stop, so on a loaded runner it
			 * could take zero samples and fail `reads > 0` with no clock defect.  Require
			 * a read of this midpoint's publication, then continue owner work, so a
			 * startup-only sample cannot satisfy the window.  This proves the reader
			 * participated while the owner was publishing; it does not prove any read
			 * cadence.  Bound a broken witness so it fails rather than hanging the suite. */
			const uint64_t mid = GuestClockReadPublished(&c);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (reader_high.load(std::memory_order_acquire) < mid &&
			       std::chrono::steady_clock::now() < deadline)
				std::this_thread::yield();
			CHECK(reader_high.load(std::memory_order_acquire) >= mid);
		}
	}
	stop.store(true, std::memory_order_release);
	reader.join();
	CHECK(reader_bad.load() == 0);
	CHECK(reads.load() > 0);
	/* Never ahead of the owner: the final published value equals the owner's high-water. */
	CHECK(GuestClockReadPublished(&c) == owner_high.load());
	/* Without owner activity, other threads' view is frozen however much wall passes: the
	 * published value has no wall input at all. */
	const uint64_t frozen = GuestClockReadPublished(&c);
	CHECK(GuestClockReadPublished(&c) == frozen);
}

/* ---- mode=work (#1981 round 2) ---------------------------------------------------------
 * The unit tests the round-2 brief names: SIGSTOP -> ~0 credit; half-speed work -> half
 * credit (the CPU-contention case mode=cpu could not see); nap -> wall credit; the ceiling
 * (shadow by default, enforced on request); plus per-lane weights and work-based
 * interpolation from the review.  Units are injected like the other readings; nothing here
 * shows that the emulator's lanes feed the counter -- the [GCLK] lanes= receipt is that
 * witness. */
static const uint64_t L = GUEST_CLOCK_WORK_LANES;
/* 250 ns per JIT block, 500 per cached block, 1 us per ijit session, 10 ns per interp insn. */
static const uint64_t PS[GUEST_CLOCK_WORK_LANES] = { 250000ull, 500000ull, 1000000ull, 10000ull };
static const uint64_t UNITS_PER_MS = 4000ull;    /* lane-0 units per quiet ms at PS[0] */

static void init_work(GuestClock *c, bool enforce = false)
{
	const uint64_t u0[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	GuestClockInit(c, BASE, 0, 0, 0, 0);
	GuestClockConfigureWork(c, u0, PS, 0, enforce, true);
}

static void test_work_parse(void)
{
	CHECK(GuestClockParseMode("work") == GUEST_CLOCK_MODE_WORK);
	CHECK(GuestClockParseMode("Work") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseNsPerUnit(NULL, 777) == 777);
	CHECK(GuestClockParseNsPerUnit("", 777) == 777);
	CHECK(GuestClockParseNsPerUnit("232", 1) == 232000);
	CHECK(GuestClockParseNsPerUnit("232.5", 1) == 232500);
	CHECK(GuestClockParseNsPerUnit(".5", 1) == 500);
	CHECK(GuestClockParseNsPerUnit("0", 1) == 0);
	CHECK(GuestClockParseNsPerUnit("-3", 1) == 0);
	CHECK(GuestClockParseNsPerUnit("12ns", 1) == 0);
	CHECK(GuestClockParseNsPerUnit("1e9", 1) == 0);
	CHECK(GuestClockParseNsPerUnit("0.0001", 1) == 0);   /* rounds below 1 ps */
	uint64_t w[GUEST_CLOCK_WORK_LANES];
	const uint64_t d[GUEST_CLOCK_GUEST_LANES] = { 1, 2, 3, 4 };
	CHECK(GuestClockParseLaneWeights(NULL, d, w) && w[0] == 1 && w[3] == 4 && w[4] == 0);
	CHECK(GuestClockParseLaneWeights("", d, w) && w[1] == 2);
	CHECK(GuestClockParseLaneWeights("200", d, w) && w[0] == 200000 && w[3] == 200000 &&
	      w[GUEST_CLOCK_WARP_SLOT] == 0);
	CHECK(GuestClockParseLaneWeights("200,,,12.5", d, w) && w[0] == 200000 && w[1] == 2 &&
	      w[2] == 3 && w[3] == 12500);
	CHECK(GuestClockParseLaneWeights("1,2,3,4", d, w) && w[2] == 3000);
	CHECK(!GuestClockParseLaneWeights("1,2,3", d, w));
	CHECK(!GuestClockParseLaneWeights("1,2,3,4,5", d, w));
	CHECK(!GuestClockParseLaneWeights("1,x,3,4", d, w));
	CHECK(!GuestClockParseLaneWeights("0", d, w));
	static GuestClock c;
	init_work(&c);
	CHECK(c.mode == GUEST_CLOCK_MODE_WORK);
	CHECK(c.credit_idle == 1);
	CHECK(c.enforce_ceiling == 0);
	CHECK(c.ceiling_slack_ns == GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS);
	CHECK(c.allowance_ns == c.ceiling_slack_ns);
}

/* Runs `ms` 1 kHz checkpoints; each ms retires `per_ms[lane]` units and burns `cpu_per_ms`. */
static void run_work(GuestClock *c, uint64_t *wall, uint64_t *cpu, uint64_t *units, int ms,
                     const uint64_t *per_ms, uint64_t cpu_per_ms)
{
	for (int i = 0; i < ms; i++) {
		*wall += MS;
		*cpu += cpu_per_ms;
		for (uint64_t l = 0; l < L; l++)
			units[l] += per_ms[l];
		GuestClockCheckpointAt(c, *wall, *cpu, units);
	}
}

/* Quiet: calibrated rate -> guest == wall, no shadow ceiling hits. */
static void test_work_quiet(void)
{
	static GuestClock c;
	init_work(&c);
	uint64_t wall = 0, cpu = 0, units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	const uint64_t per[GUEST_CLOCK_WORK_LANES] = { UNITS_PER_MS, 0, 0, 0 };
	run_work(&c, &wall, &cpu, units, 1000, per, MS);
	CHECK(c.credited_ns - BASE == 1000 * MS);
	CHECK(c.ceiling_hits.load() == 0);
	GuestClockReport rep;
	GuestClockSnapshot(&c, wall, &rep);
	CHECK(rep.mode == GUEST_CLOCK_MODE_WORK);
	CHECK(rep.units[0] == 1000 * UNITS_PER_MS);
	CHECK(rep.units[3] == 0);                     /* counted since arming, not since 0 */
	CHECK(rep.units_total == 1000 * UNITS_PER_MS);
	CHECK(rep.ns_per_unit[0] > 249.99 && rep.ns_per_unit[0] < 250.01);
	CHECK(rep.ratio > 0.999 && rep.ratio < 1.001);
	CHECK(rep.work_s > 0.999 && rep.work_s < 1.001);
	CHECK(rep.lead_max_ms == 0.0);
}

/* Per-lane weights: 1 ms of each lane's work at its own weight -> 1 ms each; a scalar fitted
 * on lane 0 would have paced 100,000 interp instructions as 25 ms. */
static void test_work_lane_weights(void)
{
	static GuestClock c;
	init_work(&c);
	uint64_t wall = 0, cpu = 0, units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	const uint64_t lane0[GUEST_CLOCK_WORK_LANES] = { 4000, 0, 0, 0 };
	const uint64_t lane1[GUEST_CLOCK_WORK_LANES] = { 0, 2000, 0, 0 };
	const uint64_t lane2[GUEST_CLOCK_WORK_LANES] = { 0, 0, 1000, 0 };
	const uint64_t lane3[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 100000 };
	const uint64_t mixed[GUEST_CLOCK_WORK_LANES] = { 1000, 500, 250, 25000 };
	run_work(&c, &wall, &cpu, units, 100, lane0, MS);
	run_work(&c, &wall, &cpu, units, 100, lane1, MS);
	run_work(&c, &wall, &cpu, units, 100, lane2, MS);
	run_work(&c, &wall, &cpu, units, 100, lane3, MS);
	run_work(&c, &wall, &cpu, units, 100, mixed, MS);
	CHECK(c.credited_ns - BASE == 500 * MS);
	CHECK(c.ceiling_hits.load() == 0);
}

/* CPU contention: the thread stays on core (CPU delta == wall, so mode=cpu would credit it
 * all) but retires half the work -> half the guest time. */
static void test_work_half_speed(void)
{
	static GuestClock c;
	init_work(&c);
	uint64_t wall = 0, cpu = 0, units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	const uint64_t half[GUEST_CLOCK_WORK_LANES] = { UNITS_PER_MS / 2, 0, 0, 0 };
	run_work(&c, &wall, &cpu, units, 1000, half, MS);
	CHECK(c.credited_ns - BASE == 500 * MS);
	CHECK(c.ceiling_hits.load() == 0);
	/* The same stimulus against mode=cpu credits the full second: the arm-1 failure. */
	static GuestClock k;
	GuestClockInit(&k, BASE, 0, 0, 0, 0);
	uint64_t w2 = 0, c2 = 0, u2[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0 };
	run_work(&k, &w2, &c2, u2, 1000, half, MS);
	CHECK(k.credited_ns - BASE == 1000 * MS);
}

/* SIGSTOP 50/50: the stop earns 0.  Then the ceiling after a long stop: shadow (default)
 * counts the fast phase but does not clip it; enforced holds it to wall + one slack. */
static void test_work_sigstop(void)
{
	const uint64_t per[GUEST_CLOCK_WORK_LANES] = { UNITS_PER_MS, 0, 0, 0 };
	const uint64_t fast[GUEST_CLOCK_WORK_LANES] = { 3 * UNITS_PER_MS, 0, 0, 0 };
	for (int enforce = 0; enforce < 2; enforce++) {
		static GuestClock c;
		init_work(&c, enforce != 0);
		uint64_t wall = 0, cpu = 0, stop_credit_max = 0;
		uint64_t units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
		for (int cycle = 0; cycle < 10; cycle++) {
			run_work(&c, &wall, &cpu, units, 50, per, MS);
			wall += 50 * MS;                     /* stopped: no units, no CPU */
			const uint64_t before = c.credited_ns;
			GuestClockCheckpointAt(&c, wall, cpu, units);
			if (c.credited_ns - before > stop_credit_max)
				stop_credit_max = c.credited_ns - before;
		}
		CHECK(stop_credit_max == 0);
		CHECK(c.credited_ns - BASE == 500 * MS);
		wall += 1000 * MS;
		GuestClockCheckpointAt(&c, wall, cpu, units);
		const uint64_t before = c.credited_ns;
		run_work(&c, &wall, &cpu, units, 100, fast, MS);
		CHECK(c.ceiling_hits.load() > 0);
		if (enforce) {
			CHECK(c.credited_ns - before <= 100 * MS + GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS);
			CHECK(c.credited_ns - before >= 100 * MS);
			CHECK(c.clipped_ns.load() > 0);
		} else {
			CHECK(c.credited_ns - before == 300 * MS);   /* shadow: counted, not clipped */
			CHECK(c.clipped_ns.load() == 0);
		}
	}
}

/* Nap: no work retired, idle noted -> credited as wall, as mode=cpu. */
static void test_work_nap(void)
{
	static GuestClock c;
	init_work(&c);
	uint64_t wall = 0, units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	for (int i = 0; i < 1000; i++) {
		wall += MS;
		GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, MS);
		GuestClockCheckpointAt(&c, wall, 0, units);
	}
	CHECK(c.credited_ns - BASE == 1000 * MS);
	CHECK(c.work_credit_ns.load() == 0);
	CHECK(c.ceiling_hits.load() == 0);
	/* A SIGSTOP inside a nap slice: the note is capped at the idle ceiling (2 ms). */
	wall += 50 * MS;
	GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, 50 * MS);
	const uint64_t before = c.credited_ns;
	GuestClockCheckpointAt(&c, wall, 0, units);
	CHECK(c.credited_ns - before == GUEST_CLOCK_DEFAULT_IDLE_CEILING_NS);
}

/* The NS_VIRT_TB composition: every slot at one nominal weight, idle NOT credited, naps earn
 * through the warp slot.  Guest ns is then a pure function of the counter. */
static void test_work_nominal_no_idle(void)
{
	static GuestClock c;
	const uint64_t zero[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0, 0 };
	const uint64_t nom[GUEST_CLOCK_WORK_LANES] = { 166251, 166251, 166251, 166251, 166251 };
	GuestClockInit(&c, BASE, 0, 0, 0, 0);
	GuestClockConfigureWork(&c, zero, nom, 0, false, false);
	uint64_t u[GUEST_CLOCK_WORK_LANES] = { 1000, 0, 0, 1000, 0 };
	GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, MS);          /* noted, not credited */
	CHECK(GuestClockCheckpointAt(&c, 10 * MS, 0, u) == BASE + 332502);
	CHECK(c.idle_noted_ns[GUEST_CLOCK_IDLE_NAP].load() == MS);
	u[GUEST_CLOCK_WARP_SLOT] += 100000;                         /* a nap warp of one tick */
	CHECK(GuestClockCheckpointAt(&c, 11 * MS, 0, u) == BASE + 332502 + 16625100);
}

/* The nominal weight matches NS_VIRT_TB's TB rate (#1991: 6,015,000 units == 25e6 TB ticks
 * == 1 s at the defaults) to within its ps rounding. */
static void test_work_nominal_weight(void)
{
	const uint64_t ps = GuestClockNominalPsPerUnit(100000ull, 60150ull);
	CHECK(ps == 166251ull);
	/* 6,015,000 units -> 1 s to within 3 ppm. */
	const uint64_t ns = 6015000ull * ps / 1000ull;
	CHECK(ns > 999997000ull && ns < 1000003000ull);
	CHECK(GuestClockNominalPsPerUnit(1000ull, 60150ull) == 16625104ull);
	CHECK(GuestClockNominalPsPerUnit(0, 60150ull) == 0);
	CHECK(GuestClockNominalPsPerUnit(1000000000000ull, 60150ull) == 0);   /* rounds to 0 */
}

/* Work-based interpolation: owner reads between checkpoints advance by retired work, not by
 * wall; and the next checkpoint credits exactly what the reads already showed. */
static void test_work_interpolation(void)
{
	static GuestClock c;
	init_work(&c);
	uint64_t units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
	/* Wall runs 40 ms with no work (a stopped or starved thread): time stands still. */
	CHECK(GuestClockReadOwnerAt(&c, 40 * MS, units) == BASE);
	/* 1,000 JIT blocks and 20,000 interp instructions: +250 us +200 us, whatever the wall. */
	units[0] += 1000;
	units[3] += 20000;
	CHECK(GuestClockReadOwnerAt(&c, 40 * MS, units) == BASE + 450000);
	CHECK(GuestClockReadOwnerAt(&c, 41 * MS, units) == BASE + 450000);
	units[0] += 4;
	CHECK(GuestClockReadOwnerAt(&c, 41 * MS, units) == BASE + 451000);
	CHECK(GuestClockReadPublished(&c) == BASE + 451000);
	CHECK(GuestClockCheckpointAt(&c, 42 * MS, 0, units) == BASE + 451000);
	CHECK(c.credited_ns == BASE + 451000);
	CHECK(c.interp_capped.load() == 0);
	/* NULL units: no interpolation, still monotonic. */
	CHECK(GuestClockReadOwnerAt(&c, 99 * MS, NULL) == BASE + 451000);
}

/* Ceiling, sustained 3x-fast phase from a quiet start: shadow counts every checkpoint;
 * enforced never exceeds wall + slack.  Plus the fractional carry and a backwards counter. */
static void test_work_ceiling(void)
{
	const uint64_t fast[GUEST_CLOCK_WORK_LANES] = { 3 * UNITS_PER_MS, 0, 0, 0 };
	for (int enforce = 0; enforce < 2; enforce++) {
		static GuestClock c;
		init_work(&c, enforce != 0);
		uint64_t wall = 0, cpu = 0, units[GUEST_CLOCK_WORK_LANES] = { 123, 7, 0, 99 };
		run_work(&c, &wall, &cpu, units, 1000, fast, MS);
		CHECK(c.ceiling_hits.load() > 900);
		GuestClockReport rep;
		GuestClockSnapshot(&c, wall, &rep);
		if (enforce) {
			CHECK(c.credited_ns - BASE <= wall + GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS);
			CHECK(c.credited_ns - BASE >= wall);
			CHECK(rep.lead_max_ms <= 50.0);
		} else {
			CHECK(c.credited_ns - BASE == 3 * wall);
			CHECK(rep.lead_max_ms > 1999.0 && rep.lead_max_ms < 2001.0);
		}
	}
	/* Fractional weights carry their remainder: 0.5 ns x 1 unit x 1000 = 500 ns exactly. */
	static GuestClock f;
	const uint64_t half_ns[GUEST_CLOCK_WORK_LANES] = { 500, 500, 500, 500 };
	const uint64_t zero[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0 };
	GuestClockInit(&f, BASE, 0, 0, 0, 0);
	GuestClockConfigureWork(&f, zero, half_ns, 0, false, true);
	uint64_t w = 0, u[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0 };
	for (int i = 0; i < 1000; i++) {
		w += MS;
		u[i & 3]++;
		GuestClockCheckpointAt(&f, w, 0, u);
	}
	CHECK(f.credited_ns - BASE == 500);
	/* A counter that goes backwards credits nothing and does not wrap. */
	u[0] = 1;
	GuestClockCheckpointAt(&f, w + MS, 0, u);
	CHECK(f.credited_ns - BASE == 500);
}

/* Invariants under an adversarial mix: monotonic reads; enforced, total credit <= wall +
 * slack. */
static void test_work_fuzz(void)
{
	for (int enforce = 0; enforce < 2; enforce++) {
		static GuestClock c;
		const uint64_t zero[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0 };
		GuestClockInit(&c, BASE, 100 * MS, 0, 0, 0);
		GuestClockConfigureWork(&c, zero, PS, 0, enforce != 0, true);
		uint64_t wall = 100 * MS, rng = 0x2545f4914f6cdd1dull, last = 0, wall_hi = wall;
		uint64_t units[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0 };
		for (int i = 0; i < 200000; i++) {
			rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
			const unsigned op = (unsigned)(rng & 7);
			const uint64_t step = (rng >> 8) % (3 * MS);
			if (op == 0 && wall > step) wall -= step / 4;
			else wall += step;
			if (wall > wall_hi) wall_hi = wall;
			const unsigned lane = (unsigned)((rng >> 40) & 3);
			if (op == 1 && units[lane] > 1000) units[lane] -= 1000;
			else units[lane] += (rng >> 24) % (5 * UNITS_PER_MS);
			if (op == 2)
				GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_MMIO, (rng >> 30) % (5 * MS));
			if (op < 5)
				GuestClockCheckpointAt(&c, wall, 0, units);
			const uint64_t r = GuestClockReadOwnerAt(&c, wall, units);
			CHECK(r >= last);
			last = r;
			CHECK(GuestClockReadPublished(&c) == r);
			if (enforce)
				CHECK(c.credited_ns - BASE <=
				      (wall_hi - 100 * MS) + GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS);
			CHECK(c.allowance_ns <= c.ceiling_slack_ns);
			if (failures > 20)
				return;
		}
	}
}

/* ---- mode=clamp (#1938 design (A), revised) ----------------------------------------------
 * Monotonic; quiet host == wall even with long CPU-thread gaps (JIT-compile-like busy gaps and
 * blocked gaps) because the heartbeat kept running; a whole-process freeze (no heartbeat, no
 * owner observation) reaches the guest as at most max_step, whichever thread wakes first;
 * mixed gaps discard only the frozen part; a heartbeat descheduled alone is bounded by the
 * owner's own gap; the published value is consistent across threads; gate off leaves the old
 * path unchanged.  The heartbeat is simulated by calling GuestClockHeartbeat on its schedule.
 * NOT shown: that the glue's thread really wakes every ~0.5 ms on this host (the receipt's
 * hb_beats / hb_max_gap_us are that witness), or where the quiet busy gaps come from. */
static const uint64_t US = 1000ull;
static const uint64_t HBP = GUEST_CLOCK_CLAMP_HB_PERIOD_NS;   /* 0.5 ms */

static void init_clamp(GuestClock *c, uint64_t max_step_ns = 0, uint64_t wall = 0)
{
	GuestClockInit(c, BASE, wall, 0, 0, 0);
	GuestClockConfigureClamp(c, max_step_ns, 0, 0);
}

/* Heartbeat stamps every period in (from, to]. */
static void hb_run(GuestClock *c, uint64_t from, uint64_t to)
{
	for (uint64_t t = from + HBP; t <= to; t += HBP)
		GuestClockHeartbeat(c, t);
}

static void test_clamp_parse(void)
{
	CHECK(GuestClockParseMode("clamp") == GUEST_CLOCK_MODE_CLAMP);
	CHECK(GuestClockParseMode("Clamp") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseMode("clamp ") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseMode("clamp=1") == GUEST_CLOCK_MODE_INVALID);
	CHECK(GuestClockParseMaxStepUs(NULL, 7) == 7);
	CHECK(GuestClockParseMaxStepUs("", 7) == 7);
	CHECK(GuestClockParseMaxStepUs("1000", 7) == 1000000ull);
	CHECK(GuestClockParseMaxStepUs("2000", 7) == 2000000ull);
	CHECK(GuestClockParseMaxStepUs("100", 7) == 100000ull);        /* lower bound */
	CHECK(GuestClockParseMaxStepUs("20000", 7) == 20000000ull);    /* upper bound */
	CHECK(GuestClockParseMaxStepUs("99", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("20001", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("0", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("-1000", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("1000us", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("1.5", 7) == 0);
	CHECK(GuestClockParseMaxStepUs("99999999999999999999999", 7) == 0);
	static GuestClock c;
	init_clamp(&c);
	CHECK(c.mode == GUEST_CLOCK_MODE_CLAMP);
	CHECK(c.clamp_max_step_ns == GUEST_CLOCK_DEFAULT_MAX_STEP_NS);
	CHECK(GUEST_CLOCK_DEFAULT_MAX_STEP_NS == 1000000u);
	CHECK(c.clamp_hb_period_ns == HBP);
	CHECK(c.clamp_hb_threshold_ns == GUEST_CLOCK_CLAMP_HB_THRESHOLD_NS);
	CHECK(GuestClockReadPublished(&c) == BASE);
}

/* The first acceptance's failure, replayed: a quiet host where the CPU thread has a 1.1 s
 * start-up gap, then ~1500 busy/blocked gaps of 2-20 ms among sub-ms reads, while the
 * heartbeat keeps running.  Guest time must equal wall EXACTLY: nothing discarded. */
static void test_clamp_quiet_busy_gaps_credited(void)
{
	static GuestClock c;
	init_clamp(&c, 0, 3 * MS);
	uint64_t wall = 3 * MS, rng = 0x243f6a8885a308d3ull;
	hb_run(&c, wall, wall + 1100 * MS);                  /* start-up: heartbeat alive */
	wall += 1100 * MS;
	GuestClockCheckpoint(&c, wall, 0);
	int busy = 0;
	for (int i = 0; i < 20000; i++) {
		rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
		uint64_t step = 100 * US + (rng >> 11) % (850 * US);
		if ((rng & 15) == 0) {
			step = 2 * MS + (rng >> 20) % (18 * MS);    /* JIT compile / pread */
			busy++;
		}
		hb_run(&c, wall - (wall % HBP), wall + step);    /* heartbeat unaffected */
		wall += step;
		if (i & 1)
			GuestClockCheckpoint(&c, wall, 0);
		else
			GuestClockReadOwner(&c, wall);
	}
	CHECK(busy > 1000);
	CHECK(GuestClockReadPublished(&c) - BASE == wall - 3 * MS);
	CHECK(c.clipped_ns.load() == 0);
	CHECK(c.clamp_clips.load() == 0);
	CHECK(c.fz_count.load() == 0);
	CHECK(c.clamp_busy_gaps.load() == (uint64_t)busy + 1);   /* + the start-up gap */
	CHECK(c.clamp_max_gap_ns.load() == 1100 * MS);
	GuestClockReport rep;
	GuestClockSnapshot(&c, wall, &rep);
	CHECK(rep.ratio > 0.99999 && rep.ratio < 1.00001);
	CHECK(rep.busy_gaps == (uint64_t)busy + 1);
	CHECK(rep.busy_hist[4] == 1);                        /* the 1.1 s gap is >= 100 ms */
}

/* A whole-process 50 ms freeze, owner gap 50.2 ms.  Heartbeat wakes first: it records
 * [last stamp + period, wake) = 49.5 ms frozen, so the guest sees 50.2 - (49.5 - 1) = 1.7 ms.
 * CPU thread wakes first: the heartbeat's open span [stamp + period, now) = 49.7 ms counts
 * (it cannot yet tell the 0.2 ms after SIGCONT from the freeze), so 1.5 ms.  Either way the
 * step is max_step plus < one heartbeat period of unfrozen edge. */
static void test_clamp_process_freeze(void)
{
	for (int order = 0; order < 2; order++) {
		static GuestClock c;
		init_clamp(&c);
		uint64_t wall = 0;
		for (int i = 0; i < 100; i++) {               /* 50 ms quiet */
			wall += 500 * US;
			GuestClockHeartbeat(&c, wall);
			GuestClockReadOwner(&c, wall);
		}
		CHECK(GuestClockReadPublished(&c) == BASE + 50 * MS);
		const uint64_t t0 = wall;
		/* frozen: nothing runs until t0 + 50 ms */
		uint64_t after;
		if (order == 0) {                             /* heartbeat wakes first */
			GuestClockHeartbeat(&c, t0 + 50 * MS);
			after = GuestClockCheckpoint(&c, t0 + 50 * MS + 200 * US, 0);
		} else {                                      /* the CPU thread wakes first */
			after = GuestClockCheckpoint(&c, t0 + 50 * MS + 200 * US, 0);
			GuestClockHeartbeat(&c, t0 + 50 * MS + 300 * US);
		}
		const uint64_t want = order == 0 ? 1700 * US : 1500 * US;
		CHECK(after - (BASE + 50 * MS) == want);
		CHECK(c.clipped_ns.load() == 50200 * US - want);
		CHECK(c.clamp_clips.load() == 1);
		/* The heartbeat's late record must not be charged again to the next owner gap. */
		wall = t0 + 50 * MS + 200 * US;
		for (int i = 0; i < 20; i++) {
			wall += 500 * US;
			GuestClockHeartbeat(&c, wall);
			GuestClockReadOwner(&c, wall);
		}
		CHECK(GuestClockReadPublished(&c) == BASE + 50 * MS + want + 10 * MS);
		CHECK(c.clamp_clips.load() == 1);
		CHECK(c.fz_count.load() == 1);
	}
	/* A 50/50 duty cycle: each 50 ms freeze earns ~1.5 ms, each 50 ms run earns 50 ms, and no
	 * single observation ever advances by more than max_step + the unfrozen edge. */
	static GuestClock d;
	init_clamp(&d);
	uint64_t wall = 0, last = BASE, max_step_seen = 0;
	for (int cyc = 0; cyc < 20; cyc++) {
		for (int i = 0; i < 100; i++) {
			wall += 500 * US;
			GuestClockHeartbeat(&d, wall);
			const uint64_t v = GuestClockReadOwner(&d, wall);
			last = v;
		}
		wall += 50 * MS;
		const uint64_t v = GuestClockCheckpoint(&d, wall, 0);
		if (v - last > max_step_seen)
			max_step_seen = v - last;
		last = v;
		GuestClockHeartbeat(&d, wall + 100 * US);
	}
	CHECK(max_step_seen == 1500 * US);            /* 1 ms max_step + the 0.5 ms period edge */
	CHECK(d.clamp_clips.load() == 20);
	CHECK(GuestClockReadPublished(&d) - BASE == 20 * (50 * MS + 1500 * US));
	/* A custom max_step (2 ms) bounds the same freeze at 2 ms + the edge. */
	static GuestClock e;
	init_clamp(&e, 2 * MS);
	GuestClockHeartbeat(&e, 50 * MS);
	CHECK(GuestClockCheckpoint(&e, 50 * MS, 0) == BASE + 2500 * US);
}

/* Mixed: a 30 ms CPU-thread gap (busy compiling) during which the whole process was frozen for
 * 20 ms in the middle.  Only the frozen part beyond max_step is discarded. */
static void test_clamp_mixed(void)
{
	static GuestClock c;
	init_clamp(&c);
	GuestClockCheckpoint(&c, 1 * MS, 0);
	hb_run(&c, 0, 6 * MS);                       /* heartbeat alive to 6 ms */
	GuestClockHeartbeat(&c, 26 * MS);            /* frozen 6..26: records [6.5, 26) */
	hb_run(&c, 26 * MS, 31 * MS);
	const uint64_t v = GuestClockCheckpoint(&c, 31 * MS, 0);
	/* gap 30 ms, H = 19.5 ms, discard 18.5 ms -> 11.5 ms */
	CHECK(v - (BASE + MS) == 11500 * US);
	CHECK(c.clipped_ns.load() == 18500 * US);
	CHECK(c.clamp_busy_gaps.load() == 0);
	/* A freeze wholly between two observations that are each < max_step apart cannot exist;
	 * a freeze of 1.5 ms (below the 2 ms threshold) is not detected: credited in full. */
	hb_run(&c, 31 * MS, 40 * MS);
	GuestClockCheckpoint(&c, 40 * MS, 0);
	GuestClockHeartbeat(&c, 41500 * US);        /* 1.5 ms heartbeat gap: not a freeze */
	CHECK(GuestClockCheckpoint(&c, 41600 * US, 0) - GuestClockReadPublished(&c) == 0);
	CHECK(c.fz_count.load() == 1);
}

/* The residual risk: the heartbeat descheduled ALONE for 10 ms.  (a) While the owner observes
 * every 0.5 ms, nothing is discarded (each gap <= max_step is never examined).  (b) If the
 * owner is itself inside a 4 ms busy gap at that moment, the discard is bounded by that gap:
 * at most gap - max_step. */
static void test_clamp_heartbeat_alone(void)
{
	static GuestClock c;
	init_clamp(&c);
	uint64_t wall = 0;
	for (int i = 0; i < 20; i++) {                /* heartbeat silent 0..10 ms */
		wall += 500 * US;
		GuestClockReadOwner(&c, wall);
	}
	GuestClockHeartbeat(&c, wall);                /* records [0.5, 10) as "frozen" */
	CHECK(GuestClockReadPublished(&c) == BASE + 10 * MS);
	CHECK(c.clamp_clips.load() == 0);
	CHECK(c.fz_count.load() == 1);
	static GuestClock d;
	init_clamp(&d);
	const uint64_t v1 = GuestClockCheckpoint(&d, 6 * MS, 0);   /* heartbeat silent since 0 */
	CHECK(v1 - BASE == 1500 * US);                /* H = [0.5, 6) = 5.5 ms, drop 4.5 */
	const uint64_t v2 = GuestClockCheckpoint(&d, 10 * MS, 0);
	CHECK(v2 - v1 == 1 * MS);                     /* H = the whole 4 ms gap: never below max_step */
}

/* The race the load order guards: the owner sees a stale stamp but a span recorded after it
 * (the heartbeat recorded [0.5, 20) and its stamp store is not yet visible).  The open span must
 * start no earlier than that span's end, so the freeze is counted once: gap 30 ms, recorded
 * 19.5 + open [20, 30) 10 = 29.5 frozen, credit 30 - 28.5 = 1.5 ms (a double count would drop
 * the whole gap and then some, clamped at H <= gap -> 1 ms). */
static void test_clamp_no_double_count(void)
{
	static GuestClock c;
	init_clamp(&c);
	GuestClockHeartbeat(&c, 20 * MS);                         /* records [0.5, 20) */
	c.hb_last_ns.store(0, std::memory_order_relaxed);          /* the stale-stamp view */
	CHECK(GuestClockCheckpoint(&c, 30 * MS, 0) - BASE == 1500 * US);
	CHECK(c.clipped_ns.load() == 28500 * US);
}

/* Monotonic and bounded under an adversarial sequence: random gaps, random heartbeat freezes,
 * backwards wall readings.  Every step is <= the wall that passed and >= min(gap, max_step). */
static void test_clamp_fuzz(void)
{
	static GuestClock c;
	init_clamp(&c, 0, 100 * MS);
	uint64_t wall = 100 * MS, hb = 100 * MS, rng = 0x13198a2e03707344ull, last = BASE;
	uint64_t high_wall = wall;
	for (int i = 0; i < 200000; i++) {
		rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
		const unsigned op = (unsigned)(rng & 15);
		uint64_t step = (rng >> 8) % (3 * MS);
		if (op == 0)
			step = 20 * MS + (rng >> 20) % (200 * MS);
		if (op == 1 && wall > step)
			wall -= step / 4;                                /* a backwards reading */
		else
			wall += step;
		/* the heartbeat either keeps up (most of the time) or skips (a freeze) */
		if (op != 0 && op != 2)
			while (hb + HBP <= wall) {
				hb += HBP;
				GuestClockHeartbeat(&c, hb);
			}
		else if (op == 2 && wall > hb) {
			hb = wall;
			GuestClockHeartbeat(&c, hb);
		}
		const uint64_t prev_wall = high_wall;
		if (wall > high_wall)
			high_wall = wall;
		const uint64_t v = (op & 4) ? GuestClockCheckpoint(&c, wall, 0)
		                            : GuestClockReadOwner(&c, wall);
		const uint64_t g = high_wall - prev_wall;
		CHECK(v >= last);
		CHECK(v - last <= g);
		CHECK(v - last >= (g < c.clamp_max_step_ns ? g : c.clamp_max_step_ns));
		CHECK(GuestClockReadPublished(&c) == v);
		last = v;
		if (failures > 20)
			return;
	}
	CHECK(c.clamp_clips.load() > 0);
	CHECK(c.clamp_busy_gaps.load() > 0);
}

/* Cross-thread: a real heartbeat thread and a reader thread run while the owner observes.
 * The reader sees only published values -- monotonic, and the final value is the owner's. */
static void test_clamp_cross_thread(void)
{
	static GuestClock c;
	init_clamp(&c);
	static std::atomic<uint64_t> owner_wall(0), owner_high(BASE);
	static std::atomic<bool> stop(false);
	static std::atomic<int> reader_bad(0);
	static std::atomic<uint64_t> reads(0);
	static std::atomic<uint64_t> heart_wall(0), reader_high(0);
	std::thread heart([] {
		uint64_t last = 0;
		while (!stop.load(std::memory_order_acquire)) {
			const uint64_t w = owner_wall.load(std::memory_order_acquire);
			if (w > last) {
				GuestClockHeartbeat(&c, w);
				last = w;
				heart_wall.store(w, std::memory_order_release);
			}
		}
	});
	std::thread reader([] {
		uint64_t last = 0;
		while (!stop.load(std::memory_order_acquire)) {
			const uint64_t p = GuestClockReadPublished(&c);
			if (p < last)
				reader_bad.fetch_add(1);
			last = p;
			reads.fetch_add(1, std::memory_order_relaxed);
			reader_high.store(p, std::memory_order_release);
		}
	});
	uint64_t wall = 0;
	for (int i = 0; i < 200000; i++) {
		wall += (i % 1000 == 999) ? 50 * MS : 300 * US;
		owner_wall.store(wall, std::memory_order_release);
		const uint64_t v = (i % 3) ? GuestClockReadOwner(&c, wall)
		                           : GuestClockCheckpoint(&c, wall, 0);
		owner_high.store(v, std::memory_order_release);
		if (i == 99999) {
			/* Thread creation does not guarantee scheduling before stop.  Require a
			 * completed heartbeat and a read of this midpoint's publication, then
			 * continue owner work: a startup-only sample cannot satisfy this window.
			 * This proves participation, not heartbeat cadence or host-load causality.
			 * Bound a broken witness so it fails rather than hanging the suite. */
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while ((heart_wall.load(std::memory_order_acquire) < wall ||
			        reader_high.load(std::memory_order_acquire) < v) &&
			       std::chrono::steady_clock::now() < deadline)
				std::this_thread::yield();
			CHECK(heart_wall.load(std::memory_order_acquire) >= wall);
			CHECK(reader_high.load(std::memory_order_acquire) >= v);
		}
	}
	stop.store(true, std::memory_order_release);
	heart.join();
	reader.join();
	CHECK(reader_bad.load() == 0);
	CHECK(reads.load() > 0);
	CHECK(GuestClockReadPublished(&c) == owner_high.load());
	/* Whatever the race with the heartbeat decided, guest time never exceeds wall and never
	 * falls below max_step per 50 ms gap. */
	CHECK(GuestClockReadPublished(&c) - BASE <= wall);
	CHECK(GuestClockReadPublished(&c) - BASE >= wall - 200 * 49 * MS);
}

/* Gate off: the parse maps unset/off to the host clock (the glue then injects
 * vclk_host_now_ns unchanged), and mode=cpu -- the default mode after GuestClockInit, which
 * the clamp branch sits beside -- still follows its reference rule exactly: per checkpoint
 * credit = min(cpu delta + drained idle, wall delta), reads = credited + min(since, cap),
 * monotonic.  A replay against an independent model catches any leak of clamp state into it. */
static void test_clamp_gate_off_cpu_unchanged(void)
{
	CHECK(GuestClockParseMode(NULL) == GUEST_CLOCK_MODE_HOST);
	CHECK(GuestClockParseMode("off") == GUEST_CLOCK_MODE_HOST);
	static GuestClock c;
	init(&c, 0, 0);
	CHECK(c.mode == GUEST_CLOCK_MODE_CPU);
	CHECK(c.clamp_max_step_ns == 0);
	uint64_t wall = 0, cpu = 0, rng = 0xa4093822299f31d0ull;
	uint64_t m_cred = BASE, m_last = BASE, m_wall = 0, m_cpu = 0, m_idle = 0;
	for (int i = 0; i < 100000; i++) {
		rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
		wall += (rng >> 8) % (4 * MS);
		cpu += (rng >> 24) % (3 * MS);
		if ((rng & 7) == 3)
			m_idle += GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, (rng >> 40) % (3 * MS));
		if (rng & 1) {
			const uint64_t dw = wall - m_wall, dc = cpu - m_cpu, work = dc + m_idle;
			m_cred += work < dw ? work : dw;
			m_wall = wall; m_cpu = cpu; m_idle = 0;
			const uint64_t exp = m_cred > m_last ? m_cred : m_last;
			CHECK(GuestClockCheckpoint(&c, wall, cpu) == exp);
		} else {
			uint64_t since = wall - m_wall;
			if (since > GUEST_CLOCK_DEFAULT_INTERP_CAP_NS)
				since = GUEST_CLOCK_DEFAULT_INTERP_CAP_NS;
			uint64_t exp = m_cred + since;
			if (exp < m_last)
				exp = m_last;
			m_last = exp;
			CHECK(GuestClockReadOwner(&c, wall) == exp);
		}
		if (failures > 20)
			return;
	}
	CHECK(c.clamp_observations.load() == 0);
	CHECK(c.clamp_clips.load() == 0);
}

static void test_suspend_resume_clamp_cpu_work(void)
{
	/* mode=clamp: 10s host sleep produces zero jump, zero clamp_clips, zero busy gaps, and resumes 1:1. */
	{
		static GuestClock c;
		init_clamp(&c);
		uint64_t wall = 0;
		for (int i = 0; i < 20; i++) {
			wall += 500 * US;
			GuestClockHeartbeat(&c, wall);
			GuestClockReadOwner(&c, wall);
		}
		CHECK(GuestClockReadPublished(&c) == BASE + 10 * MS);
		GuestClockSuspendBegin(&c, wall, 0, NULL);
		/* Simulate heartbeat ticking (or stopped during lid sleep) over 10s. */
		GuestClockHeartbeat(&c, wall + 5000 * MS);
		wall += 10000 * MS;
		GuestClockSuspendEnd(&c, wall, 0, NULL);
		CHECK(GuestClockReadPublished(&c) == BASE + 10 * MS);
		CHECK(c.clamp_clips.load() == 0);
		CHECK(c.clipped_ns.load() == 0);
		CHECK(c.clamp_busy_gaps.load() == 0);
		CHECK(c.fz_count.load() == 0);
		/* Post-wake 1:1 advance whether CPU or heartbeat wakes first. */
		wall += 500 * US;
		CHECK(GuestClockReadOwner(&c, wall) == BASE + 10 * MS + 500 * US);
		GuestClockHeartbeat(&c, wall + 100 * US);
		wall += 500 * US;
		CHECK(GuestClockCheckpoint(&c, wall, 0) == BASE + 11 * MS);
		CHECK(c.clamp_clips.load() == 0);
		CHECK(c.clipped_ns.load() == 0);
		CHECK(c.clamp_busy_gaps.load() == 0);
	}
	/* mode=cpu: 10s host sleep does not credit or clip wall/cpu deltas. */
	{
		static GuestClock c;
		init(&c, 0, 0);
		GuestClockCheckpoint(&c, 20 * MS, 10 * MS);
		GuestClockSuspendBegin(&c, 20 * MS, 10 * MS, NULL);
		GuestClockNoteIdle(&c, GUEST_CLOCK_IDLE_NAP, 5 * MS);
		GuestClockSuspendEnd(&c, 10020 * MS, 20 * MS, NULL);
		CHECK(GuestClockReadPublished(&c) == BASE + 10 * MS);
		CHECK(GuestClockCheckpoint(&c, 10025 * MS, 25 * MS) == BASE + 15 * MS);
	}
	/* mode=work: re-anchors wall and work units cleanly. */
	{
		static GuestClock c;
		uint64_t base_u[GUEST_CLOCK_WORK_LANES] = {0};
		uint64_t ps[GUEST_CLOCK_WORK_LANES] = {1000000000ULL, 0, 0, 0, 0}; /* 1 ms per unit in ps */
		GuestClockInit(&c, BASE, 0, 0, 0, 0);
		GuestClockConfigureWork(&c, base_u, ps, 50 * MS, false, true);
		uint64_t u[GUEST_CLOCK_WORK_LANES] = {10, 0, 0, 0, 0};
		CHECK(GuestClockCheckpointAt(&c, 10 * MS, 0, u) == BASE + 10 * MS);
		GuestClockSuspendBegin(&c, 10 * MS, 0, u);
		u[0] = 25;
		GuestClockSuspendEnd(&c, 10010 * MS, 0, u);
		CHECK(GuestClockReadPublished(&c) == BASE + 10 * MS);
		u[0] = 30;
		CHECK(GuestClockCheckpointAt(&c, 10015 * MS, 0, u) == BASE + 15 * MS);
	}
}

static void test_clamp_idle_relax_and_heartbeat(void)
{
	/* 1. Single-threaded contract: idle extrapolation, monotonic published reads,
	 *    zero false freeze clips on wake, and SIGSTOP oversleep clamping. */
	{
		static GuestClock c;
		const uint64_t US = 1000ull;
		uint64_t wall = 0;
		GuestClockInit(&c, BASE, wall, 0, 0, 0);
		GuestClockConfigureClamp(&c, 1 * MS, 500 * US, 2 * MS);
		for (int i = 0; i < 4; i++) {
			wall += 500 * US;
			GuestClockHeartbeat(&c, wall);
		}
		CHECK(GuestClockReadOwner(&c, wall) == BASE + 2 * MS);

		/* Enter bounded 20 ms nap: non-owner reads advance smoothly up to cap. */
		GuestClockIdleBegin(&c, wall, 20 * MS);
		CHECK(GuestClockIsIdle(&c));
		CHECK(GuestClockReadPublishedAt(&c, wall + 5 * MS) == BASE + 7 * MS);
		CHECK(GuestClockReadPublishedAt(&c, wall + 12 * MS) == BASE + 14 * MS);
		/* Extrapolation caps at wall + max_sleep_ns (20 ms) so a SIGSTOP never leaks. */
		CHECK(GuestClockReadPublishedAt(&c, wall + 80 * MS) == BASE + 22 * MS);
		/* Heartbeat call arriving while idle records no freeze. */
		GuestClockHeartbeat(&c, wall + 15 * MS);
		CHECK(c.fz_count.load() == 0);

		/* Normal wake at +16 ms (within 20 ms cap): credits full 16 ms, stays >= 22 ms floor. */
		wall += 16 * MS;
		const uint64_t end1 = GuestClockIdleEnd(&c, wall);
		CHECK(!GuestClockIsIdle(&c));
		CHECK(end1 >= BASE + 22 * MS);
		CHECK(c.clamp_clips.load() == 0);
		CHECK(c.fz_count.load() == 0);

		/* Next heartbeat at +500 us after wake: anchored at idle_resume_wall_ns, zero false freeze. */
		GuestClockHeartbeat(&c, wall + 500 * US);
		CHECK(c.fz_count.load() == 0);
		CHECK(c.hb_max_gap_ns.load() <= 500 * US);

		/* Normal 10 ms nap (without prior overshoot read) credits exact 10 ms. */
		GuestClockInit(&c, BASE, 0, 0, 0, 0);
		GuestClockConfigureClamp(&c, 1 * MS, 500 * US, 2 * MS);
		GuestClockIdleBegin(&c, 1 * MS, 15 * MS);
		CHECK(GuestClockReadPublishedAt(&c, 11 * MS) == BASE + 11 * MS);
		CHECK(GuestClockIdleEnd(&c, 12 * MS) == BASE + 12 * MS);
		CHECK(c.clamp_clips.load() == 0);
		GuestClockHeartbeat(&c, 12 * MS + 500 * US);
		CHECK(c.fz_count.load() == 0);

		/* Oversleep > clamp_hb_threshold_ns (50 ms SIGSTOP during 10 ms nap): clamped to max_step. */
		GuestClockIdleBegin(&c, 13 * MS, 10 * MS);
		CHECK(GuestClockReadPublishedAt(&c, 18 * MS) == BASE + 18 * MS);
		/* Wake at 13 + 10 + 50 = 73 ms -> oversleep 50 ms clipped to 1 ms -> +11 ms total. */
		CHECK(GuestClockIdleEnd(&c, 73 * MS) == BASE + 24 * MS);
		CHECK(c.clamp_clips.load() == 1);
		CHECK(c.clipped_ns.load() == 49 * MS);
		/* Post-wake active read stays monotonic and does not double-clip. */
		GuestClockHeartbeat(&c, 73 * MS + 500 * US);
		CHECK(GuestClockReadOwner(&c, 74 * MS) == BASE + 25 * MS);
		CHECK(c.clamp_clips.load() == 1);
	}

	/* 2. Threaded heartbeat park + immediate wakeup + zero shutdown deadlock
	 *    using the exact Dekker seq_cst condvar protocol from gclk_heartbeat_main. */
	{
		static GuestClock c;
		GuestClockInit(&c, BASE, 0, 0, 0, 0);
		GuestClockConfigureClamp(&c, 1 * MS, 500000ull, 2 * MS);

		std::mutex mtx;
		std::condition_variable cv;
		std::atomic<bool> parked{false};
		std::atomic<bool> quit{false};
		std::atomic<uint64_t> wall_clock{0};
		std::atomic<uint64_t> wakes_seen{0};

		std::thread hb([&]() {
			while (!quit.load(std::memory_order_acquire)) {
				if (GuestClockIsIdle(&c)) {
					std::unique_lock<std::mutex> lk(mtx);
					parked.store(true, std::memory_order_seq_cst);
					bool counted = false;
					while (GuestClockIsIdle(&c) && !quit.load(std::memory_order_acquire)) {
						if (!counted) {
							c.idle_relax_parks.fetch_add(1, std::memory_order_relaxed);
							counted = true;
						}
						cv.wait(lk);
					}
					parked.store(false, std::memory_order_relaxed);
					if (counted && !quit.load(std::memory_order_acquire))
						wakes_seen.fetch_add(1, std::memory_order_relaxed);
					continue;
				}
				std::this_thread::sleep_for(std::chrono::microseconds(200));
				if (quit.load(std::memory_order_acquire) || GuestClockIsIdle(&c))
					continue;
				GuestClockHeartbeat(&c, wall_clock.fetch_add(500000ull, std::memory_order_relaxed) + 500000ull);
			}
		});

		/* Exercise 5 park/immediate-wake cycles. */
		for (int round = 0; round < 5; round++) {
			const uint64_t t0 = wall_clock.fetch_add(500000ull, std::memory_order_relaxed) + 500000ull;
			const uint64_t parks_before = c.idle_relax_parks.load(std::memory_order_relaxed);
			GuestClockIdleBegin(&c, t0, 20 * MS);
			auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
			while (c.idle_relax_parks.load(std::memory_order_relaxed) == parks_before &&
			       std::chrono::steady_clock::now() < deadline) {
				std::this_thread::sleep_for(std::chrono::microseconds(200));
			}
			CHECK(c.idle_relax_parks.load(std::memory_order_relaxed) > parks_before);

			const uint64_t t1 = wall_clock.fetch_add(15 * MS, std::memory_order_relaxed) + 15 * MS;
			GuestClockIdleEnd(&c, t1);
			if (parked.load(std::memory_order_seq_cst)) {
				std::lock_guard<std::mutex> lk(mtx);
				cv.notify_one();
			}
			deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
			while (wakes_seen.load(std::memory_order_relaxed) < (uint64_t)(round + 1) &&
			       std::chrono::steady_clock::now() < deadline) {
				std::this_thread::sleep_for(std::chrono::microseconds(200));
			}
			CHECK(wakes_seen.load(std::memory_order_relaxed) >= (uint64_t)(round + 1));
		}

		/* Park one final time and verify shutdown broadcast exits with zero deadlock. */
		const uint64_t t_final = wall_clock.fetch_add(500000ull, std::memory_order_relaxed) + 500000ull;
		const uint64_t parks_final = c.idle_relax_parks.load(std::memory_order_relaxed);
		GuestClockIdleBegin(&c, t_final, 20 * MS);
		auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
		while (c.idle_relax_parks.load(std::memory_order_relaxed) == parks_final &&
		       std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
		{
			std::lock_guard<std::mutex> lk(mtx);
			quit.store(true, std::memory_order_release);
			cv.notify_all();
		}
		hb.join();
		GuestClockIdleEnd(&c, t_final + 5 * MS);
		CHECK(c.idle_relax_entries.load() == 6);
		CHECK(c.idle_relax_parks.load() >= 6);
		CHECK(c.fz_count.load() == 0);
	}

	/* 3. ARM64 seqlock tear-freedom & strict cross-thread monotonicity across
	 *    rapid GuestClockIdleBegin / GuestClockIdleEnd epochs. */
	{
		static GuestClock c;
		GuestClockInit(&c, BASE, 0, 0, 0, 0);
		GuestClockConfigureClamp(&c, 1 * MS, 500000ull, 2 * MS);
		std::atomic<bool> stop{false};
		std::atomic<uint64_t> cur_wall{0};
		std::atomic<uint64_t> bad_mono{0};
		std::atomic<uint64_t> bad_bound{0};

		std::thread reader([&]() {
			uint64_t prev = GuestClockReadPublished(&c);
			while (!stop.load(std::memory_order_acquire)) {
				const uint64_t w = cur_wall.load(std::memory_order_acquire);
				const uint64_t v = GuestClockReadPublishedAt(&c, w);
				const uint64_t w_after = cur_wall.load(std::memory_order_acquire);
				if (v < prev)
					bad_mono.fetch_add(1, std::memory_order_relaxed);
				/* Guest time can never exceed BASE + live wall_after. */
				if (v > BASE + w_after)
					bad_bound.fetch_add(1, std::memory_order_relaxed);
				prev = v;
			}
		});

		uint64_t wall = 0;
		for (int i = 0; i < 5000; i++) {
			wall += 1 * MS;
			cur_wall.store(wall, std::memory_order_release);
			GuestClockIdleBegin(&c, wall, 10 * MS);
			wall += 5 * MS;
			cur_wall.store(wall, std::memory_order_release);
			GuestClockIdleEnd(&c, wall);
		}
		stop.store(true, std::memory_order_release);
		reader.join();
		CHECK(bad_mono.load() == 0);
		CHECK(bad_bound.load() == 0);
	}
}

int main(void)
{
	test_parse();
	test_defaults_and_start();
	test_credit_is_min();
	test_interpolation_cap();
	test_publish_is_max();
	test_idle_credit_ceiling();
	test_simulated_sigstop();
	test_quiet_ratio();
	test_monotonic_fuzz();
	test_cross_thread();
	test_work_parse();
	test_work_quiet();
	test_work_lane_weights();
	test_work_half_speed();
	test_work_sigstop();
	test_work_nap();
	test_work_interpolation();
	test_work_nominal_no_idle();
	test_work_nominal_weight();
	test_work_ceiling();
	test_work_fuzz();
	test_clamp_parse();
	test_clamp_quiet_busy_gaps_credited();
	test_clamp_process_freeze();
	test_clamp_mixed();
	test_clamp_heartbeat_alone();
	test_clamp_no_double_count();
	test_clamp_fuzz();
	test_clamp_cross_thread();
	test_clamp_gate_off_cpu_unchanged();
	test_suspend_resume_clamp_cpu_work();
	test_clamp_idle_relax_and_heartbeat();
	if (failures) {
		fprintf(stderr, "test_guest_clock: %d FAILURE(S)\n", failures);
		return 1;
	}
	printf("test_guest_clock: all tests passed\n");
	return 0;
}
