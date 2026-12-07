/*
 *  ns_term_dump_drain.h - bounded CPU-quiesce protocol for NS_TERM_DUMP drain (#2974)
 *
 *  PROBLEM (#2974 item 3).  Historically, ns_term_dump_drain() handled SIGTERM on
 *  its dedicated sigwait thread by calling exit(1) directly while the CPU thread
 *  was still executing guest code.  Although sigwait avoided async-signal-unsafe
 *  stdio inside a signal handler, the entire atexit dump chain still ran off-thread
 *  concurrently with a live CPU mutating guest RAM and emulator state.
 *
 *  PROTOCOL.  Coordinate the drain thread, CPU/main thread, and Quit() through a
 *  bounded-wait state machine with strict single-owner exit arbitration:
 *
 *    1. Before emul_func() starts, state is NotStarted.  If SIGTERM arrives before
 *       Quit() begins, drain transitions NotStarted -> FallbackExit immediately
 *       (wait_ms=0, cpu=not-started, owner=drain-thread), runs on_drain_claimed_fn
 *       (sets g_ns_term_draining=1), and runs off-thread fallback exit(1).  Any
 *       subsequent cpu_enter() or enter_quit() returns false and parks.
 *    2. When emul_func() enters, cpu_enter() transitions NotStarted -> Running.
 *    3. When SIGTERM arrives while Running, drain transitions Running -> DrainClaiming
 *       (locking out Quit() and duplicate drains), runs on_drain_claimed_fn(true)
 *       outside the lock (sets g_ns_term_draining=1 and runs the 250 ms NK integrity
 *       request while the CPU is still live to answer it), then transitions
 *       DrainClaiming -> DrainRequested with stop_requested=true (seq_cst), invokes
 *       request_stop_fn() (ns_request_cpu_exec_return(), NsCpuRef-guarded), and
 *       waits up to timeout_ms (default 2000 ms) on a condition variable.
 *    4. When the CPU unwinds out of emul_ppc() (or observes stop_requested() in
 *       jump_to_rom() right after init_emul_ppc()), cpu_on_unwind() / cpu_leave()
 *       waits out any in-progress DrainClaiming, then atomically transitions
 *       DrainRequested -> CpuQuiesced, records wait_ms, notifies drain, and runs
 *       the receipt + exit(1) ON THE CPU THREAD BEFORE Quit() unmaps guest RAM.
 *       Drain wakes, observes CpuQuiesced, skips fallback exit, and returns.
 *    5. If the CPU fails to unwind within timeout_ms (wedged/stuck), drain
 *       atomically transitions DrainRequested -> FallbackExit (cpu=live-timeout,
 *       owner=drain-thread) and runs the off-thread fallback exit(1) so shutdown
 *       never hangs.  A late-unwinding CPU or enter_quit() sees FallbackExit and
 *       parks without entering Quit() or calling exit() twice.
 *    6. Quit() ownership arbitration: enter_quit() at the top of Quit() claims
 *       QuitOwnsExit from NotStarted, AlreadyStopped, or Running; if drain already
 *       owns exit (DrainClaiming/DrainRequested/CpuQuiesced/FallbackExit),
 *       enter_quit() returns false and Quit() parks.  Conversely, if drain arrives
 *       after cpu_leave() (AlreadyStopped) or after enter_quit() (QuitOwnsExit),
 *       drain does NOT set g_ns_term_draining=1 and does NOT call exit(1); it
 *       returns Outcome::AlreadyStopped (wait_ms=0, owner=quit-thread) so Quit()
 *       finishes teardown exclusively with its genuine exit code.
 *    7. Duplicate/concurrent drain() calls and repeated CPU unwind notifications
 *       are idempotent: at most one exit owner ever runs across all threads.
 *
 *  WHAT THIS DOES NOT CLAIM.  Unit tests verify this state machine under plain,
 *  ASan/UBSan and TSan; real-emulator boot/teardown timing remains unmeasured here.
 */

#ifndef NS_TERM_DUMP_DRAIN_H
#define NS_TERM_DUMP_DRAIN_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>

