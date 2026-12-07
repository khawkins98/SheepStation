#ifndef WP4_POLL_RETURN_LEASE_MODEL_H
#define WP4_POLL_RETURN_LEASE_MODEL_H

#include <cstdint>

// Fixture-only model for a future native-poll census. It accepts synthetic
// identities and a supplied word-validity flag, so it cannot authenticate
// runtime ownership, code, fault custody or any actual poll arrival.
namespace wp4_poll_return_lease {
struct Identity {
    uintptr_t owner;
    uintptr_t registers;
    uint64_t scope_serial;
    uint32_t depth;
    uint64_t invocation;
    uint64_t iteration;
    uint64_t allocation_epoch;
    uint64_t flush_generation;
    uint64_t fault_ordinal;
    uint32_t published_pc;
    uint32_t site;
};

inline bool valid(const Identity &x) {
    // Zero is reserved for missing ownership and counter identity. A
    // saturated fault counter cannot prove that no fault intervened.
    return x.owner && x.registers && x.scope_serial && x.depth &&
           x.invocation && x.iteration && x.allocation_epoch &&
           x.fault_ordinal != UINT64_MAX && x.site < 13;
}
inline bool same(const Identity &a, const Identity &b) {
    return a.owner == b.owner && a.registers == b.registers &&
           a.scope_serial == b.scope_serial && a.depth == b.depth &&
           a.invocation == b.invocation && a.iteration == b.iteration &&
           a.allocation_epoch == b.allocation_epoch &&
           a.flush_generation == b.flush_generation &&
           a.fault_ordinal == b.fault_ordinal &&
           a.published_pc == b.published_pc && a.site == b.site;
}

class Lease {
    enum class State { empty, raw_return, transferred };
    State state_ = State::empty;
    Identity identity_{};
public:
    Lease() = default;
    // A transferred state must have one owner: copying or moving would allow
    // the same synthetic return to be consumed by two independent objects.
    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;
    Lease(Lease &&) = delete;
    Lease &operator=(Lease &&) = delete;
    // Every call/unsupported route or nonlocal-exit reentry must invalidate
    // old custody; no C++ destructor is relied upon across longjmp.
    void invalidate() { state_ = State::empty; }
    void body() { invalidate(); }
    // A new call can mint a new lease even for an identical identity. This
    // model alone cannot prove that either call corresponds to a real return.
    bool raw_return(const Identity &identity) {
        invalidate();
        if (!valid(identity)) return false;
        identity_ = identity;
        state_ = State::raw_return;
        return true;
    }
    // This must only be called at the immediately executed post-fn statement.
    // An emitter marker, or a nonlocal exit skipping that statement, cannot
    // mint a transferred lease. Here word validity is a synthetic input;
    // no actual code-word read or return is established by this model.
    bool normal_return(const Identity &actual, bool words_valid) {
        const bool accept = state_ == State::raw_return && words_valid &&
                            valid(actual) && same(identity_, actual);
        state_ = accept ? State::transferred : State::empty;
        return accept;
    }
    // Consume before the existing check even if the flags are empty. Always
    // clear on mismatch as well, so a later check cannot borrow this lease.
    bool consume(const Identity &actual, bool words_valid) {
        const bool accept = state_ == State::transferred && words_valid &&
                            valid(actual) && same(identity_, actual);
        invalidate();
        return accept;
    }
};
} // namespace wp4_poll_return_lease
#endif
