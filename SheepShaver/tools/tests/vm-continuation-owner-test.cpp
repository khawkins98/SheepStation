/* Verify the continuation adapter against the canonical Figment logical-extent
 * grammar without depending on the retired C5 machine test fixture. */
#include <assert.h>
#include <stdio.h>
#include "../../src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h"

static bool figment_logical_size(uint32_t tag, uint32_t raw, uint32_t *out) {
    uint32_t overhead = 12u + (tag & 0xffu);
    if (!out || (raw & 0x0fu) || raw <= overhead) return false;
    *out = raw - overhead;
    return true;
}

int main() {
    uint32_t logical = 0;
    const uint32_t raw_size = 0x7c20u;
    assert(ns_cont_logical_extent(0xab000004u, raw_size, &logical));
    assert(logical == 0x7c10u);
    assert(ns_cont_sheep_load(logical, 0xd5e69250u));
    assert(!ns_cont_sheep_load(raw_size, 0xd5e69250u));
    assert(!ns_cont_sheep_load(logical, 0xd5e69251u));
    for (unsigned correction = 0; correction < 256; ++correction) {
        for (unsigned raw = 0; raw < 1024; ++raw) {
            uint32_t x = 0, y = 0;
            uint32_t tag = 0xaba00000u | correction;
            bool real = figment_logical_size(tag, raw, &x);
            int shared = ns_cont_logical_extent(tag, raw, &y);
            assert(real == bool(shared));
            if (real) assert(x == y);
        }
    }
    puts("vm-continuation-owner: PASS (real heap producer logical7c10, raw7c20 refused, geometry parity)");
}
