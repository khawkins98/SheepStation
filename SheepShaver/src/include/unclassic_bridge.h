// FE67 v3 host dispatch bridge. Accessed on the emulation thread.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unclassic_sessions.h"

class UnclassicBridge {
    UnclassicSessions sessions;

public:
    void set_mem_ops(const Uc3GuestMemOps &ops) {
        sessions.set_mem_ops(ops);
    }

    uint32_t active_sessions() const { return sessions.active_sessions(); }
#ifdef __APPLE__
    void collectActivePeerPages(Uc3PeerPageFilter &out) const {
        sessions.collectActivePeerPages(out);
    }
#endif
    size_t total_rx_buffered() const { return sessions.total_rx_buffered(); }
    size_t peak_rx_buffered() const { return sessions.peak_rx_buffered(); }

    void reset() {
        sessions.reset();
    }

    template<size_t N>
    bool dispatch(const char *msg, size_t len, uint32_t (&d)[N]) {
        static_assert(N >= 4, "FE67 v3 reply needs D0..D3");
        if (len >= UC3_MAGIC_LEN && !memcmp(msg, UC3_MAGIC, UC3_MAGIC_LEN)) {
            sessions.dispatch(msg, len, d);
            return true;
        }
        return false;
    }
};
