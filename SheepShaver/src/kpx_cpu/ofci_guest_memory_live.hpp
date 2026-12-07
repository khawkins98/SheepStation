#ifndef NEWSHEEP_OFCI_GUEST_MEMORY_LIVE_HPP
#define NEWSHEEP_OFCI_GUEST_MEMORY_LIVE_HPP
#include "ofci_guest_memory.h"
namespace newsheep { namespace nkdr {
/* Closed CPU provider. Setup supplies no registers, reader, host pointer or
 * epoch. Each ABI call captures the actual executing CPU and registered RAM.
 * Owner and bound OF context must share the serialized firmware/CPU lane. */
class OfciGuestMemoryLive {
public:
    OfciGuestMemoryLive();
    ~OfciGuestMemoryLive();
    const NsOfGuestMemoryProvider &provider() const;
    bool healthy_and_drained() const;
    bool can_seal() const;
    /* One-way firmware epoch transition, only after context AND provider drain.
     * It invalidates old authority without changing mapping/JIT policy. Later
     * authenticated RAM cohorts remain available for non-NVRAM OF services;
     * the separate durable NVRAM owner refuses firmware I/O after its seal. */
    bool retire_firmware();
private:
    struct Impl;
    Impl *impl_;
    OfciGuestMemoryLive(const OfciGuestMemoryLive &) = delete;
    OfciGuestMemoryLive &operator=(const OfciGuestMemoryLive &) = delete;
};
} }
#endif
