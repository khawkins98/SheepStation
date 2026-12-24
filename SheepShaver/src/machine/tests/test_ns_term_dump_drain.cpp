/* #2974 item 3: unit tests for ns_term_dump_drain.h bounded CPU-quiesce protocol.
 *
 * Exercises the real header under plain, ASan/UBSan and TSan:
 *  - Active CPU unwinds cleanly -> cpu=quiesced on CPU thread before exit handler runs
 *    (exit handler never runs concurrently with a live CPU; fallback never invoked).
 *  - Stuck/unresponsive CPU -> bounded timeout -> cpu=live-timeout with off-thread
 *    fallback exit (never hangs); late-unwinding CPU parks without running exit twice.
 *  - CPU never started -> cpu=not-started immediately (wait_ms=0); later cpu_enter()
 *    and enter_quit() refuse and park cleanly without racing exit(1).
 *  - CPU already exited (cpu_leave()) -> drain yields to Quit() without setting
 *    g_ns_term_draining or calling fallback exit (owner=quit-thread, wait_ms=0);
 *    subsequent enter_quit() succeeds cleanly.
 *  - Early Quit() (enter_quit() from NotStarted) -> drain yields to Quit() without
 *    calling claim or fallback callbacks.
 *  - CPU unwinding during DrainClaiming -> waits until claim callback completes
 *    (happens-before for g_ns_term_draining=1), then claims CpuQuiesced cleanly.
 *  - Drain racing the end of emul_func() -> cpu_leave() hands off cleanly before Quit().
 *  - Pre-ppc_cpu window -> stop_requested() prevents entering guest execution.
 *  - Concurrent/repeated drain() calls and double CPU notifications are idempotent.
 *  - Tight timeout-boundary and early-Quit vs drain race stress: strictly one owner.
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "../../include/ns_term_dump_drain.h"

static std::atomic<int> g_failures(0);

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		std::fprintf(stderr, "FAIL [%s:%d] %s\n", __FILE__, __LINE__, (msg)); \
		g_failures.fetch_add(1, std::memory_order_relaxed); \
	} \
} while (0)

using namespace ns_term_drain;

static void test_cpu_quiesces_before_exit()
{
	Controller ctrl;
	std::atomic<bool> cpu_entered(false);
	std::atomic<bool> cpu_live(false);
	std::atomic<bool> spcflag_unwind(false);
	std::atomic<int> claim_calls(0);
	std::atomic<int> stop_calls(0);
	std::atomic<int> cpu_exit_calls(0);
	std::atomic<int> fallback_calls(0);
	std::atomic<bool> exit_saw_live_cpu(false);
	std::atomic<bool> exit_on_cpu_thread(false);
	int draining_flag = 0; /* non-atomic on purpose: verifies happens-before under TSan */
	std::thread::id cpu_tid;
	char receipt[160] = {0};

	std::thread cpu([&]() {
		cpu_tid = std::this_thread::get_id();
		CHECK(ctrl.cpu_enter(), "quiesce: cpu_enter should succeed");
		cpu_live.store(true, std::memory_order_release);
		cpu_entered.store(true, std::memory_order_release);

		/* Active CPU loop waiting for SPCFLAG_CPU_TERMINAL_UNWIND. */
		while (!spcflag_unwind.load(std::memory_order_acquire))
			std::this_thread::yield();

		/* CPU leaves execute() before signalling quiesce. */
		cpu_live.store(false, std::memory_order_release);

		const CpuAction act = ctrl.cpu_on_unwind([&](const Result &res) {
			if (cpu_live.load(std::memory_order_acquire))
				exit_saw_live_cpu.store(true, std::memory_order_release);
			if (std::this_thread::get_id() == cpu_tid)
				exit_on_cpu_thread.store(true, std::memory_order_release);
			CHECK(draining_flag == 1, "quiesce: g_ns_term_draining published before CPU exit");
			CHECK(res.outcome == Outcome::CpuQuiesced, "quiesce: cpu callback outcome");
			CHECK(!res.used_fallback, "quiesce: cpu callback not fallback");
			CHECK(std::strcmp(res.cpu_label(), "quiesced") == 0, "quiesce: cpu label");
			CHECK(std::strcmp(res.owner_label(), "cpu-thread") == 0, "quiesce: owner label");
			format_receipt(res, receipt, sizeof(receipt));
			cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
		});
		CHECK(act == CpuAction::ExitClaimed, "quiesce: cpu_on_unwind returns ExitClaimed");
	});

	while (!cpu_entered.load(std::memory_order_acquire))
		std::this_thread::yield();

	CHECK(ctrl.cpu_is_running(), "quiesce: cpu_is_running true before drain");
	const Result drain_res = ctrl.drain(
	    2000u,
	    [&](bool cpu_running) {
		    CHECK(cpu_running, "quiesce: claim sees cpu_running=true");
		    draining_flag = 1;
		    claim_calls.fetch_add(1, std::memory_order_acq_rel);
	    },
	    [&]() {
		    stop_calls.fetch_add(1, std::memory_order_acq_rel);
		    spcflag_unwind.store(true, std::memory_order_release);
	    },
	    [&](const Result &) {
		    fallback_calls.fetch_add(1, std::memory_order_acq_rel);
	    });

	/* Happens-before: drain observed CpuQuiesced, so CPU has already exited its loop. */
	CHECK(!cpu_live.load(std::memory_order_acquire), "quiesce: CPU no longer live when drain returns");
	CHECK(drain_res.outcome == Outcome::CpuQuiesced, "quiesce: drain outcome CpuQuiesced");
	CHECK(!drain_res.used_fallback, "quiesce: drain used_fallback false");
	CHECK(drain_res.wait_ms < 2000u, "quiesce: wait_ms within bound");
	CHECK(claim_calls.load(std::memory_order_acquire) == 1, "quiesce: claim called once");
	CHECK(stop_calls.load(std::memory_order_acquire) == 1, "quiesce: stop requested once");
	CHECK(fallback_calls.load(std::memory_order_acquire) == 0, "quiesce: fallback not called");

	cpu.join();

	CHECK(cpu_exit_calls.load(std::memory_order_acquire) == 1, "quiesce: cpu exit called once");
	CHECK(!exit_saw_live_cpu.load(std::memory_order_acquire), "quiesce: exit never saw live CPU");
	CHECK(exit_on_cpu_thread.load(std::memory_order_acquire), "quiesce: exit ran on CPU thread");
	CHECK(std::strstr(receipt, "[TERM-DUMP] quiesce cpu=quiesced wait_ms=") != NULL,
	      "quiesce: receipt cpu=quiesced");
	CHECK(std::strstr(receipt, "owner=cpu-thread") != NULL, "quiesce: receipt owner=cpu-thread");
}

