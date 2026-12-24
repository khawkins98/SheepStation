/*
 *  ns_ui_snapshot_mailbox.h - Lock-free CPU-thread mailbox for UI snapshots
 *
 *  Allows an RPC or host thread to request a guest UI snapshot without
 *  reading guest memory cross-thread. The CPU thread checks has_pending()
 *  with a single relaxed atomic load when idle (zero overhead when no
 *  request is in flight) and services pending requests safely at a guest
 *  safe point.
 */

#ifndef NS_UI_SNAPSHOT_MAILBOX_H
#define NS_UI_SNAPSHOT_MAILBOX_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

namespace ns_ui_snapshot {

struct RequestOptions {
    bool wants_processes = false;
    bool wants_ownership = false;
    bool dialog_text = false;
    bool contract_phase = false;
    bool requires_idle() const { return wants_processes || wants_ownership; }
};

struct Mailbox {
    enum class State : uint8_t {
        Idle = 0,
        Reserved = 1,
        Pending = 2,
        Writing = 3,
        Ready = 4,
        Abandoned = 5,
    };

    // Reserve the mailbox and publish a request. If caller_nonce is non-empty,
    // that nonce is echoed; otherwise a unique per-request sequence nonce is
    // generated. Returns false if a prior request or cleanup is still active.
    bool request(const std::string &caller_nonce,
                 std::string *effective_nonce = nullptr,
                 const RequestOptions &options = RequestOptions{}) {
        State expected = State::Idle;
        if (!state_.compare_exchange_strong(expected, State::Reserved,
                                            std::memory_order_acq_rel)) {
            return false;
        }
        uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (!caller_nonce.empty()) {
            nonce_ = caller_nonce;
        } else {
            nonce_ = "rpc-" + std::to_string(seq);
        }
        if (effective_nonce) {
            *effective_nonce = nonce_;
        }
        options_ = options;
        began_ = std::chrono::steady_clock::now();
        reply_.clear();
        state_.store(State::Pending, std::memory_order_release);
        return true;
    }

    // Zero-overhead idle check on the CPU thread.
    bool has_pending() const {
        return state_.load(std::memory_order_relaxed) == State::Pending;
    }

    State state() const {
        return state_.load(std::memory_order_acquire);
    }

    // CPU thread: claim a Pending request and transition to Writing.
    // Optioned requests (processes/ownership) require Execute68k in MODE_EMUL_OP
    // (`idle_seam == true`); check_spcflags (`idle_seam == false`) leaves them
    // Pending for the next OP_IDLE_TIME safe point.
    bool claim_for_cpu(bool idle_seam) {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_.load(std::memory_order_acquire) != State::Pending) {
            return false;
        }
        if (!idle_seam && options_.requires_idle()) {
            return false;
        }
        State expected = State::Pending;
        return state_.compare_exchange_strong(expected, State::Writing,
                                              std::memory_order_acq_rel);
    }

    // Backwards-compatible helper for callers/tests servicing from an idle seam.
    bool claim() {
        return claim_for_cpu(true);
    }

    // Valid only between claim() == true and complete()/defer_to_pending().
    const std::string &writer_nonce() const {
        return nonce_;
    }

    const RequestOptions &writer_options() const {
        return options_;
    }

    std::chrono::steady_clock::time_point writer_began() const {
        return began_;
    }

    // Valid only between claim() == true and complete()/defer_to_pending().
    std::string &writer_reply() {
        return reply_;
    }

    // CPU thread: return a Writing request back to Pending when foreground
    // ownership defers, preserving began_ for the 2.5s budget; or clean up
    // if the requester already abandoned it.
    bool defer_to_pending() {
        std::lock_guard<std::mutex> lk(mu_);
        State expected = State::Writing;
        if (state_.compare_exchange_strong(expected, State::Pending,
                                           std::memory_order_acq_rel)) {
            reply_.clear();
            return true;
        }
        nonce_.clear();
        options_ = RequestOptions{};
        std::string().swap(reply_);
        state_.store(State::Idle, std::memory_order_release);
        return false;
    }

    // CPU thread: publish Ready reply, or clean up if requester abandoned.
    bool complete() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            State expected = State::Writing;
            if (state_.compare_exchange_strong(expected, State::Ready,
                                               std::memory_order_acq_rel)) {
                cv_.notify_all();
                return true;
            }
        }
        // Abandoned while Writing: free reply storage and reopen mailbox.
        nonce_.clear();
        options_ = RequestOptions{};
        std::string().swap(reply_);
        state_.store(State::Idle, std::memory_order_release);
        return false;
    }

    // Requester thread: wait up to timeout_ms for Ready.
    bool wait_ready(uint32_t timeout_ms) {
        if (state_.load(std::memory_order_acquire) == State::Ready) {
            return true;
        }
        std::unique_lock<std::mutex> lk(mu_);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        return cv_.wait_until(lk, deadline, [this] {
            return state_.load(std::memory_order_acquire) == State::Ready;
        });
    }

    // Requester thread: move the Ready reply out and reset mailbox to Idle.
    bool take(std::string &out_reply) {
        std::lock_guard<std::mutex> lk(mu_);
        State expected = State::Ready;
        if (!state_.compare_exchange_strong(expected, State::Reserved,
                                            std::memory_order_acq_rel)) {
            return false;
        }
        out_reply = std::move(reply_);
        nonce_.clear();
        options_ = RequestOptions{};
        std::string().swap(reply_);
        state_.store(State::Idle, std::memory_order_release);
        return true;
    }

    // Requester thread: cancel a timed-out or interrupted request.
    // Returns true if a CPU writer was active (State::Writing -> Abandoned),
    // false if the slot was already cleared back to Idle.
    bool cancel() {
        std::lock_guard<std::mutex> lk(mu_);
        State s = state_.load(std::memory_order_acquire);
        while (s == State::Pending || s == State::Ready || s == State::Writing) {
            if (s == State::Pending || s == State::Ready) {
                if (state_.compare_exchange_weak(s, State::Reserved,
                                                 std::memory_order_acq_rel)) {
                    nonce_.clear();
                    options_ = RequestOptions{};
                    std::string().swap(reply_);
                    state_.store(State::Idle, std::memory_order_release);
                    return false;
                }
            } else {
                if (state_.compare_exchange_weak(s, State::Abandoned,
                                                 std::memory_order_acq_rel)) {
                    return true;
                }
            }
        }
        return false;
    }

private:
    std::atomic<State> state_{State::Idle};
    std::atomic<uint64_t> seq_{0};
    std::mutex mu_;
    std::condition_variable cv_;
    std::string nonce_;
    RequestOptions options_;
    std::chrono::steady_clock::time_point began_;
    std::string reply_;
};

} // namespace ns_ui_snapshot

#endif // NS_UI_SNAPSHOT_MAILBOX_H
