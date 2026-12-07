/* One CPU-owned observation mailbox. A timed-out request must never let a
 * late writer answer a later caller, or make the reporter read live CPU state.
 * Pending/Ready publish payloads; Writing/Abandoned reserve them for the CPU.
 * This is diagnostic host state only, not a guest interrupt or register write.
 */
#ifndef NS_CPU_STATE_SNAPSHOT_H
#define NS_CPU_STATE_SNAPSHOT_H
#include <atomic>
#include <stdint.h>
#include <string.h>

namespace ns_cpu_snapshot {
inline bool enabled(const char *s) { return s && !strcmp(s, "1"); }
struct TickView {
    uint32_t first, second;
    bool first_ok, second_ok;
};
struct Value {
    uint64_t request, cpu, ns;
    uint32_t pc, msr, srr0, srr1, dar, dsisr, lr, ctr, gpr[32];
    int depth;
    bool clock_ok, shadow;
    TickView primary_ticks, emulator_ticks;
};
class Mailbox {
    enum State { Idle, Reserved, Pending, Writing, Ready, Abandoned };
    std::atomic<unsigned> state_{Idle};
    uint64_t sequence_ = 0;
    Value value_ = {};
public:
    uint64_t request() {
        unsigned idle = Idle;
        if (!state_.compare_exchange_strong(idle, Reserved,
                std::memory_order_acquire)) return 0;
        value_ = {};
        const uint64_t request = ++sequence_;
        value_.request = request;
        state_.store(Pending, std::memory_order_release);
        return request;
    }
    bool claim() {
        unsigned pending = Pending;
        return state_.compare_exchange_strong(pending, Writing,
                std::memory_order_acquire);
    }
    // Only the CPU which claimed Writing may access or complete this payload.
    Value &writer_value() { return value_; }
    void complete() {
        unsigned writing = Writing;
        if (!state_.compare_exchange_strong(writing, Ready,
                std::memory_order_release))
            state_.store(Idle, std::memory_order_release); // abandoned writer
    }
    bool take(Value &out) {
        if (state_.load(std::memory_order_acquire) != Ready) return false;
        out = value_;
        state_.store(Idle, std::memory_order_release);
        return true;
    }
    // Sole requesting reader calls this after its bounded wait. Ready racing
    // the deadline is discarded, not relabelled as a timely observation.
    void cancel() {
        unsigned state = state_.load(std::memory_order_acquire);
        while (state == Pending || state == Writing || state == Ready) {
            const unsigned next = state == Writing ? Abandoned : Idle;
            if (state_.compare_exchange_weak(state, next,
                    std::memory_order_acq_rel)) return;
        }
    }
};
}
#endif