namespace ns_term_drain {

static const uint32_t kDefaultQuiesceTimeoutMs = 2000u;

enum class Outcome {
	CpuQuiesced,
	LiveTimeout,
	NotStarted,
	AlreadyStopped,
	DuplicateIgnored
};

enum class CpuAction {
	Continue,
	ExitClaimed,
	Park
};

struct Result {
	Outcome outcome;
	uint64_t wait_ms;
	bool used_fallback;

	const char *cpu_label() const
	{
		switch (outcome) {
		case Outcome::CpuQuiesced:      return "quiesced";
		case Outcome::LiveTimeout:      return "live-timeout";
		case Outcome::NotStarted:       return "not-started";
		case Outcome::AlreadyStopped:   return "already-stopped";
		case Outcome::DuplicateIgnored: return "duplicate";
		}
		return "unknown";
	}

	const char *owner_label() const
	{
		switch (outcome) {
		case Outcome::CpuQuiesced:      return "cpu-thread";
		case Outcome::LiveTimeout:
		case Outcome::NotStarted:       return "drain-thread";
		case Outcome::AlreadyStopped:   return "quit-thread";
		case Outcome::DuplicateIgnored: return "none";
		}
		return "unknown";
	}
};

static inline void format_receipt(const Result &res, char *buf, size_t buf_size)
{
	if (!buf || buf_size == 0)
		return;
	std::snprintf(buf, buf_size,
	              "[TERM-DUMP] quiesce cpu=%s wait_ms=%llu owner=%s",
	              res.cpu_label(),
	              static_cast<unsigned long long>(res.wait_ms),
	              res.owner_label());
}

class Controller {
public:
	typedef std::chrono::steady_clock Clock;

	Controller()
		: state_(State::NotStarted),
		  stop_requested_(false),
		  latched_result_{Outcome::DuplicateIgnored, 0, false},
		  drain_seen_(false),
		  parked_release_(false),
		  has_quit_owner_(false)
	{}

	/* Called by the CPU/main thread when entering emul_func().
	 * Returns true if the CPU may run guest code; false if drain or Quit() already
	 * claimed exit before the CPU started (caller must park). */
	bool cpu_enter()
	{
		std::lock_guard<std::mutex> lk(mu_);
		if (state_ == State::NotStarted) {
			state_ = State::Running;
			return true;
		}
		if (state_ == State::Running)
			return true;
		return false;
	}

	/* Lock-free seq_cst check paired with ns_cpu_install()'s seq_cst publish in
	 * jump_to_rom() so a drain arriving before ppc_cpu exists is never lost. */
	bool stop_requested() const
	{
		return stop_requested_.load(std::memory_order_seq_cst);
	}

	/* True while the CPU is actively in emul_func() and not yet draining/stopped. */
	bool cpu_is_running() const
	{
		std::lock_guard<std::mutex> lk(mu_);
		return state_ == State::Running;
	}

	/* Called at the very top of Quit() before exit_emul_ppc()/vm_mac_release().
	 * Returns true if Quit() owns teardown exclusively; false if drain (or another
	 * thread's Quit()) already owns process exit (caller must park). */
	bool enter_quit()
	{
		std::lock_guard<std::mutex> lk(mu_);
		switch (state_) {
		case State::NotStarted:
		case State::AlreadyStopped:
		case State::Running:
			state_ = State::QuitOwnsExit;
			has_quit_owner_ = true;
			quit_owner_tid_ = std::this_thread::get_id();
			return true;
		case State::QuitOwnsExit:
			/* Same-thread reentrant Quit() proceeds; another thread parks. */
			return has_quit_owner_ && quit_owner_tid_ == std::this_thread::get_id();
		case State::DrainClaiming:
		case State::DrainRequested:
		case State::CpuQuiesced:
		case State::FallbackExit:
			return false;
		}
		return false;
	}