static void test_cpu_stuck_timeout_fallback()
{
	Controller ctrl;
	std::atomic<bool> cpu_entered(false);
	std::atomic<bool> release_stuck_cpu(false);
	std::atomic<bool> cpu_parked(false);
	std::atomic<int> claim_calls(0);
	std::atomic<int> stop_calls(0);
	std::atomic<int> cpu_exit_calls(0);
	std::atomic<int> fallback_calls(0);
	char receipt[160] = {0};

	std::thread cpu([&]() {
		CHECK(ctrl.cpu_enter(), "timeout: cpu_enter should succeed");
		cpu_entered.store(true, std::memory_order_release);

		/* Simulate a wedged/stuck CPU that ignores stop requests until after timeout. */
		while (!release_stuck_cpu.load(std::memory_order_acquire))
			std::this_thread::sleep_for(std::chrono::milliseconds(5));

		const CpuAction act = ctrl.cpu_on_unwind([&](const Result &) {
			cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
		});
		CHECK(act == CpuAction::Park, "timeout: late CPU unwind must Park");
		cpu_parked.store(true, std::memory_order_release);
		ctrl.park_until_process_exit();
	});

	while (!cpu_entered.load(std::memory_order_acquire))
		std::this_thread::yield();

	const auto t0 = Controller::Clock::now();
	const Result drain_res = ctrl.drain(
	    60u,
	    [&](bool cpu_running) {
		    CHECK(cpu_running, "timeout: claim sees cpu_running=true");
		    claim_calls.fetch_add(1, std::memory_order_acq_rel);
	    },
	    [&]() { stop_calls.fetch_add(1, std::memory_order_acq_rel); },
	    [&](const Result &res) {
		    CHECK(res.outcome == Outcome::LiveTimeout, "timeout: fallback outcome LiveTimeout");
		    CHECK(res.used_fallback, "timeout: fallback used_fallback true");
		    CHECK(std::strcmp(res.cpu_label(), "live-timeout") == 0, "timeout: cpu label");
		    CHECK(std::strcmp(res.owner_label(), "drain-thread") == 0, "timeout: owner label");
		    format_receipt(res, receipt, sizeof(receipt));
		    fallback_calls.fetch_add(1, std::memory_order_acq_rel);
	    });
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
	    Controller::Clock::now() - t0).count();

	CHECK(drain_res.outcome == Outcome::LiveTimeout, "timeout: drain outcome LiveTimeout");
	CHECK(drain_res.used_fallback, "timeout: drain used_fallback true");
	CHECK(drain_res.wait_ms >= 50u, "timeout: wait_ms reflects bounded wait");
	CHECK(elapsed >= 50 && elapsed < 5000, "timeout: bounded wall duration");
	CHECK(claim_calls.load(std::memory_order_acquire) == 1, "timeout: claim called once");
	CHECK(stop_calls.load(std::memory_order_acquire) == 1, "timeout: stop called once");
	CHECK(fallback_calls.load(std::memory_order_acquire) == 1, "timeout: fallback called once");
	CHECK(std::strstr(receipt, "[TERM-DUMP] quiesce cpu=live-timeout wait_ms=") != NULL,
	      "timeout: receipt cpu=live-timeout");
	CHECK(std::strstr(receipt, "owner=drain-thread") != NULL, "timeout: receipt owner=drain-thread");

	/* Let the late CPU unwind; it must park without running exit callback. */
	release_stuck_cpu.store(true, std::memory_order_release);
	while (!cpu_parked.load(std::memory_order_acquire))
		std::this_thread::yield();
	ctrl.release_parked_for_test();
	cpu.join();

	CHECK(cpu_exit_calls.load(std::memory_order_acquire) == 0,
	      "timeout: late CPU must not call exit callback");
}

