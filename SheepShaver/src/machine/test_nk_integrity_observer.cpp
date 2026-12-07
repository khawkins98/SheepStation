#include "nk_integrity_observer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <atomic>
#include <chrono>
#include <time.h>

static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

struct Image {
	uint8_t live[NS_NK_INTEGRITY_BYTES + 8], rom[NS_NK_INTEGRITY_BYTES];
	int live_fail, rom_fail, block_at;
	std::atomic<int> release, entered;
	uint64_t reads;
	Image() : live_fail(-1), rom_fail(-1), block_at(-1), release(1), entered(0), reads(0) {}
};
static bool live_read(void *p, uint32_t a, uint8_t *v)
{
	Image *m = (Image *)p;
	if (a < NS_NK_INTEGRITY_LIVE_BEGIN ||
	    a >= NS_NK_INTEGRITY_LIVE_BEGIN + sizeof(m->live) ||
	    (int)(a - NS_NK_INTEGRITY_LIVE_BEGIN) == m->live_fail) return false;
	if ((int)(a - NS_NK_INTEGRITY_LIVE_BEGIN) == m->block_at) {
		m->entered.store(1, std::memory_order_release);
		while (!m->release.load(std::memory_order_acquire)) {
			struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
		}
	}
	m->reads++;
	*v = m->live[a - NS_NK_INTEGRITY_LIVE_BEGIN];
	return true;
}
static bool rom_read(void *p, uint32_t a, uint8_t *v)
{
	Image *m = (Image *)p;
	if (a < NS_NK_INTEGRITY_ROM_BEGIN || a >= NS_NK_INTEGRITY_ROM_BEGIN + sizeof(m->rom) ||
	    (int)(a - NS_NK_INTEGRITY_ROM_BEGIN) == m->rom_fail) return false;
	*v = m->rom[a - NS_NK_INTEGRITY_ROM_BEGIN];
	return true;
}
static void fresh(Image &m, NsNkIntegrityObserver &o)
{
	std::memset(m.live, 0, sizeof(m.live));
	std::memset(m.rom, 0, sizeof(m.rom));
	m.live_fail = m.rom_fail = m.block_at = -1;
	m.release.store(1, std::memory_order_relaxed);
	m.entered.store(0, std::memory_order_relaxed);
	m.reads = 0;
	for (unsigned i = 0; i < NS_NK_INTEGRITY_BYTES; ++i)
		m.live[i] = m.rom[i] = (uint8_t)(i * 17u + 3u);
	uint64_t expected = 14695981039346656037ull;
	for (unsigned i = 0; i < NS_NK_INTEGRITY_BYTES; ++i)
		expected = (expected ^ m.rom[i]) * 1099511628211ull;
	ns_nk_integrity_init(&o, live_read, &m, rom_read, &m, true, expected);
}

static uint64_t image_hash(const Image &m)
{
	uint64_t expected = 14695981039346656037ull;
	for (unsigned i = 0; i < NS_NK_INTEGRITY_BYTES; ++i)
		expected = (expected ^ m.rom[i]) * 1099511628211ull;
	return expected;
}

/* Anti-hang guards, not observer timing specifications (#2025). A busy or
 * background-QoS host can postpone any thread here for seconds: under
 * `taskpolicy -b` plus 12 CPU spinners on a 10-core host, 50 nominal 1 ms
 * sleeps took over 2 s, and the former 2 s / 100 ms / 50 ms bounds failed 5/5.
 *
 * So the waits below are ordered by EVENTS, not by clocks. Each one ends when
 * the other thread publishes a terminal state (request, ACK, timeout, done),
 * which it always does because its own bound counts its own sleep
 * iterations. The wall bound only turns a genuine hang into a failure instead
 * of a stuck gate; it is never the thing a healthy run waits for. A wall bound
 * shorter than the other thread's iteration bound is the bug this replaces:
 * a starved thread made one side give up while the other kept waiting. Do not
 * shorten it to make a regression fail faster. */
static const unsigned kAntiHangSeconds = 120;
/* term_request_and_wait()'s timeout counts ~1 ms sleep iterations, not wall
 * time; under load each iteration only gets longer. On success it returns at
 * the ACK, so this only lengthens a run whose ACK never comes (a failure). */
static const uint32_t kAckIterations = 5000;

