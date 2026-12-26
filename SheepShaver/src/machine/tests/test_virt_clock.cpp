/* Standalone unit test for virt_clock.cpp. Simulates the check_work DEC deadline
 * math (SPIKE-S3 §2.4) as the consumer contract. Build: make -C SheepShaver/src/machine test */
#include "virt_clock.h"
#include "ns_virt_tick.h"   /* #1950 increment 2 work->TB helpers */
#include <assert.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static uint64_t fake_ns = 0;
static uint64_t fake_now(void *) { return fake_ns; }

static uint64_t armed_ns; static uint32_t armed_gen; static int arm_calls = 0;
static void fake_arm(void *, uint64_t ns, uint32_t gen) { armed_ns = ns; armed_gen = gen; arm_calls++; }

/* #1950 increment 2 (NS_VIRT_TB=icount): the work timebase.  WHY these checks: the switch
 * only removes the DEC_READ divergence #1938 scored at record 188,697 if (a) TB/DEC are a pure
 * function of the work counter, never of now_ns; (b) the DEC deadline handed to the CPU thread
 * and the lazy read-side expiry are the SAME predicate at every work value, so which of the two
 * latches first can never depend on host timing; (c) the host one-shot is not armed; (d) TB is
 * monotone and starts at a deterministic origin; (e) a late switch is refused.  These say
 * nothing about whether the emulator's lanes advance the counter, or whether the CPU-thread
 * poll takes the deadline: the boot-log [VIRT-TB] lines are the in-band receipts for that. */
static uint64_t work_arm_deadline; static uint32_t work_arm_gen; static int work_arm_calls = 0;
static void fake_work_arm(void *, uint64_t w, uint32_t gen)
{
	work_arm_deadline = w; work_arm_gen = gen; work_arm_calls++;
}