static void test_cpu_not_started_immediate_and_parks_quit()
{
	Controller ctrl;
	int claim_calls = 0;
	int stop_calls = 0;
	int fallback_calls = 0;
	int draining_flag = 0;
	char receipt[160] = {0};

	CHECK(!ctrl.cpu_is_running(), "not-started: cpu_is_running false");
	const auto t0 = Controller::Clock::now();
	const Result res = ctrl.drain(
	    2000u,
	    [&](bool cpu_running) {
		    CHECK(!cpu_running, "not-started: claim sees cpu_running=false");
		    draining_flag = 1;
		    ++claim_calls;
	    },
	    [&]() { ++stop_calls; },
	    [&](const Result &r) {
		    CHECK(draining_flag == 1, "not-started: draining set before fallback exit");
		    ++fallback_calls;
		    format_receipt(r, receipt, sizeof(receipt));
	    });
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
	    Controller::Clock::now() - t0).count();

	CHECK(res.outcome == Outcome::NotStarted, "not-started: outcome");
	CHECK(res.wait_ms == 0, "not-started: wait_ms == 0");
	CHECK(res.used_fallback, "not-started: used_fallback true");
	CHECK(elapsed < 2000, "not-started: did not wait for 2000 ms timeout");
	CHECK(claim_calls == 1, "not-started: claim called once");
	CHECK(stop_calls == 0, "not-started: stop callback skipped");
	CHECK(fallback_calls == 1, "not-started: fallback called once");
	CHECK(std::strcmp(receipt,
	                  "[TERM-DUMP] quiesce cpu=not-started wait_ms=0 owner=drain-thread") == 0,
	      "not-started: exact receipt");
	CHECK(!ctrl.cpu_enter(), "not-started: late cpu_enter refused");
	CHECK(ctrl.stop_requested(), "not-started: stop_requested latched");

	/* Subsequent Quit() must NOT proceed; it must park cleanly instead of racing exit(1). */
	std::atomic<bool> quit_parked(false);
	std::atomic<bool> quit_ran_teardown(false);
	std::thread quit_thr([&]() {
		if (!ctrl.enter_quit()) {
			quit_parked.store(true, std::memory_order_release);
			ctrl.park_until_process_exit();
			return;
		}
		quit_ran_teardown.store(true, std::memory_order_release);
	});
	while (!quit_parked.load(std::memory_order_acquire))
		std::this_thread::yield();
	ctrl.release_parked_for_test();
	quit_thr.join();

	CHECK(quit_parked.load(std::memory_order_acquire), "not-started: subsequent enter_quit parked");
	CHECK(!quit_ran_teardown.load(std::memory_order_acquire),
	      "not-started: Quit() did not run teardown concurrently with drain");
}

