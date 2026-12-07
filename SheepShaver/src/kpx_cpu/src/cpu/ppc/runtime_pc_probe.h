/* Host-only one-shot publication for a relocated-code entry observer.
 * A target is immutable once accepted: readers cannot combine a new PC with
 * an old request nonce. This does not authenticate guest code or establish
 * coverage of interpreter/chained-JIT execution; the caller owns those checks.
 */
#ifndef NEWSHEEP_RUNTIME_PC_PROBE_H
#define NEWSHEEP_RUNTIME_PC_PROBE_H

#include <atomic>
#include <stdint.h>

class RuntimePCProbeRequest {
public:
    enum Result { DISABLED, INVALID, ACCEPTED, ALREADY_REGISTERED };

    Result publish(bool enabled, uint32_t pc, uint32_t nonce) {
        if (!enabled) return DISABLED;
        if (!pc || (pc & 3) || !nonce) return INVALID;
        uint64_t empty = 0;
        const uint64_t request = (uint64_t(nonce) << 32) | pc;
        return request_.compare_exchange_strong(empty, request,
                    std::memory_order_release, std::memory_order_relaxed)
            ? ACCEPTED : ALREADY_REGISTERED;
    }

    uint64_t snapshot() const {
        return request_.load(std::memory_order_acquire);
    }

private:
    std::atomic<uint64_t> request_{0};
};

#endif
