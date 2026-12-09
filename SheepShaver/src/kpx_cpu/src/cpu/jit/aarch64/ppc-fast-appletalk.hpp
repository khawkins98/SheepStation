#ifndef PPC_FAST_APPLETALK_HPP
#define PPC_FAST_APPLETALK_HPP

#include <stdint.h>

namespace ns_fast_appletalk {

enum class Site { none, legacy_entry, shared_timer };
struct Match {
    Site site;
    uint32_t timer_offset;
    const uint8_t *timer_word;
};

static const uint32_t kLegacyHead = 0x3b400001u;
static const uint32_t kSharedHead = 0x809b000cu;

static inline uint32_t word(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* OTModl$ddp has two predecessors of this one private GetMyZone timer.
 * The extended-address path jumps past the six-instruction legacy prefix to
 * the shared setup (installed 9.2.2 PEF code +0x8318, versus +0x8300).
 * Matching only the prefix therefore misses a real call to the same timer.
 * Match both entry shapes, including the shared path's exact scheduling call;
 * never recognize a generic mi_timer call or alter the retry/completion chain.
 * Fetch must expose only bytes admitted for this compilation: a missing word
 * fails closed, with no flat-memory fallback. XLATE admits one fetch page;
 * ordinary contiguous RAM retains its existing cross-page fetch contract.
 * The timer immediate is checked by the caller, so an unknown value can be
 * reported as refused rather than mistaken for an absent signature. */
template<class Fetch>
static inline Match match(Fetch fetch)
{
    const Match none = {Site::none, 0, nullptr};
    const uint8_t *first = fetch(0);
    if (!first) return none;
    static const uint32_t legacy[8] = {
        kLegacyHead, 0x9b5e000au, 0x9b5e000bu, 0x9b3e000cu,
        0x807b000cu, 0x9b43000du, 0x809b000cu, 0x39200050u
    };
    static const uint32_t shared[10] = {
        kSharedHead, 0x39200050u, 0x7cfc2214u, 0, // li r4,500 (caller guard)
        0x38e7000du, 0x90fb0010u, 0x807f005cu, 0x8103000cu,
        0x91280000u, 0x48005541u
    };
    const uint32_t head = word(first);
    const bool is_legacy = head == legacy[0];
    if (!is_legacy && head != shared[0]) return none;
    const uint32_t count = is_legacy ? 8u : 10u;
    for (uint32_t i = 1; i < count; ++i) {
        const uint8_t *p = fetch(i * 4u);
        if (!p) return none;
        if ((is_legacy || i != 3u) &&
            word(p) != (is_legacy ? legacy[i] : shared[i]))
            return none;
    }
    const uint32_t offset = is_legacy ? 36u : 12u;
    const uint8_t *timer = fetch(offset);
    if (!timer) return none;
    return {is_legacy ? Site::legacy_entry : Site::shared_timer, offset, timer};
}

static inline const char *name(Site site)
{
    return site == Site::legacy_entry ? "legacy-entry" : "shared-timer";
}

} // namespace ns_fast_appletalk
#endif