static void test_cpu_already_stopped_yields_to_quit()
{
	Controller ctrl;
	int cpu_exit_calls = 0;
	int claim_calls = 0;
	int stop_calls = 0;
	int fallback_calls = 0;
	char receipt[160] = {0};

	CHECK(ctrl.cpu_enter(), "already-stopped: cpu_enter");
	CHECK(ctrl.cpu_on_unwind([&](const Result &) { ++cpu_exit_calls; }) == CpuAction::Continue,
	      "already-stopped: normal unwind continues");
	CHECK(ctrl.cpu_leave([&](const Result &) { ++cpu_exit_calls; }) == CpuAction::Continue,
	      "already-stopped: normal leave continues");
	CHECK(!ctrl.cpu_is_running(), "already-stopped: cpu_is_running false after leave");

	const auto t0 = Controller::Clock::now();
	const Result res = ctrl.drain(
	    2000u,
	    [&](bool) { ++claim_calls; },
	    [&]() { ++stop_calls; },
	    [&](const Result &) { ++fallback_calls; });
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
	    Controller::Clock::now() - t0).count();
	format_receipt(res, receipt, sizeof(receipt));

	CHECK(res.outcome == Outcome::AlreadyStopped, "already-stopped: outcome");
	CHECK(res.wait_ms == 0, "already-stopped: wait_ms == 0");
	CHECK(!res.used_fallback, "already-stopped: drain yields to Quit() (no fallback exit)");
	CHECK(elapsed < 2000, "already-stopped: did not wait for 2000 ms timeout");
	CHECK(claim_calls == 0, "already-stopped: g_ns_term_draining / claim not invoked");
	CHECK(stop_calls == 0, "already-stopped: stop callback skipped");
	CHECK(cpu_exit_calls == 0, "already-stopped: cpu exit not called");
	CHECK(fallback_calls == 0, "already-stopped: fallback exit NOT called concurrently with Quit()");
	CHECK(std::strcmp(receipt,
	                  "[TERM-DUMP] quiesce cpu=already-stopped wait_ms=0 owner=quit-thread") == 0,
	      "already-stopped: exact receipt");

	/* Main thread entering Quit() right after cpu_leave() must still succeed cleanly. */
	CHECK(ctrl.enter_quit(), "already-stopped: subsequent enter_quit succeeds");
}

