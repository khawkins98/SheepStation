// Bounded ownership for the opt-in census reentry experiment. A nested caller's
// FE41 must not authenticate the outer call merely because the PC is identical.
#ifndef NS_PROCESS_CENSUS_ENTRY_DIAG_H
#define NS_PROCESS_CENSUS_ENTRY_DIAG_H
#include <stdint.h>

// Admit only known thunk descriptors; guest-owned query code is immutable.
// A recognized length alone cannot label another selector's bytes. These
// bounds do not establish guest translation or writable memory permissions.
inline const char *ns_process_census_selector_name(unsigned selector) {
    switch (selector) {
    case 0: return "RTS";
    case 0x37: return "GetCurrentProcess";
    case 0x38: return "GetNextProcess";
    case 0x39: return "GetFrontProcess";
    case 0x3a: return "GetProcessInformation";
    default: return "unsupported";
    }
}
inline bool ns_process_census_diag_code_size(uint32_t size) {
    return size == 2 || size == 16 || size == 38 || size == 44 ||
           size == 42 || size == 48 || size == 76;
}
inline bool ns_process_census_diag_request(unsigned kind, unsigned selector,
    uint32_t code, uint32_t size, uint32_t scratch, uint32_t span) {
    if (!code || (code & 1) || !scratch || uint64_t(code) + size > 0x100000000ull ||
        uint64_t(scratch) + span > 0x100000000ull) return false;
    if (kind == 0) return selector == 0 && size == 2 && span == 410;
    if (kind != 1) return false;
    if (selector == 0x37 && size == 16 && span == 410) return true; // historical SheepMem arm
    if (scratch & 3u) return false;
    if (selector == 0x37 && size == 48 && span == 24) return true; // W26 current-only
    if (span != 240) return false;
    return (selector == 0x37 && size == 38) || (selector == 0x38 && size == 44) ||
           (selector == 0x39 && size == 42) || (selector == 0x3a && size == 76);
}

struct NSProcessCensusEntryDiagState {
    uint32_t code = 0;
    unsigned depth = 0;
    bool active = false, entered = false, sentinel = false, returned = false;
    bool enter(uint32_t entry, unsigned outer_depth) {
        if (!active || entered || entry != code) return false;
        entered = true; depth = outer_depth + 1; return true;
    }
    void observe_return(uint32_t pc, unsigned current_depth) {
        if (active && entered && current_depth == depth && pc == 0x284c)
            sentinel = true;
    }
    bool complete() const { return active && entered && sentinel && returned; }
};

// ROM 9.0.1's RTS handler loads the return PC before it advances A7. Pair the
// real instruction with its successor; an identical FE41 from another depth,
// an attempted load, or a later register sample cannot certify this observer.
struct NSProcessCensusRTSControl {
    uint32_t sp = 0;
    bool pending = false, loaded = false, escaped = false;
    void before(uint32_t pc, uint32_t op, uint32_t a7, bool owner) {
        pending = owner && pc == 0x680a73a8 && op == 0x83010000 && a7 == sp;
    }
    void after(uint32_t pc, uint32_t op, uint32_t next, uint32_t a7,
               uint32_t target, bool owner) {
        if (pending && owner && pc == 0x680a73a8 && op == 0x83010000 &&
            next == 0x680a73ac && a7 == sp && target == 0x284c) loaded = true;
        pending = false;
    }
    bool complete() const { return loaded && !escaped; }
};

// Only scalar integer stores are covered. This decoder does not claim coverage
// of vector, floating-point, string/multiple, host-helper or cached-lane writes.
// EA arithmetic wraps like PPC32; a store spanning the address-space end is
// refused so an observer read can never cross into unrelated host memory.
inline bool ns_process_census_scalar_store(uint32_t op, const uint32_t *r,
                                           uint32_t &ea, unsigned &width) {
    const unsigned primary = op >> 26, ra = (op >> 16) & 31;
    const uint32_t base = ra ? r[ra] : 0;
    width = 0;
    if (primary == 36 || primary == 37) width = 4;
    if (primary == 38 || primary == 39) width = 1;
    if (primary == 44 || primary == 45) width = 2;
    if (width) ea = base + int16_t(op);
    else if (primary == 31) {
        const unsigned xo = (op >> 1) & 1023;
        if (xo == 151 || xo == 183 || xo == 150 || xo == 662) width = 4;
        if (xo == 215 || xo == 247) width = 1;
        if (xo == 407 || xo == 439 || xo == 918) width = 2;
        if (width) ea = base + r[(op >> 11) & 31];
    }
    return width && uint64_t(ea) + width <= 0x100000000ull;
}

#if EMULATED_PPC || defined(NS_PROCESS_CENSUS_DIAG_TEST)
extern "C" bool ns_process_census_diag_begin(unsigned kind, uint32_t code,
    uint32_t size, uint32_t scratch, uint32_t scratch_size, unsigned selector);
extern "C" bool ns_process_census_diag_end(void);
extern bool ns_process_census_fault_diag_active;
extern bool ns_process_census_native_diag_active;
extern "C" void ns_process_census_diag_instruction(uint32_t pc, uint32_t op,
                                                  unsigned depth, bool after);
extern "C" void ns_process_census_diag_route(uint32_t pc, unsigned depth);
extern "C" void ns_process_census_diag_block(uint32_t pc, uint32_t end,
    unsigned instructions, unsigned depth, bool after);
#else
static inline bool ns_process_census_diag_begin(unsigned, uint32_t, uint32_t,
    uint32_t, uint32_t, unsigned) { return false; }
static inline bool ns_process_census_diag_end(void) { return false; }
#endif
#endif