	/* Called by the CPU/main thread right after jump_to_rom() returns.
	 * If DrainClaiming: waits briefly for DrainClaiming -> DrainRequested so
	 * g_ns_term_draining is published before exit(1).
	 * If DrainRequested: atomically claims exit on the CPU thread, wakes drain,
	 * invokes cpu_exit_fn(res), and returns CpuAction::ExitClaimed.
	 * If FallbackExit or QuitOwnsExit: another owner owns exit; returns Park.
	 * If Running: normal unwind (guest POWERDOWN/RESET/force-quit); returns Continue. */
	template <typename ExitFn>
	CpuAction cpu_on_unwind(ExitFn &&cpu_exit_fn)
	{
		return cpu_check_drain(false, static_cast<ExitFn &&>(cpu_exit_fn));
	}

	/* Called by the CPU/main thread just before emul_func() returns to Quit().
	 * If Running: transitions to AlreadyStopped and returns Continue.
	 * If DrainClaiming/DrainRequested: claims exit on the CPU thread before Quit().
	 * If FallbackExit/QuitOwnsExit: returns Park so Quit() does not race exit(1). */
	template <typename ExitFn>
	CpuAction cpu_leave(ExitFn &&cpu_exit_fn)
	{
		return cpu_check_drain(true, static_cast<ExitFn &&>(cpu_exit_fn));
	}

	/* Called by the SIGTERM drain thread (non-native-wire NS_TERM_DUMP path).
	 * - If AlreadyStopped or QuitOwnsExit: yields to Quit() without calling
	 *   on_drain_claimed_fn, request_stop_fn, or fallback_exit_fn; returns
	 *   Outcome::AlreadyStopped (wait_ms=0, owner=quit-thread).
	 * - If NotStarted: claims FallbackExit immediately (wait_ms=0), calls
	 *   on_drain_claimed_fn(false) and fallback_exit_fn(res).
	 * - If Running: claims DrainClaiming, calls on_drain_claimed_fn(true) while
	 *   the CPU is live, transitions to DrainRequested, calls request_stop_fn(),
	 *   waits up to timeout_ms, and calls fallback_exit_fn(res) ONLY on timeout.
	 * - Concurrent/duplicate calls return Outcome::DuplicateIgnored idempotently. */
	template <typename ClaimFn, typename StopFn, typename ExitFn>
	Result drain(uint32_t timeout_ms,
	             ClaimFn &&on_drain_claimed_fn,
	             StopFn &&request_stop_fn,
	             ExitFn &&fallback_exit_fn)
	{
		Result res{Outcome::DuplicateIgnored, 0, false};
		enum class Mode { Duplicate, YieldToQuit, ImmediateFallback, QuiesceRunning };
		Mode mode = Mode::Duplicate;

		{
			std::lock_guard<std::mutex> lk(mu_);
			if (drain_seen_)
				return Result{Outcome::DuplicateIgnored, 0, false};
			switch (state_) {
			case State::NotStarted:
				drain_seen_ = true;
				state_ = State::FallbackExit;
				stop_requested_.store(true, std::memory_order_seq_cst);
				res = Result{Outcome::NotStarted, 0, true};
				latched_result_ = res;
				mode = Mode::ImmediateFallback;
				break;
			case State::AlreadyStopped:
			case State::QuitOwnsExit:
				drain_seen_ = true;
				res = Result{Outcome::AlreadyStopped, 0, false};
				latched_result_ = res;
				mode = Mode::YieldToQuit;
				break;
			case State::Running:
				drain_seen_ = true;
				state_ = State::DrainClaiming;
				mode = Mode::QuiesceRunning;
				break;
			case State::DrainClaiming:
			case State::DrainRequested:
			case State::CpuQuiesced:
			case State::FallbackExit:
				return Result{Outcome::DuplicateIgnored, 0, false};
			}
		}

		if (mode == Mode::YieldToQuit)
			return res;

		if (mode == Mode::ImmediateFallback) {
			on_drain_claimed_fn(false);
			fallback_exit_fn(res);
			return res;
		}

		/* DrainClaiming: run pre-stop claim work (set g_ns_term_draining=1,
		 * bounded NK integrity snapshot) while the CPU is still live. */
		on_drain_claimed_fn(true);

		Clock::time_point deadline;
		{
			std::lock_guard<std::mutex> lk(mu_);
			state_ = State::DrainRequested;
			drain_start_ = Clock::now();
			deadline = drain_start_ + std::chrono::milliseconds(timeout_ms);
			stop_requested_.store(true, std::memory_order_seq_cst);
			cv_.notify_all();
		}

		request_stop_fn();

		bool take_fallback = false;
		{
			std::unique_lock<std::mutex> lk(mu_);
			cv_.wait_until(lk, deadline, [this]() {
				return state_ != State::DrainRequested;
			});
			if (state_ == State::CpuQuiesced) {
				res = latched_result_;
			} else if (state_ == State::DrainRequested) {
				const uint64_t waited = elapsed_ms(drain_start_, Clock::now());
				state_ = State::FallbackExit;
				res = Result{Outcome::LiveTimeout, waited, true};
				latched_result_ = res;
				take_fallback = true;
			} else {
				res = latched_result_;
			}
		}

		if (take_fallback)
			fallback_exit_fn(res);
		return res;
	}