static void test_early_quit_yields_drain()
{
	Controller ctrl;
	int claim_calls = 0;
	int stop_calls = 0;
	int fallback_calls = 0;
	char receipt[160] = {0};

	/* Early goto quit; from main() before emul_func() ever ran (NotStarted -> QuitOwnsExit). */
	CHECK(ctrl.enter_quit(), "early-quit: enter_quit from NotStarted succeeds");
	CHECK(ctrl.enter_quit(), "early-quit: same-thread reentrant enter_quit succeeds");

	std::atomic<bool> other_quit_allowed(true);
	std::thread other([&]() {
		other_quit_allowed.store(ctrl.enter_quit(), std::memory_order_release);
	});
	other.join();
	CHECK(!other_quit_allowed.load(std::memory_order_acquire),
	      "early-quit: foreign-thread enter_quit refused");

	const Result res = ctrl.drain(
	    2000u,
	    [&](bool) { ++claim_calls; },
	    [&]() { ++stop_calls; },
	    [&](const Result &) { ++fallback_calls; });
	format_receipt(res, receipt, sizeof(receipt));

	CHECK(res.outcome == Outcome::AlreadyStopped, "early-quit: drain yields with AlreadyStopped");
	CHECK(res.wait_ms == 0, "early-quit: wait_ms == 0");
	CHECK(!res.used_fallback, "early-quit: no fallback exit");
	CHECK(claim_calls == 0, "early-quit: claim callback not invoked");
	CHECK(stop_calls == 0, "early-quit: stop callback not invoked");
	CHECK(fallback_calls == 0, "early-quit: fallback exit not invoked");
	CHECK(std::strcmp(receipt,
	                  "[TERM-DUMP] quiesce cpu=already-stopped wait_ms=0 owner=quit-thread") == 0,
	      "early-quit: exact receipt");
	CHECK(!ctrl.cpu_enter(), "early-quit: cpu_enter refused after QuitOwnsExit");
}

static void test_cpu_unwinds_during_drain_claiming()
{
	Controller ctrl;
	std::atomic<bool> in_claim(false);
	std::atomic<bool> release_claim(false);
	std::atomic<int> cpu_exit_calls(0);
	std::atomic<int> fallback_calls(0);
	int draining_flag = 0; /* non-atomic: proves happens-before across DrainClaiming -> DrainRequested */

	CHECK(ctrl.cpu_enter(), "claiming-race: cpu_enter");

	Result drain_res{Outcome::DuplicateIgnored, 0, false};
	std::thread drain_thr([&]() {
		drain_res = ctrl.drain(
		    2000u,
		    [&](bool cpu_running) {
			    CHECK(cpu_running, "claiming-race: cpu_running=true");
			    in_claim.store(true, std::memory_order_release);
			    while (!release_claim.load(std::memory_order_acquire))
				    std::this_thread::yield();
			    draining_flag = 1;
		    },
		    []() {},
		    [&](const Result &) { fallback_calls.fetch_add(1, std::memory_order_acq_rel); });
	});

	while (!in_claim.load(std::memory_order_acquire))
		std::this_thread::yield();

	std::thread cpu_thr([&]() {
		/* CPU unwinds while drain is inside on_drain_claimed_fn (e.g. NK integrity wait). */
		const CpuAction act = ctrl.cpu_on_unwind([&](const Result &res) {
			CHECK(draining_flag == 1, "claiming-race: draining_flag visible before CPU exit");
			CHECK(res.outcome == Outcome::CpuQuiesced, "claiming-race: outcome CpuQuiesced");
			cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
		});
		CHECK(act == CpuAction::ExitClaimed, "claiming-race: ExitClaimed");
	});

	std::this_thread::sleep_for(std::chrono::milliseconds(10));
	release_claim.store(true, std::memory_order_release);

	cpu_thr.join();
	drain_thr.join();

	CHECK(drain_res.outcome == Outcome::CpuQuiesced, "claiming-race: drain sees CpuQuiesced");
	CHECK(cpu_exit_calls.load(std::memory_order_acquire) == 1, "claiming-race: cpu exit once");
	CHECK(fallback_calls.load(std::memory_order_acquire) == 0, "claiming-race: fallback 0");
}

