/* WP3 stage 5: count native arena memory attempts without guest writes.
 *
 * A JIT address-former runs before the memory operation. Its count therefore
 * includes faulting/retried attempts and is not a retired-instruction count.
 * An arena access is a witness only for its own reporting window; it does not
 * certify accesses routed through the interpreter or another engine.
 */
#ifndef NS_WP3_ARENA_CENSUS_H
#define NS_WP3_ARENA_CENSUS_H

#include <stdint.h>

struct NsWp3ArenaCensus {
    /* [0] read, [1] write; native attempts from arena-compiled PCs only. */
    uint64_t refused_sites; /* unsupported codegen sites: counts are incomplete */
    uint64_t attempts[2];
    uint64_t canonical_attempts[2];
    uint64_t canonical_forge[2];
    uint64_t canonical_edp[2];
    uint64_t forge_window[2]; /* access intersects [0x68ff0000,0x69000000) */
    uint64_t edp_page[2];     /* access intersects [0x68fff000,0x69000000) */
};

/* One object across translation units: the JIT writes it and the tripwire
 * reports it. The report is a sampled diagnostic, not synchronization. */
inline NsWp3ArenaCensus &ns_wp3_arena_census() { static NsWp3ArenaCensus c = {}; return c; }

/* Use widened end arithmetic: an access wrapping the 32-bit EA space must not
 * masquerade as an ordinary low-address access. Callers must account for the
 * architecture's actual split/retry semantics separately. */
static inline bool ns_wp3_arena_overlap(uint32_t ea, uint32_t width,
                                        uint32_t lo, uint64_t hi)
{
    return width && (uint64_t)ea < hi && (uint64_t)ea + width > lo;
}

static inline void ns_wp3_arena_note(NsWp3ArenaCensus &c, uint32_t ea,
                                     uint32_t width, bool store)
{
    if (!width) return;  /* malformed sites do not make the witness live */
    const int side = store ? 1 : 0;
    ++c.attempts[side];
    if (ns_wp3_arena_overlap(ea, width, 0x68ff0000u, 0x69000000u))
        ++c.forge_window[side];
    if (ns_wp3_arena_overlap(ea, width, 0x68fff000u, 0x69000000u))
        ++c.edp_page[side];
}
#endif