	/* Block quietly until process termination (used when another owner already
	 * claimed exit(1) so Quit() or a late CPU does not race teardown). */
	void park_until_process_exit()
	{
		std::unique_lock<std::mutex> lk(mu_);
		cv_.wait(lk, [this]() { return parked_release_; });
	}

	/* Test-only release hook so unit tests can join a parked thread cleanly. */
	void release_parked_for_test()
	{
		std::lock_guard<std::mutex> lk(mu_);
		parked_release_ = true;
		cv_.notify_all();
	}

private:
	enum class State {
		NotStarted,
		Running,
		DrainClaiming,
		DrainRequested,
		CpuQuiesced,
		FallbackExit,
		AlreadyStopped,
		QuitOwnsExit
	};

	static uint64_t elapsed_ms(Clock::time_point start, Clock::time_point end)
	{
		if (end <= start)
			return 0;
		return static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count());
	}

	template <typename ExitFn>
	CpuAction cpu_check_drain(bool leaving, ExitFn &&cpu_exit_fn)
	{
		Result res{Outcome::DuplicateIgnored, 0, false};
		bool claimed = false;
		CpuAction action = CpuAction::Continue;

		{
			std::unique_lock<std::mutex> lk(mu_);
			if (state_ == State::DrainClaiming) {
				cv_.wait(lk, [this]() { return state_ != State::DrainClaiming; });
			}
			switch (state_) {
			case State::Running:
				if (leaving)
					state_ = State::AlreadyStopped;
				action = CpuAction::Continue;
				break;
			case State::DrainRequested:
				res = Result{Outcome::CpuQuiesced, elapsed_ms(drain_start_, Clock::now()), false};
				state_ = State::CpuQuiesced;
				latched_result_ = res;
				claimed = true;
				action = CpuAction::ExitClaimed;
				cv_.notify_all();
				break;
			case State::CpuQuiesced:
				/* Idempotent on repeated notification: do not run exit callback twice. */
				action = CpuAction::ExitClaimed;
				break;
			case State::FallbackExit:
			case State::QuitOwnsExit:
				action = CpuAction::Park;
				break;
			case State::NotStarted:
			case State::AlreadyStopped:
			case State::DrainClaiming:
				action = CpuAction::Continue;
				break;
			}
		}

		if (claimed)
			cpu_exit_fn(res);
		return action;
	}

	mutable std::mutex mu_;
	std::condition_variable cv_;
	State state_;
	std::atomic<bool> stop_requested_;
	Clock::time_point drain_start_;
	Result latched_result_;
	bool drain_seen_;
	bool parked_release_;
	bool has_quit_owner_;
	std::thread::id quit_owner_tid_;

	Controller(const Controller &);
	Controller &operator=(const Controller &);
};

} /* namespace ns_term_drain */

#endif /* NS_TERM_DUMP_DRAIN_H */