static void test_drain_races_cpu_leave()
{
	Controller ctrl;
	std::atomic<bool> stop_called(false);
	std::atomic<int> cpu_exit_calls(0);
	std::atomic<int> fallback_calls(0);

	CHECK(ctrl.cpu_enter(), "leave-race: cpu_enter");
	/* Normal unwind happened just before SIGTERM arrived. */
	CHECK(ctrl.cpu_on_unwind([&](const Result &) {
		cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
	}) == CpuAction::Continue, "leave-race: normal unwind before SIGTERM");

	Result drain_res{Outcome::DuplicateIgnored, 0, false};
	std::thread drain_thr([&]() {
		drain_res = ctrl.drain(
		    2000u,
		    [](bool) {},
		    [&]() { stop_called.store(true, std::memory_order_release); },
		    [&](const Result &) { fallback_calls.fetch_add(1, std::memory_order_acq_rel); });
	});

	while (!stop_called.load(std::memory_order_acquire))
		std::this_thread::yield();

	const CpuAction act = ctrl.cpu_leave([&](const Result &res) {
		CHECK(res.outcome == Outcome::CpuQuiesced, "leave-race: cpu_leave outcome CpuQuiesced");
		cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
	});
	CHECK(act == CpuAction::ExitClaimed, "leave-race: cpu_leave claims exit before Quit()");

	drain_thr.join();
	CHECK(drain_res.outcome == Outcome::CpuQuiesced, "leave-race: drain sees CpuQuiesced");
	CHECK(!drain_res.used_fallback, "leave-race: no fallback");
	CHECK(cpu_exit_calls.load(std::memory_order_acquire) == 1, "leave-race: cpu exit once");
	CHECK(fallback_calls.load(std::memory_order_acquire) == 0, "leave-race: fallback 0");
}

static void test_pre_cpu_init_stop_requested()
{
	Controller ctrl;
	std::atomic<bool> stop_noop_called(false);
	std::atomic<int> cpu_exit_calls(0);
	std::atomic<int> fallback_calls(0);

	CHECK(ctrl.cpu_enter(), "pre-init: cpu_enter");

	Result drain_res{Outcome::DuplicateIgnored, 0, false};
	std::thread drain_thr([&]() {
		/* ppc_cpu not yet published, so request_stop_fn is a no-op. */
		drain_res = ctrl.drain(
		    2000u,
		    [](bool) {},
		    [&]() { stop_noop_called.store(true, std::memory_order_release); },
		    [&](const Result &) { fallback_calls.fetch_add(1, std::memory_order_acq_rel); });
	});

	while (!stop_noop_called.load(std::memory_order_acquire))
		std::this_thread::yield();

	/* jump_to_rom() checks stop_requested() right after init_emul_ppc(). */
	CHECK(ctrl.stop_requested(), "pre-init: stop_requested true after no-op stop");
	const CpuAction act = ctrl.cpu_on_unwind([&](const Result &) {
		cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
	});
	CHECK(act == CpuAction::ExitClaimed, "pre-init: cpu_on_unwind claims exit");

	drain_thr.join();
	CHECK(drain_res.outcome == Outcome::CpuQuiesced, "pre-init: drain sees CpuQuiesced");
	CHECK(cpu_exit_calls.load(std::memory_order_acquire) == 1, "pre-init: cpu exit once");
	CHECK(fallback_calls.load(std::memory_order_acquire) == 0, "pre-init: fallback 0");
}