static bool wait_for_flag(const std::atomic<int> &flag,
                          unsigned seconds = kAntiHangSeconds)
{
	const auto deadline = std::chrono::steady_clock::now() +
	                      std::chrono::seconds(seconds);
	while (!flag.load(std::memory_order_acquire)) {
		if (std::chrono::steady_clock::now() >= deadline) return false;
		struct timespec tick = {0, 1000000}; nanosleep(&tick, NULL);
	}
	return true;
}

struct HeldAttempt {
	uint32_t timeout;
	bool ready, reader_was_held, completed_while_held, result, safe_while_held;
	int cpu_failed;
	HeldAttempt() : timeout(0), ready(false), reader_was_held(false),
		completed_while_held(false), result(true), safe_while_held(false),
		cpu_failed(0) {}
};

/* One held-reader scenario on a freshly configured singleton. The image must
 * outlive the attempt (the observer keeps its opaque pointer), so it is static
 * and re-initialised by fresh() each time. All threads are joined before
 * return so a failed attempt can never leave one running into the next. */
static HeldAttempt run_held_attempt(uint32_t timeout)
{
	static Image held_m;
	NsNkIntegrityObserver unused;
	HeldAttempt out;
	out.timeout = timeout;
	fresh(held_m, unused);
	ns_nk_integrity_test_configure(live_read, &held_m, rom_read, &held_m,
	                              image_hash(held_m));
	ns_nk_integrity_instruction(NS_NK_INTEGRITY_LIVE_BEGIN);
	held_m.block_at = 0;
	held_m.release.store(0, std::memory_order_relaxed);
	std::atomic<int> cpu_ready(0), cpu_failed(0), held_done(0);
	std::thread cpu([&cpu_ready, &cpu_failed]() {
		cpu_ready.store(1, std::memory_order_release);
		/* Ends on the waiter's published state; wall bound is anti-hang. */
		const auto deadline = std::chrono::steady_clock::now() +
		                      std::chrono::seconds(kAntiHangSeconds);
		while (std::chrono::steady_clock::now() < deadline) {
			const uint32_t state = __atomic_load_n(
				ns_nk_integrity_request_word_address(), __ATOMIC_ACQUIRE);
			if (state == 1) { ns_nk_integrity_safe_boundary(); return; }
			if (state == 4) { cpu_failed.store(1, std::memory_order_release); return; }
			struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
		}
		cpu_failed.store(1, std::memory_order_release);
	});
	out.ready = wait_for_flag(cpu_ready);
	std::thread held_waiter;
	bool held_result = true;
	if (out.ready) {
		held_waiter = std::thread([&held_result, &held_done, timeout]() {
			held_result = ns_nk_integrity_term_request_and_wait(timeout);
			held_done.store(1, std::memory_order_release);
		});
		/* The reader stays held until this controller releases it, so the
		 * waiter returning at all is the property; how long its `timeout`
		 * iterations take on a throttled host is not. A waiter that blocks on
		 * the held reader (the #1406 regression) never returns, and fails
		 * here after the anti-hang bound. */
		out.completed_while_held = wait_for_flag(held_done);
	}
	/* Regression control: inspect completion deliberately later than the old
	 * 150 ms ceiling. The observer can have timed out correctly while this
	 * controller was descheduled. This delay is not part of a speed claim. */
	struct timespec controller_delay = {0, 200000000}; nanosleep(&controller_delay, NULL);
	out.reader_was_held = held_m.entered.load(std::memory_order_acquire) &&
	                      !held_m.release.load(std::memory_order_acquire);
	out.safe_while_held = ns_nk_integrity_test_report_safe();
	/* Capture the evidence before release, then clean up before any CHECK.
	 * A deadline regression must fail normally, not terminate while destroying
	 * a joinable CPU thread and obscure which condition was false. */
	held_m.release.store(1, std::memory_order_release);
	if (held_waiter.joinable()) held_waiter.join();
	cpu.join();
	out.result = held_result;
	out.cpu_failed = cpu_failed.load(std::memory_order_acquire);
	return out;
}