static void test_work_timebase(void)
{
	/* Default rate: 25 MHz and 100,000 units per tick -> num/den = 25e9 / 6.015e9. */
	uint64_t num = 0, den = 0;
	CHECK(ns_virt_tb_rate(25000000ull, 100000ull, &num, &den));
	CHECK(num == 25000000000ull && den == 6015000000ull);
	CHECK(!ns_virt_tb_rate(0, 100000ull, &num, &den));

	uint64_t work = 0;
	VirtClock w;
	fake_ns = 123456789ull;                    // host time must NOT show up in TB
	VirtClockInit(&w, 25000000u, fake_now, 0);
	w.on_dec_write = fake_arm;
	CHECK(VirtClockUseWorkTimebase(&w, &work, num, den, fake_work_arm));
	CHECK(VirtClockWorkTimebase(&w));
	/* (d) origin 0, and one nominal second of work = exactly TimebaseSpeed TB ticks. */
	CHECK(VirtClockTB(&w) == 0);
	work = 6015000ull;                         // 60.15 ticks x 100,000 units
	CHECK(VirtClockTB(&w) == 25000000ull);
	/* (a) host time moving changes nothing. */
	fake_ns += 999999999ull;
	CHECK(VirtClockTB(&w) == 25000000ull);
	/* floor: 1 unit = 4.156 ticks -> 4; 2 units -> 8 (8.31). */
	work = 1; CHECK(VirtClockTB(&w) == 4);
	work = 2; CHECK(VirtClockTB(&w) == 8);
	/* (d) monotone over a sweep. */
	{
		uint64_t prev = 0; bool mono = true;
		for (work = 0; work < 20000; work += 7) {
			const uint64_t t = VirtClockTB(&w);
			if (t < prev) mono = false;
			prev = t;
		}
		CHECK(mono);
	}

	/* (b)(c) DEC write -> work deadline; host one-shot untouched. */
	work = 1000;
	const int host_arms_before = arm_calls;
	VirtClockWriteDEC(&w, 0x1806);             // the Trampoline spin's #188157 value
	CHECK(arm_calls == host_arms_before);      // (c) no host one-shot
	CHECK(work_arm_calls == 1);
	const uint64_t set_tb = ns_virt_tb_from_work(1000, num, den);
	CHECK(work_arm_deadline == ns_virt_tb_work_deadline(set_tb + 0x1806 + 1, num, den));
	CHECK(work_arm_deadline > 1000);           // strictly ahead of the writer's own work
	/* The deadline is the FIRST work value at which a lazy read latches: one unit before,
	 * no latch; at it, latch.  Probe on copies so each probe starts unlatched. */
	{
		VirtClock before = w, at = w;
		work = work_arm_deadline - 1;
		(void)VirtClockReadDEC(&before);
		CHECK(!VirtClockDECPending(&before));
		work = work_arm_deadline;
		const uint32_t d = VirtClockReadDEC(&at);
		CHECK(VirtClockDECPending(&at));
		CHECK((d & 0x80000000u) != 0);         // counted through zero
	}
	/* Same agreement across many write points and values (the predicate, not one case). */
	{
		bool agree = true;
		const uint32_t vals[] = { 0u, 1u, 3u, 4u, 5u, 0x1806u, 0x7fffu, 0x40000u };
		for (uint64_t start = 0; start < 60; start += 13) {
			for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
				VirtClock p;
				uint64_t pw = start;
				VirtClockInit(&p, 25000000u, fake_now, 0);
				(void)VirtClockUseWorkTimebase(&p, &pw, num, den, fake_work_arm);
				VirtClockWriteDEC(&p, vals[i]);
				const uint64_t dl = work_arm_deadline;
				VirtClock q = p;
				pw = dl - 1; (void)VirtClockReadDEC(&p);
				if (VirtClockDECPending(&p)) agree = false;
				pw = dl;     (void)VirtClockReadDEC(&q);
				if (!VirtClockDECPending(&q)) agree = false;
			}
		}
		CHECK(agree);
	}
	/* DEC counts on the RAW TB: a guest mttbl between mtdec and expiry does not move it. */
	{
		work = 5000;
		VirtClockWriteDEC(&w, 100);
		const uint64_t dl = work_arm_deadline;
		VirtClockWriteTBL(&w, 0);              // guest zeroes TBL
		VirtClockWriteTBU(&w, 0);
		CHECK(VirtClockTB(&w) == 0);           // TB itself did move (offset)
		VirtClock before = w, at = w;
		work = dl - 1; (void)VirtClockReadDEC(&before);
		CHECK(!VirtClockDECPending(&before));
		work = dl;     (void)VirtClockReadDEC(&at);
		CHECK(VirtClockDECPending(&at));
		/* The work-timebase expiry path: the CPU-thread poll calls VirtClockDECExpire(gen). */
		VirtClock e = w;
		CHECK(VirtClockDECExpire(&e, work_arm_gen));
		CHECK(VirtClockDECPending(&e));
		CHECK(!VirtClockDECExpire(&e, work_arm_gen));   // one-shot: second take no-ops
	}
	/* NK-supervisor suppression applies to the work deadline as to the host one-shot. */
	{
		const int calls = work_arm_calls;
		VirtClockSuppressHostDEC(true);
		VirtClockWriteDEC(&w, 50);
		VirtClockSuppressHostDEC(false);
		CHECK(work_arm_calls == calls);
	}

	/* (e) a switch after the clock was observed is refused and changes nothing. */
	{
		VirtClock late;
		uint64_t lw = 0;
		VirtClockInit(&late, 25000000u, fake_now, 0);
		(void)VirtClockTB(&late);
		CHECK(!VirtClockUseWorkTimebase(&late, &lw, num, den, fake_work_arm));
		CHECK(!VirtClockWorkTimebase(&late));
		VirtClock late2;
		VirtClockInit(&late2, 25000000u, fake_now, 0);
		(void)VirtClockReadDEC(&late2);
		CHECK(!VirtClockUseWorkTimebase(&late2, &lw, num, den, fake_work_arm));
		VirtClock bad;
		VirtClockInit(&bad, 25000000u, fake_now, 0);
		CHECK(!VirtClockUseWorkTimebase(&bad, NULL, num, den, fake_work_arm));
		CHECK(!VirtClockUseWorkTimebase(&bad, &lw, 0, den, fake_work_arm));
	}
	VirtClockDumpStats(&w, stdout);
	fake_ns = 0;
}

/* #205: force a carry on either side of TBL. Model the guest's upper/lower/
 * upper retry protocol against the real clock, using one sample for a paired
 * triple and separate samples otherwise. This checks clock and consumer
 * arithmetic only. run-mftb-isync-jit.py checks native code generation. */
enum class Rollover { reached, torn, wrong_retries, timeout };