static void test_concurrent_drains_and_double_notify()
{
	/* Subcase A: 4 concurrent drain() calls against a live CPU + repeated CPU notify. */
	{
		Controller ctrl;
		std::atomic<bool> start(false);
		std::atomic<bool> spcflag(false);
		std::atomic<int> claim_calls(0);
		std::atomic<int> stop_calls(0);
		std::atomic<int> cpu_exit_calls(0);
		std::atomic<int> fallback_calls(0);
		std::atomic<int> quiesced_count(0);
		std::atomic<int> dup_count(0);

		CHECK(ctrl.cpu_enter(), "idemp-A: cpu_enter");
		std::thread cpu([&]() {
			while (!spcflag.load(std::memory_order_acquire))
				std::this_thread::yield();
			const CpuAction a1 = ctrl.cpu_on_unwind([&](const Result &) {
				cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
			});
			/* Double-notify idempotency: neither a second cpu_on_unwind nor cpu_leave
			 * may invoke the exit callback a second time. */
			const CpuAction a2 = ctrl.cpu_on_unwind([&](const Result &) {
				cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
			});
			const CpuAction a3 = ctrl.cpu_leave([&](const Result &) {
				cpu_exit_calls.fetch_add(1, std::memory_order_acq_rel);
			});
			CHECK(a1 == CpuAction::ExitClaimed, "idemp-A: first unwind ExitClaimed");
			CHECK(a2 == CpuAction::ExitClaimed, "idemp-A: second unwind ExitClaimed");
			CHECK(a3 == CpuAction::ExitClaimed, "idemp-A: leave after unwind ExitClaimed");
		});

		std::vector<std::thread> drainers;
		for (int i = 0; i < 4; ++i) {
			drainers.emplace_back([&]() {
				while (!start.load(std::memory_order_acquire))
					std::this_thread::yield();
				const Result r = ctrl.drain(
				    2000u,
				    [&](bool) { claim_calls.fetch_add(1, std::memory_order_acq_rel); },
				    [&]() {
					    stop_calls.fetch_add(1, std::memory_order_acq_rel);
					    spcflag.store(true, std::memory_order_release);
				    },
				    [&](const Result &) {
					    fallback_calls.fetch_add(1, std::memory_order_acq_rel);
				    });
				if (r.outcome == Outcome::CpuQuiesced)
					quiesced_count.fetch_add(1, std::memory_order_acq_rel);
				else if (r.outcome == Outcome::DuplicateIgnored)
					dup_count.fetch_add(1, std::memory_order_acq_rel);
			});
		}
		start.store(true, std::memory_order_release);
		for (auto &t : drainers) t.join();
		cpu.join();

		CHECK(quiesced_count.load() == 1, "idemp-A: exactly 1 winning drain");
		CHECK(dup_count.load() == 3, "idemp-A: 3 duplicate drains ignored");
		CHECK(claim_calls.load() == 1, "idemp-A: claim called once");
		CHECK(stop_calls.load() == 1, "idemp-A: stop requested once");
		CHECK(cpu_exit_calls.load() == 1, "idemp-A: cpu exit called exactly once");
		CHECK(fallback_calls.load() == 0, "idemp-A: fallback never called");
	}

	/* Subcase B: 4 concurrent drain() calls before CPU start -> exactly 1 fallback. */
	{
		Controller ctrl;
		std::atomic<bool> start(false);
		std::atomic<int> claim_calls(0);
		std::atomic<int> fallback_calls(0);
		std::atomic<int> not_started_count(0);
		std::atomic<int> dup_count(0);

		std::vector<std::thread> drainers;
		for (int i = 0; i < 4; ++i) {
			drainers.emplace_back([&]() {
				while (!start.load(std::memory_order_acquire))
					std::this_thread::yield();
				const Result r = ctrl.drain(
				    2000u,
				    [&](bool) { claim_calls.fetch_add(1, std::memory_order_acq_rel); },
				    []() {},
				    [&](const Result &) {
					    fallback_calls.fetch_add(1, std::memory_order_acq_rel);
				    });
				if (r.outcome == Outcome::NotStarted)
					not_started_count.fetch_add(1, std::memory_order_acq_rel);
				else if (r.outcome == Outcome::DuplicateIgnored)
					dup_count.fetch_add(1, std::memory_order_acq_rel);
			});
		}
		start.store(true, std::memory_order_release);
		for (auto &t : drainers) t.join();

		CHECK(not_started_count.load() == 1, "idemp-B: exactly 1 NotStarted winner");
		CHECK(dup_count.load() == 3, "idemp-B: 3 duplicates ignored");
		CHECK(claim_calls.load() == 1, "idemp-B: claim called once");
		CHECK(fallback_calls.load() == 1, "idemp-B: fallback called once");
	}
}

