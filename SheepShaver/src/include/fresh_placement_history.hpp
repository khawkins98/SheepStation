/* Fresh process-first placement HISTORY, never memory-access authority.
 * Only effectful platform creators and the actual placement operations mint
 * entries. Negative lifecycle observations may only revoke. No CI consumer. */
#ifndef NS_FRESH_PLACEMENT_HISTORY_HPP
#define NS_FRESH_PLACEMENT_HISTORY_HPP
#include <stdint.h>
#include <stddef.h>
#include "trampoline_loader.h"

// Only these real event implementations may open/seal the stopped window.
void init_emul_ppc(void);
void emul_ppc(uint32_t);
namespace newsheep { namespace placement {
struct HistorySummary {
    bool open, poisoned, sealed;
    unsigned roots, segments;
    bool shim;
};
struct HistoricalSpan {
    uint32_t guest, size, elf_flags;
    uintptr_t actual_host;
    unsigned allocation_id;
};
class VmShimPlacement;
class History;
inline History &history();
/* This factory performs the real allocation, including its RW protection step.
 * Its result retains vm_acquire_fixed semantics even when history is refused. */
int acquire_main_ram(uint32_t guest, void *host, size_t size);
#if defined(__APPLE__) && defined(__MACH__)
/* Exact production arena mechanism: one new named object, RW and RX views,
 * copy=FALSE. stage/kr report actual failure; a partial failure revokes history.
 * Callers own the same mapping lifetime as before factoring. */
bool map_arena(void *rw, void *rx, size_t size, int *stage, int *kr);
#endif

class History {
    struct Root { uint32_t guest; uintptr_t host; size_t size; unsigned id; };
    Root roots_[2];
    unsigned roots_n_ = 0, init_n_ = 0, bind_n_ = 0;
    bool poisoned_ = false, open_ = false, sealed_ = false;
    unsigned segments_ = 0, load_attempts_ = 0;
    HistoricalSpan placed_[TRAMP_MAX_SEG] = {};
    HistoricalSpan shim_span_ = {};
    friend class VmShimPlacement;
    friend int ::tramp_place_image(const uint8_t *, size_t, const TrampImage *,
        tramp_xlate_fn, void *, uint32_t, char *, size_t);
    unsigned root_id(uint32_t guest, uintptr_t host, size_t n) const {
        if (!owns(guest, host, n)) return 0;
        for (unsigned i = roots_n_; i; --i)
            if (span(roots_[i-1].host, roots_[i-1].size, host, n)) return roots_[i-1].id;
        return 0;
    }
    class LoadAttempt {
        History &h_;
        bool active_, done_ = false;
        unsigned n_ = 0;
        HistoricalSpan pending_[TRAMP_MAX_SEG] = {};
    public:
        LoadAttempt() : h_(history()), active_(h_.open_ && !h_.poisoned_ &&
            TrampolineLoaderActiveRomIsExactV0228()) {
            if (active_ && ++h_.load_attempts_ != 1) { h_.poison(); active_ = false; }
        }
        ~LoadAttempt() { if (active_ && !done_) h_.poison(); }
        void copied(const TrampSeg &s, const void *destination) {
            if (!active_) return;
            const unsigned root = h_.root_id(s.vaddr, uintptr_t(destination), s.memsz);
            if (!root || n_ == TRAMP_MAX_SEG || s.filesz > s.memsz) {
                h_.poison(); active_ = false; return;
            }
            pending_[n_++] = {s.vaddr, s.memsz, s.flags, uintptr_t(destination), root};
        }
        void complete() {
            if (active_ && !h_.poisoned_ && n_) {
                for (unsigned i = 0; i < n_; ++i) h_.placed_[i] = pending_[i];
                h_.segments_ = n_; done_ = true;
            }
        }
    };
    bool shim_ = false;
    History() = default;
    friend History &history();
    friend int acquire_main_ram(uint32_t, void *, size_t);
#if defined(__APPLE__) && defined(__MACH__)
    friend bool map_arena(void *, void *, size_t, int *, int *);
#endif
    static bool span(uintptr_t base, size_t size, uintptr_t p, size_t n) {
        return n && p >= base && n <= size && p - base <= size - n;
    }
    bool owns(uint32_t guest, uintptr_t host, size_t size) const {
        if (!size || uint64_t(guest) + size > UINT64_C(0x100000000)) return false;
        // A replacement is its own root. Never credit the original allocation
        // for bytes now covered by the arena object, including crossing spans.
        for (unsigned i = roots_n_; i; --i) {
            const Root &r = roots_[i - 1];
            if (overlap(r.host, r.size, host, size))
                return span(r.host, r.size, host, size) && guest >= r.guest &&
                    uint64_t(guest) - r.guest == host - r.host;
        }
        return false;
    }
    static bool overlap(uintptr_t a, size_t an, uintptr_t b, size_t bn) {
        if (!an || !bn) return false;
        return a <= b ? b - a < an : a - b < bn;
    }
public:
    History(const History &) = delete;
    History &operator=(const History &) = delete;
    void poison() { poisoned_ = true; open_ = false; segments_ = 0; shim_ = false; sealed_ = false; }
private:
    friend void ::init_emul_ppc(void);
    friend void ::emul_ppc(uint32_t);
    friend const TrampRomIdentity *::TrampolineLoaderBindRomIdentity(
        const uint8_t *, size_t, const uint8_t *, size_t);
#ifdef NS_PLACEMENT_REDUCER_TEST
    // Test-only synthetic lifecycle events exercise the reducer. They never
    // impersonate real init execution or replace the effectful root creators.
    friend struct SyntheticLifecycle;
#endif
    // Called by the actual init entry. Retained mappings cannot restart freshness.
    void begin_init() {
        if (++init_n_ != 1 || !roots_n_ || poisoned_) { poison(); return; }
        open_ = true;
    }
    void bind_rom() {
        if (++bind_n_ != 1 || segments_ || shim_ || sealed_) poison();
    }
public:
    void before_replacement(const void *host, size_t n) {
        for (unsigned i = 0; i < roots_n_; ++i)
            if (overlap(roots_[i].host, roots_[i].size, uintptr_t(host), n)) { poison(); return; }
    }
    void retire() { poison(); }
private:
    void seal() { if (open_ && !poisoned_) { open_ = false; sealed_ = true; } }
public:
    // Audit data only: no memory accessor, rights token, or CI binding is returned.
    bool segment(unsigned i, HistoricalSpan &out) const {
        if (poisoned_ || i >= segments_) return false;
        out = placed_[i]; return true;
    }
    bool shim(HistoricalSpan &out) const {
        if (poisoned_ || !shim_) return false;
        out = shim_span_; return true;
    }
    HistorySummary summary() const {
        return {open_, poisoned_, sealed_, roots_n_, segments_, shim_};
    }
};
inline History &history() { static History h; return h; }
}}
#endif