static Rollover rollover_delay(uint32_t initial_low, bool paired, bool stale_upper)
{
	VirtClock clock;
	fake_ns = 0;
	VirtClockInit(&clock, 25000000u, fake_now, 0);
	VirtClockWriteTBU(&clock, 0x12345678u);
	VirtClockWriteTBL(&clock, initial_low);
	const uint64_t start = (0x12345678ull << 32) | initial_low;
	const uint64_t target = 0x1234567900000003ull;
	unsigned ticks = 0;
	auto sample = [&]() {
		fake_ns = 40ull * ticks++; // Exactly one tick per independent read.
		return VirtClockTB(&clock);
	};
	unsigned retries = 0;
	for (unsigned attempt = 0; attempt < 8; ++attempt) {
		const uint64_t first = sample();
		const uint32_t high = first >> 32;
		const unsigned low_tick = paired ? ticks - 1 : ticks;
		const uint32_t low = uint32_t(paired ? first : sample());
		const uint32_t last = (paired ? first : sample()) >> 32;
		if (high != last && !stale_upper) {
			++retries;
			continue;
		}
		const uint64_t value = (uint64_t(high) << 32) | low;
		// Equal upper words alone cannot detect a stale high word paired
		// with a post-wrap low word. Check the exact tick TBL sampled.
		if (value != start + low_tick)
			return Rollover::torn;
		if (value >= target)
			return retries == (paired ? 0u : 1u) ? Rollover::reached : Rollover::wrong_retries;
	}
	return Rollover::timeout;
}