static void test_timeout_boundary_and_quit_race_stress()
{
	/* Stress 1: exact race between drain timing out and CPU unwinding:
	 * strictly ONE exit callback (either CPU or fallback) must execute. */
	for (int iter = 0; iter < 50; ++iter) {
		Controller ctrl;
		std::atomic<bool> cpu_ready(false);
		std::atomic<bool> stop_seen(false);
		std::atomic<int> cpu_exits(0);
		std::atomic<int> fallback_exits(0);

		std::thread cpu([&]() {
			if (!ctrl.cpu_enter()) return;
			cpu_ready.store(true, std::memory_order_release);
			while (!stop_seen.load(std::memory_order_acquire))
				std::this_thread::yield();
			if ((iter & 1) != 0)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			(void)ctrl.cpu_on_unwind([&](const Result &) {
				cpu_exits.fetch_add(1, std::memory_order_acq_rel);
			});
		});

		while (!cpu_ready.load(std::memory_order_acquire))
			std::this_thread::yield();

		const Result r = ctrl.drain(
		    1u,
		    [](bool) {},
		    [&]() { stop_seen.store(true, std::memory_order_release); },
		    [&](const Result &) { fallback_exits.fetch_add(1, std::memory_order_acq_rel); });

		cpu.join();

		const int total = cpu_exits.load() + fallback_exits.load();
		CHECK(total == 1, "stress-timeout: strictly one exit callback must run");
		if (r.outcome == Outcome::CpuQuiesced) {
			CHECK(cpu_exits.load() == 1 && fallback_exits.load() == 0,
			      "stress-timeout: CpuQuiesced matches cpu_exits==1");
		} else {
			CHECK(r.outcome == Outcome::LiveTimeout, "stress-timeout: other outcome must be LiveTimeout");
			CHECK(cpu_exits.load() == 0 && fallback_exits.load() == 1,
			      "stress-timeout: LiveTimeout matches fallback_exits==1");
		}
	}

	/* Stress 2: exact race between early Quit() (enter_quit from NotStarted) and drain():
	 * strictly ONE owner wins; when Quit() wins, drain never invokes claim or fallback. */
	for (int iter = 0; iter < 50; ++iter) {
		Controller ctrl;
		std::atomic<bool> start(false);
		std::atomic<int> quit_won(0);
		std::atomic<int> claim_calls(0);
		std::atomic<int> fallback_exits(0);

		std::thread quit_thr([&]() {
			while (!start.load(std::memory_order_acquire))
				std::this_thread::yield();
			if (ctrl.enter_quit())
				quit_won.fetch_add(1, std::memory_order_acq_rel);
		});

		Result r{Outcome::DuplicateIgnored, 0, false};
		std::thread drain_thr([&]() {
			while (!start.load(std::memory_order_acquire))
				std::this_thread::yield();
			r = ctrl.drain(
			    2000u,
			    [&](bool) { claim_calls.fetch_add(1, std::memory_order_acq_rel); },
			    []() {},
			    [&](const Result &) { fallback_exits.fetch_add(1, std::memory_order_acq_rel); });
		});

		start.store(true, std::memory_order_release);
		quit_thr.join();
		drain_thr.join();

		CHECK(quit_won.load() + fallback_exits.load() == 1,
		      "stress-quit: strictly one exit owner (Quit or drain)");
		if (quit_won.load() == 1) {
			CHECK(claim_calls.load() == 0, "stress-quit: Quit winner means claim never ran");
			CHECK(r.outcome == Outcome::AlreadyStopped,
			      "stress-quit: drain yields with AlreadyStopped");
		} else {
			CHECK(claim_calls.load() == 1, "stress-quit: drain winner ran claim once");
			CHECK(r.outcome == Outcome::NotStarted, "stress-quit: drain winner is NotStarted");
		}
	}
}

int main()
{
	test_cpu_quiesces_before_exit();
	test_cpu_stuck_timeout_fallback();
	test_cpu_not_started_immediate_and_parks_quit();
	test_cpu_already_stopped_yields_to_quit();
	test_early_quit_yields_drain();
	test_cpu_unwinds_during_drain_claiming();
	test_drain_races_cpu_leave();
	test_pre_cpu_init_stop_requested();
	test_concurrent_drains_and_double_notify();
	test_timeout_boundary_and_quit_race_stress();

	const int fails = g_failures.load(std::memory_order_acquire);
	if (fails != 0) {
		std::fprintf(stderr, "FAIL: test_ns_term_dump_drain (%d failures)\n", fails);
		return 1;
	}
	std::puts("PASS: ns_term_dump_drain bounded CPU-quiesce protocol");
	return 0;
}