int main()
{
	unsetenv("NS_M18_NK_INTEGRITY");
	CHECK(!ns_nk_integrity_enabled());
	CHECK(NS_NK_INTEGRITY_BYTES == 624);
	CHECK(NS_NK_INTEGRITY_EXPECTED_FNV1A == 0x956ed9a2d6376b1full);
	CHECK(NS_NK_INTEGRITY_FIRST_WORD == 0x81080018u);
	CHECK(NS_NK_INTEGRITY_LAST_WORD == 0x48000214u);
	CHECK(NS_NK_INTEGRITY_TABLE_END - NS_NK_INTEGRITY_TABLE_BEGIN == 134 * 4);
	CHECK(0x00f1ad34u >= NS_NK_INTEGRITY_TABLE_BEGIN &&
	      0x00f1ad34u < NS_NK_INTEGRITY_TABLE_END);
	Image m; NsNkIntegrityObserver o; fresh(m, o);
	ns_nk_integrity_instruction_for(&o, NS_NK_INTEGRITY_LIVE_BEGIN - 4);
	CHECK(!o.install_seen && m.reads == 0);
	ns_nk_integrity_instruction_for(&o, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(o.install_seen && o.baseline_authenticated && o.dispatch_hits == 1);
	CHECK(o.epoch[NS_NK_INTEGRITY_INSTALL].bytes_read == NS_NK_INTEGRITY_BYTES);
	CHECK(o.epoch[NS_NK_INTEGRITY_INSTALL].fnv1a ==
	      o.epoch[NS_NK_INTEGRITY_INSTALL].reference_fnv1a);
	CHECK(m.reads == NS_NK_INTEGRITY_BYTES);
	ns_nk_integrity_instruction_for(&o, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(o.dispatch_hits == 2 && o.epoch[NS_NK_INTEGRITY_INSTALL].seen == 1);

	/* One in-band byte changes the net epoch hash; an adjacent byte does not. */
	m.live[NS_NK_INTEGRITY_BYTES - 1] ^= 1;
	ns_nk_integrity_snapshot_for(&o, NS_NK_INTEGRITY_PUBLISH);
	CHECK(o.epoch[NS_NK_INTEGRITY_PUBLISH].valid &&
	      !o.epoch[NS_NK_INTEGRITY_PUBLISH].matches_install);
	m.live[NS_NK_INTEGRITY_BYTES - 1] ^= 1;
	m.live[NS_NK_INTEGRITY_BYTES] ^= 1;
	ns_nk_integrity_snapshot_for(&o, NS_NK_INTEGRITY_EXIT);
	CHECK(o.epoch[NS_NK_INTEGRITY_EXIT].matches_install);
	CHECK(m.reads == 3 * NS_NK_INTEGRITY_BYTES);
	const uint64_t exit_seq = o.epoch[NS_NK_INTEGRITY_EXIT].sequence;
	ns_nk_integrity_snapshot_for(&o, NS_NK_INTEGRITY_EXIT);
	CHECK(o.epoch[NS_NK_INTEGRITY_EXIT].seen == 2 &&
	      o.epoch[NS_NK_INTEGRITY_EXIT].sequence == exit_seq);

	/* ATA before publish is valid: sequence records order without imposing it. */
	Image ordered_m; NsNkIntegrityObserver ordered; fresh(ordered_m, ordered);
	ns_nk_integrity_instruction_for(&ordered, NS_NK_INTEGRITY_LIVE_BEGIN);
	ns_nk_integrity_ata_for(&ordered, 856, 0x30, 0x12, 0x630, 0, 0);
	ns_nk_integrity_snapshot_for(&ordered, NS_NK_INTEGRITY_PUBLISH);
	CHECK(ordered.ata856.valid);
	CHECK(ordered.epoch[NS_NK_INTEGRITY_ATA856].sequence <
	      ordered.epoch[NS_NK_INTEGRITY_PUBLISH].sequence);
	/* Duplicate landmarks remain loud and do not replace the first snapshot. */
	uint64_t first_seq = ordered.epoch[NS_NK_INTEGRITY_ATA856].sequence;
	ns_nk_integrity_ata_for(&ordered, 856, 0x30, 0x12, 0x630, 0, 0);
	ns_nk_integrity_snapshot_for(&ordered, NS_NK_INTEGRITY_PUBLISH);
	CHECK(ordered.ata856.seen == 2 && !ordered.ata856.valid);
	CHECK(ordered.epoch[NS_NK_INTEGRITY_ATA856].sequence == first_seq);
	CHECK(ordered.publish_seen == 2 && ordered.epoch[NS_NK_INTEGRITY_PUBLISH].seen == 2);

	/* Arrival before baseline is loud but is not an epoch measurement. */
	Image early_m; NsNkIntegrityObserver early; fresh(early_m, early);
	ns_nk_integrity_ata_for(&early, 856, 0x30, 0x12, 0x630, 0, 0);
	ns_nk_integrity_snapshot_for(&early, NS_NK_INTEGRITY_PUBLISH);
	CHECK(early.ata_arrivals == 1 && early.ata856.valid);
	CHECK(early.epoch[NS_NK_INTEGRITY_ATA856].seen == 0);
	CHECK(early.publish_seen == 1 && early.epoch[NS_NK_INTEGRITY_PUBLISH].seen == 0);

	/* Wrong tuple/status never authenticates or snapshots ATA856. */
	Image wrong_m; NsNkIntegrityObserver wrong; fresh(wrong_m, wrong);
	ns_nk_integrity_instruction_for(&wrong, NS_NK_INTEGRITY_LIVE_BEGIN);
	ns_nk_integrity_ata_for(&wrong, 855, 0x30, 0x12, 0x630, 0, 0);
	CHECK(wrong.ata856.seen == 0);
	ns_nk_integrity_ata_for(&wrong, 856, 0x30, 0x12, 0x630, 0x08, 0);
	CHECK(!wrong.ata856.valid && wrong.epoch[NS_NK_INTEGRITY_ATA856].seen == 0);
	Image busy_m; NsNkIntegrityObserver busy; fresh(busy_m, busy);
	ns_nk_integrity_instruction_for(&busy, NS_NK_INTEGRITY_LIVE_BEGIN);
	ns_nk_integrity_ata_for(&busy, 856, 0x30, 0x12, 0x630, 0x80, 0);
	CHECK(!busy.ata856.valid && busy.epoch[NS_NK_INTEGRITY_ATA856].seen == 0);

	/* Identity mismatch and read failures fail closed. */
	Image mismatch_m; NsNkIntegrityObserver mismatch; fresh(mismatch_m, mismatch);
	mismatch_m.rom[9] ^= 1;
	ns_nk_integrity_instruction_for(&mismatch, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(mismatch.install_seen && !mismatch.baseline_authenticated);
	CHECK(mismatch.epoch[0].fnv1a != mismatch.epoch[0].reference_fnv1a);
	ns_nk_integrity_snapshot_for(&mismatch, NS_NK_INTEGRITY_PUBLISH);
	CHECK(mismatch.publish_seen == 1 && mismatch.epoch[NS_NK_INTEGRITY_PUBLISH].seen == 0);
	Image fail_m; NsNkIntegrityObserver fail; fresh(fail_m, fail);
	fail_m.live_fail = 7;
	ns_nk_integrity_instruction_for(&fail, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(!fail.baseline_authenticated && !fail.epoch[0].valid);
	CHECK(fail.epoch[0].read_failures == 1 && fail.epoch[0].bytes_read == 7);
	Image rom_fail_m; NsNkIntegrityObserver rom_fail_o; fresh(rom_fail_m, rom_fail_o);
	rom_fail_m.rom_fail = 11;
	ns_nk_integrity_instruction_for(&rom_fail_o, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(!rom_fail_o.baseline_authenticated && rom_fail_o.epoch[0].read_failures == 1);
	Image exit_fail_m; NsNkIntegrityObserver exit_fail; fresh(exit_fail_m, exit_fail);
	ns_nk_integrity_instruction_for(&exit_fail, NS_NK_INTEGRITY_LIVE_BEGIN);
	exit_fail_m.live_fail = 19;
	ns_nk_integrity_snapshot_for(&exit_fail, NS_NK_INTEGRITY_EXIT);
	CHECK(exit_fail.epoch[NS_NK_INTEGRITY_EXIT].seen == 1 &&
	      !exit_fail.epoch[NS_NK_INTEGRITY_EXIT].valid &&
	      exit_fail.epoch[NS_NK_INTEGRITY_EXIT].read_failures == 1);
	Image unknown_m; NsNkIntegrityObserver unknown; fresh(unknown_m, unknown);
	unknown.rom_exact = false;
	ns_nk_integrity_instruction_for(&unknown, NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(unknown.install_seen && !unknown.baseline_authenticated && unknown_m.reads == 0);

	/* Exact authenticated 624-byte baseline, then acquire-visible staged ACK. */
	ns_nk_integrity_test_set_enabled(1);
	Image term_m; NsNkIntegrityObserver unused; fresh(term_m, unused);
	ns_nk_integrity_test_configure(live_read, &term_m, rom_read, &term_m,
	                              image_hash(term_m));
	ns_nk_integrity_instruction(NS_NK_INTEGRITY_LIVE_BEGIN);
	CHECK(ns_nk_integrity_state()->baseline_authenticated);
	bool term_ok = false;
	std::thread waiter([&term_ok]() {
		/* Deliberately start after the old 2 ms scheduling assumption: the
		 * consumer must wait for the published request, not for elapsed time. */
		struct timespec delayed = {0, 10000000}; nanosleep(&delayed, NULL);
		term_ok = ns_nk_integrity_term_request_and_wait(kAckIterations);
	});
	struct timespec tick = {0, 2000000};
	/* Acquire the real request before the one-shot boundary. A late waiter
	 * otherwise publishes after the only acknowledgement opportunity (#1389).
	 * Bound the wait and join before CHECK so failure cannot terminate on a
	 * still-joinable thread and hide the assertion. The loop ends on the
	 * waiter's published state (1 = request, 4 = it timed out); the wall bound
	 * is anti-hang only (see kAntiHangSeconds). The former 100 x 2 ms poll was
	 * a scheduling assumption that failed under host load (#2025). */
	bool request_ready = false;
	const auto request_deadline = std::chrono::steady_clock::now() +
	                              std::chrono::seconds(kAntiHangSeconds);
	while (std::chrono::steady_clock::now() < request_deadline) {
		const uint32_t state = __atomic_load_n(
			ns_nk_integrity_request_word_address(), __ATOMIC_ACQUIRE);
		if (state == 1) { request_ready = true; break; }
		if (state == 4) break;
		nanosleep(&tick, NULL);
	}
	if (request_ready) ns_nk_integrity_safe_boundary();
	waiter.join();
	CHECK(request_ready);
	CHECK(term_ok);
	CHECK(ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].seen == 1 &&
	      ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].valid &&
	      ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].bytes_read == 624 &&
	      ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].fnv1a == image_hash(term_m) &&
	      ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].matches_install);
	CHECK(ns_nk_integrity_test_report_safe() &&
	      ns_nk_integrity_test_exit_source() == 2);

	/* Timeout must return while the reader is still held, and never publish
	 * its late snapshot. Controller wall time also includes thread scheduling;
	 * it cannot prove this invariant (#1406, former elapsed_ms < 150 check).
	 *
	 * The scenario has a precondition the test cannot force: the CPU thread
	 * must claim the request (safe_boundary's 1->2 CAS, then block in the held
	 * reader) before the waiter's own timeout CASes 1->4. With a fixed 50-
	 * iteration timeout, a descheduled CPU thread lost that race under load
	 * and the run failed on reader_was_held/cpu_failed although the observer
	 * was correct (#2025). A lost race is a NON-MEASUREMENT of the timeout
	 * property, not a result, so it is retried with a doubled timeout.
	 *
	 * What this does NOT relax: every property is still asserted on the
	 * attempt that established the precondition, and a broken safe_boundary
	 * that never claims loses every attempt, so the ladder runs out and the
	 * test FAILS (it does not report advisory/UNMEASURED). */
	static const uint32_t kHeldTimeouts[] = {50, 100, 200, 400, 800, 1600, 3200, 6400};
	HeldAttempt held;
	unsigned held_attempts = 0;
	for (uint32_t timeout : kHeldTimeouts) {
		++held_attempts;
		held = run_held_attempt(timeout);
		if (held.reader_was_held || !held.ready) break;
		std::printf("held-reader: attempt %u (timeout=%u) lost the claim race "
		            "(cpu_saw_timeout=%d); not a measurement, retrying\n",
		            held_attempts, timeout, held.cpu_failed);
	}
	std::printf("held-reader: attempts=%u timeout=%u ready=%d reader_held=%d "
	            "completed_before_release=%d result=%d "
	            "report_safe_before_release=%d cpu_failed=%d\n",
	            held_attempts, held.timeout, held.ready, held.reader_was_held,
	            held.completed_while_held, held.result, held.safe_while_held,
	            held.cpu_failed);
	CHECK(held.ready);
	CHECK(held.reader_was_held);
	CHECK(held.completed_while_held);
	CHECK(!held.result);
	CHECK(!held.safe_while_held);
	CHECK(held.cpu_failed == 0);
	CHECK(!ns_nk_integrity_test_report_safe());
	CHECK(ns_nk_integrity_state()->epoch[NS_NK_INTEGRITY_EXIT].seen == 0 &&
	      ns_nk_integrity_test_exit_source() == 0);

	std::printf("test_nk_integrity_observer: PASS (%u checks)\n", checks);
	return 0;
}