int main()
{
	VirtClock c;
	memset(&c, 0xAA, sizeof(c));            // poison: Init must fully reset
	VirtClockInit(&c, 25000000u, fake_now, 0);   // 25 MHz TB (TimebaseSpeed default)
	CHECK(VirtClockReady(&c));
	CHECK(VirtClockParseTimeScale(NULL) == 1);
	CHECK(VirtClockParseTimeScale("") == 1);
	CHECK(VirtClockParseTimeScale("0") == 1);
	CHECK(VirtClockParseTimeScale("4") == 4);
	CHECK(VirtClockParseTimeScale("16") == 16);
	CHECK(VirtClockParseTimeScale("17") == 1);
	CHECK(VirtClockParseTimeScale("2x") == 1);

	// --- Diagnostic dilation: scale=1 exact; changes preserve continuity ---
	VirtClock scaled;
	fake_ns = 1000;
	VirtClockInit(&scaled, 25000000u, fake_now, 0);
	CHECK(VirtClockNowNS(&scaled) == 1000);
	fake_ns = 1040;
	CHECK(VirtClockNowNS(&scaled) == 1040);
	VirtClockSetTimeScale(&scaled, 4);
	CHECK(VirtClockNowNS(&scaled) == 1040);
	fake_ns += 10;
	CHECK(VirtClockNowNS(&scaled) == 1080);
	CHECK(VirtClockTB(&scaled) == 27);
	VirtClockSetTimeScale(&scaled, 1);
	CHECK(VirtClockNowNS(&scaled) == 1080);
	fake_ns += 20;
	CHECK(VirtClockNowNS(&scaled) == 1100);
	fake_ns = 0;

	// --- TB ratio math: 1 second of ns = 25e6 ticks; large values don't overflow ---
	fake_ns = 1000000000ull;                              CHECK(VirtClockTB(&c) == 25000000ull);
	fake_ns = 1000000000000000ull;  /* ~11.6 days */      CHECK(VirtClockTB(&c) == 25000000000000ull);
	fake_ns = 0;

	// --- Cold-state DEC == M1 synthetic down-counter: 0 - TB ---
	fake_ns = 40;                            // 40 ns @ 25 MHz = 1 tick
	CHECK(VirtClockReadDEC(&c) == 0xFFFFFFFFu);           // 0 - 1
	fake_ns = 4000;                          // 100 ticks
	CHECK(VirtClockReadDEC(&c) == (uint32_t)(0u - 100u));
	CHECK(c.mfspr_dec_reads == 2);

	// --- mtspr DEC: countdown from the written value ---
	VirtClockWriteDEC(&c, 1000);
	CHECK(c.mtspr_dec_writes == 1);
	CHECK(arm_calls == 0);                   // no hook wired yet -> no arm
	CHECK(VirtClockReadDEC(&c) == 1000);
	fake_ns += 400 * 40;                     // +400 ticks
	CHECK(VirtClockReadDEC(&c) == 600);
	// Expiry: condition latches when the counter crosses below zero (elapsed > value)
	CHECK(!VirtClockDECPending(&c));
	fake_ns += 601 * 40;                     // elapsed = 1001 > 1000
	uint32_t d = VirtClockReadDEC(&c);
	CHECK(d == 0xFFFFFFFFu);                 // wrapped: 1000 - 1001
	CHECK(VirtClockDECPending(&c));
	CHECK(c.dec_expiries == 1);
	// One-shot per write: further reads do not re-latch / re-count
	fake_ns += 40;
	(void)VirtClockReadDEC(&c);
	CHECK(c.dec_expiries == 1);
	VirtClockClearDECPending(&c);
	CHECK(!VirtClockDECPending(&c));

	// --- Eager hook + generation guard ---
	c.on_dec_write = fake_arm; c.cb_opaque = 0;
	VirtClockWriteDEC(&c, 250);              // 250 ticks @25MHz = 10000 ns
	CHECK(arm_calls == 1 && armed_ns == (uint64_t)(250 + 1) * 40);   // expiry at v+1 ticks
	uint32_t gen1 = armed_gen;
	VirtClockWriteDEC(&c, 500);              // re-write: new generation
	CHECK(arm_calls == 2 && armed_gen == gen1 + 1);
	VirtClockDECExpire(&c, gen1);            // stale event: must no-op
	CHECK(!VirtClockDECPending(&c) && c.dec_expiries == 1);
	VirtClockDECExpire(&c, armed_gen);       // current event: latches
	CHECK(VirtClockDECPending(&c) && c.dec_expiries == 2);
	VirtClockDECExpire(&c, armed_gen);       // double-fire: no-op (arm consumed)
	CHECK(c.dec_expiries == 2);
	VirtClockClearDECPending(&c);

	// --- OEA write-driven condition: current DEC MSB 0 -> written MSB 1 ---
	VirtClock edge;
	VirtClockInit(&edge, 25000000u, fake_now, 0);
	edge.on_dec_write = fake_arm;
	fake_ns = 0;
	arm_calls = 0;
	VirtClockWriteDEC(&edge, 0x7fffffffu);
	CHECK(!VirtClockDECPending(&edge) && arm_calls == 1);
	VirtClockWriteDEC(&edge, 0xffffffffu);
	CHECK(VirtClockDECPending(&edge) && edge.dec_expiries == 1);
	CHECK(arm_calls == 2 && armed_ns == (1ull << 32) * 40); // future wrap remains armed
	VirtClockClearDECPending(&edge);
	VirtClockWriteDEC(&edge, 0xffffffffu);     // negative -> negative: no new edge
	CHECK(!VirtClockDECPending(&edge) && arm_calls == 3);

	// --- mttbl/mttbu: TB continues from the written value ---
	fake_ns = 1000000000ull;                 // raw TB = 25e6
	VirtClockWriteTBU(&c, 0);
	VirtClockWriteTBL(&c, 0x1000);           // guest sets TB = 0x1000
	CHECK(VirtClockTB(&c) == 0x1000);
	fake_ns += 40;                           // +1 tick
	CHECK(VirtClockTB(&c) == 0x1001);
	VirtClockWriteTBU(&c, 2);                // TBU write preserves current TBL
	CHECK((VirtClockTB(&c) >> 32) == 2 && (uint32_t)VirtClockTB(&c) == 0x1001);
	CHECK(c.tb_writes == 3);

	// --- Strict passive FE06-owned DEC lifecycle: adoption through delivery ---
	VirtClock life;
	fake_ns = 0;
	VirtClockInit(&life, 25000000u, fake_now, 0);
	VirtClockDECLifecycleConfigure(&life);      // immutable pre-execution resolve
	VirtClockWriteDEC(&life, 100);             // authentic pre-entry generation
	VirtClockDECLifecycleAuthenticate(&life, 1);
	CHECK(life.dec_lifecycle.authenticated && life.dec_lifecycle.count == 1);
	CHECK(life.dec_lifecycle.rows[0].adopted &&
	      life.dec_lifecycle.rows[0].armed_at_auth);
	const uint32_t life_gen = (uint32_t)(life.dec_arm_word >> 1);
	CHECK(VirtClockDECExpire(&life, life_gen));
	CHECK(VirtClockDECPendingGeneration(&life) == life_gen);
	VirtClockDECLifecycleNoteKick(&life, life_gen, false);
	VirtClockDECLifecycleNoteKick(&life, life_gen, true);
	VirtClockDECLifecycleNoteHandle(&life, life_gen, 0x1000, 0x8000,
	                                VIRT_CLOCK_DEC_CHOICE_NONE, false);
	VirtClockClearDECPending(&life);
	VirtClockDECLifecycleNoteHandle(&life, life_gen, 0x1000, 0x8000,
	                                VIRT_CLOCK_DEC_CHOICE_DEC, true);
	VirtClockDECLifecycleNoteProviderResume(&life, 1, 0x0fdfbb40, 0x6806e1a4);
	VirtClockDECLifecycleNoteFE06Return(&life, 1);
	CHECK(!life.dec_lifecycle.ownership_lost &&
	      life.dec_lifecycle.rows[0].delivered &&
	      life.dec_lifecycle.rows[0].pending_cleared);
	CHECK(life.dec_lifecycle.provider_resume_seq <
	      life.dec_lifecycle.fe06_return_seq);
	CHECK(VirtClockDECLifecycleEdgeMeasured(&life, 1, 0x0fdfbb40));

	// A delivery after resume/return is real traffic but cannot certify the
	// requested delivery -> resume -> FE06-return edge.
	VirtClock late;
	VirtClockInit(&late, 25000000u, fake_now, 0);
	VirtClockDECLifecycleConfigure(&late);
	VirtClockWriteDEC(&late, 100);
	VirtClockDECLifecycleAuthenticate(&late, 1);
	VirtClockDECLifecycleNoteProviderResume(&late, 1, 0x0fdfbb40, 0x6806e1a4);
	VirtClockDECLifecycleNoteFE06Return(&late, 1);
	const uint32_t late_gen = (uint32_t)(late.dec_arm_word >> 1);
	CHECK(VirtClockDECExpire(&late, late_gen));
	VirtClockClearDECPending(&late);
	VirtClockDECLifecycleNoteHandle(&late, late_gen, 0x1000, 0x8000,
	                                VIRT_CLOCK_DEC_CHOICE_DEC, true);
	CHECK(!VirtClockDECLifecycleEdgeMeasured(&late, 1, 0x0fdfbb40));

	// A condition already pending at ENTRY has no recoverable generation when
	// capture was off; authentication must fail closed rather than adopt arm_word.
	VirtClock ambiguous;
	VirtClockInit(&ambiguous, 25000000u, fake_now, 0);
	VirtClockDECLifecycleConfigure(&ambiguous);
	VirtClockWriteDEC(&ambiguous, 0);
	fake_ns += 40;
	(void)VirtClockReadDEC(&ambiguous);
	CHECK(VirtClockDECPending(&ambiguous));
	VirtClockDECLifecycleAuthenticate(&ambiguous, 1);
	CHECK(ambiguous.dec_lifecycle.ownership_lost);

	// --- The S3 §2.4 check_work consumer simulation (deadline = DEC - timeout) ---
	VirtClockWriteDEC(&c, 0);                // worst case: DEC just wrapped/cold-like
	uint32_t timeout = 0x8000;               // [KDP-0x438] >> 8 scale, representative
	uint32_t deadline = VirtClockReadDEC(&c) - timeout;
	int iters = 0;
	for (;;) {
		uint32_t now = VirtClockReadDEC(&c);
		if ((int32_t)(now - deadline) <= 0) break;   // subf. + ble
		fake_ns += 40 * 1024;                // 1024 ticks per "loop pass"
		if (++iters > 100000) break;
	}
	CHECK(iters > 0 && iters <= (int)(timeout / 1024) + 2);   // terminated by deadline, not the guard

	CHECK(rollover_delay(0xfffffffeu, true, false) == Rollover::reached);
	CHECK(rollover_delay(0xfffffffeu, false, false) == Rollover::reached);
	CHECK(rollover_delay(0xffffffffu, true, false) == Rollover::reached);
	CHECK(rollover_delay(0xffffffffu, false, false) == Rollover::reached);
	CHECK(rollover_delay(0xffffffffu, false, true) == Rollover::torn);
	test_work_timebase();

	VirtClockDumpStats(&c, stdout);
	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
