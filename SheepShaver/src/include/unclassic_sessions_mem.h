// Guest memory validation, span safety checks, and cached 4 KiB physical page sets
// for UnClassic FE67 v3 sessions. Included by unclassic_sessions.h.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>

#include "unclassic_abi_v3.h"

struct Uc3GuestMemOps {
    uint8_t *(*access_ex)(uint32_t addr, uint32_t len, int access,
                          int *out_reason, uint32_t *out_pa, int *out_arch) = nullptr;
    bool (*is_mmio)(uint32_t addr) = nullptr;
    bool (*mmio_intersects)(uint32_t addr, uint32_t len) = nullptr;
    uint32_t (*ram_base)() = nullptr;
    uint32_t (*ram_size)() = nullptr;
    uintptr_t (*ram_host_base)() = nullptr;
    uint32_t (*rom_base)() = nullptr;
    uint32_t rom_size = 0;
    uint32_t (*sheepmem_base)() = nullptr;
    uint32_t (*sheepmem_size)() = nullptr;
    uint32_t (*kernel_data_addr)() = nullptr;
    uint32_t kernel_data_base = 0;
    uint32_t kernel_data2_base = 0;
    uint32_t kernel_area_size = 0;
    int access_read = 1;
    int access_write = 2;
    int reason_served_host_region = 0;
    int reason_served_translated = 1;
    int reason_served_flat_no_mmu = 10;
};

#ifdef __APPLE__

struct Uc3VmSpanStats {
    static constexpr size_t kPageSize = 0x1000u;

    struct PageMapping {
        uint32_t va_page;
        uint32_t pa_page;
    };

    std::vector<PageMapping> mappings;
    size_t pages = 0;
    size_t runs = 0;
    uint32_t min_pa = 0;
    uint32_t max_pa = 0;
    uint64_t above_ram_bytes = 0;

    void record(uint32_t va, uint32_t pa, uint32_t chunk, uint32_t ram_size) {
        const uint32_t va_page = va & ~uint32_t(kPageSize - 1);
        const uint32_t pa_page = pa & ~uint32_t(kPageSize - 1);
        if (mappings.empty() || pa_page < min_pa) min_pa = pa_page;
        if (mappings.empty() || pa_page > max_pa) max_pa = pa_page;
        if (ram_size > 0u) {
            const uint64_t end_va = uint64_t(va) + uint64_t(chunk);
            const uint64_t start_above = std::max<uint64_t>(va, ram_size);
            if (end_va > start_above) above_ram_bytes += (end_va - start_above);
        }
        if (mappings.empty() || mappings.back().va_page != va_page) {
            mappings.push_back({va_page, pa_page});
        }
    }

    void finalize() {
        if (mappings.empty()) {
            pages = 0;
            runs = 0;
            return;
        }
        std::sort(mappings.begin(), mappings.end(),
                  [](const PageMapping &a, const PageMapping &b) {
                      return a.va_page < b.va_page;
                  });
        mappings.erase(std::unique(mappings.begin(), mappings.end(),
                                   [](const PageMapping &a, const PageMapping &b) {
                                       return a.va_page == b.va_page;
                                   }),
                       mappings.end());
        pages = mappings.size();
        runs = 0;
        uint32_t expected_next_pa = 0;
        bool have_prev = false;
        for (const auto &m : mappings) {
            if (!have_prev || m.pa_page != expected_next_pa) ++runs;
            expected_next_pa = m.pa_page + uint32_t(kPageSize);
            have_prev = true;
        }
    }
};

// Cached set of validated 4 KiB physical guest page frames (pa >> 12) for one
// session's registered framebuffer. Identity-mapped contiguous buffers collapse
// to an O(1) [range_first_pframe, range_last_pframe] check; translated/non-identity
// buffers set has_non_identity so callers fall back to live re-resolution when
// Coherent Guest VM-ON mappings could shift.
struct Uc3SlotPageSet {
    bool valid = false;
    bool has_non_identity = false;
    bool contiguous = false;
    uint32_t range_first_pframe = 0;
    uint32_t range_last_pframe = 0;
    uint32_t buf_addr = 0;
    uint32_t buf_len = 0;
    uintptr_t ram_host_base = 0;
    uint32_t ram_base = 0;
    uint32_t ram_size = 0;
    std::vector<uint32_t> sorted_pframes;

    void clear() {
        valid = false;
        has_non_identity = false;
        contiguous = false;
        range_first_pframe = 0;
        range_last_pframe = 0;
        buf_addr = 0;
        buf_len = 0;
        ram_host_base = 0;
        ram_base = 0;
        ram_size = 0;
        sorted_pframes.clear();
    }

    bool matchesMeta(uint32_t addr, uint32_t len,
                     uintptr_t hbase, uint32_t rbase, uint32_t rsize) const {
        return valid && buf_addr == addr && buf_len == len &&
               ram_host_base == hbase && ram_base == rbase && ram_size == rsize;
    }

    bool contains(uint32_t pframe) const {
        if (!valid) return false;
        if (contiguous) {
            return pframe >= range_first_pframe && pframe <= range_last_pframe;
        }
        return !sorted_pframes.empty() &&
               std::binary_search(sorted_pframes.begin(), sorted_pframes.end(), pframe);
    }

    void finalize(uint32_t addr, uint32_t len,
                  uintptr_t hbase, uint32_t rbase, uint32_t rsize,
                  bool non_identity, std::vector<uint32_t> &&pframes) {
        clear();
        buf_addr = addr;
        buf_len = len;
        ram_host_base = hbase;
        ram_base = rbase;
        ram_size = rsize;
        has_non_identity = non_identity;
        if (pframes.empty()) {
            valid = true;
            return;
        }
        std::sort(pframes.begin(), pframes.end());
        pframes.erase(std::unique(pframes.begin(), pframes.end()), pframes.end());
        const uint32_t first = pframes.front();
        const uint32_t last = pframes.back();
        if (uint64_t(last) - uint64_t(first) + 1ull == uint64_t(pframes.size())) {
            contiguous = true;
            range_first_pframe = first;
            range_last_pframe = last;
        } else {
            contiguous = false;
            sorted_pframes = std::move(pframes);
        }
        valid = true;
    }
};

// Peer physical page filter combining O(1) contiguous ranges (from cached
// identity-mapped peers) and sorted unique pframes (from live/translated peers).
struct Uc3PeerPageFilter {
    struct Range {
        uint32_t first;
        uint32_t last;
    };

    std::vector<Range> ranges;
    std::vector<uint32_t> sorted_pframes;
    bool forced_live = false;

    void clear() {
        ranges.clear();
        sorted_pframes.clear();
        forced_live = false;
    }

    bool empty() const {
        return ranges.empty() && sorted_pframes.empty();
    }

    bool contains(uint32_t pframe) const {
        for (const auto &r : ranges) {
            if (pframe >= r.first && pframe <= r.last) return true;
        }
        return !sorted_pframes.empty() &&
               std::binary_search(sorted_pframes.begin(), sorted_pframes.end(), pframe);
    }
};

class Uc3GuestMem {
    Uc3GuestMemOps ops_{};

public:
    static constexpr size_t kPageSize = 0x1000u;

    void set_ops(const Uc3GuestMemOps &ops) { ops_ = ops; }
    const Uc3GuestMemOps &ops() const { return ops_; }

    static bool spansOverlap(uint32_t a_base, uint32_t a_len, uint32_t b_base, uint32_t b_len) {
        if (a_len == 0 || b_len == 0) return false;
        const uint64_t a0 = a_base;
        const uint64_t a1 = a0 + a_len;
        const uint64_t b0 = b_base;
        const uint64_t b1 = b0 + b_len;
        return a0 < b1 && b0 < a1;
    }

    uint16_t checkForbiddenRange(uint32_t addr, uint32_t len) const {
        if (len == 0 || uint64_t(addr) + uint64_t(len) > 0x100000000ULL)
            return UC3_ERR_INVALID_BUFFER;
        if (addr < UC3_LOWMEM_GUARD)
            return UC3_ERR_FORBIDDEN_RANGE;
        if (ops_.rom_size > 0 && ops_.rom_base) {
            const uint32_t rb = ops_.rom_base();
            if (rb != 0 && spansOverlap(addr, len, rb, ops_.rom_size))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        if (ops_.sheepmem_base && ops_.sheepmem_size) {
            const uint32_t sb = ops_.sheepmem_base();
            const uint32_t ss = ops_.sheepmem_size();
            if (ss > 0 && spansOverlap(addr, len, sb, ss))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        if (ops_.kernel_area_size > 0) {
            if (ops_.kernel_data_addr) {
                const uint32_t kda = ops_.kernel_data_addr();
                if (kda != 0 && spansOverlap(addr, len, kda, ops_.kernel_area_size))
                    return UC3_ERR_FORBIDDEN_RANGE;
            }
            if (ops_.kernel_data_base != 0 &&
                spansOverlap(addr, len, ops_.kernel_data_base, ops_.kernel_area_size))
                return UC3_ERR_FORBIDDEN_RANGE;
            if (ops_.kernel_data2_base != 0 &&
                spansOverlap(addr, len, ops_.kernel_data2_base, ops_.kernel_area_size))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        return UC3_ERR_NONE;
    }

    bool isMmioSpan(uint32_t addr, uint32_t len) const {
        if (len == 0) return false;
        if (ops_.mmio_intersects && ops_.mmio_intersects(addr, len))
            return true;
        if (ops_.is_mmio &&
            (ops_.is_mmio(addr) || ops_.is_mmio(addr + len - 1u)))
            return true;
        return false;
    }

    bool inRamSpan(uint32_t addr, uint32_t len) const {
        if (!ops_.ram_base || !ops_.ram_size) return true;
        const uint32_t rb = ops_.ram_base();
        const uint32_t rs = ops_.ram_size();
        if (rs == 0) return false;
        const uint64_t lo = rb;
        const uint64_t hi = lo + rs;
        const uint64_t a = addr;
        return a >= lo && a + len <= hi;
    }

    uint8_t *resolveGuestChunk(uint32_t cur, uint32_t chunk, bool write,
                               uint16_t *out_err, uint32_t *out_pa = nullptr,
                               bool *out_non_identity = nullptr) const {
        if (isMmioSpan(cur, chunk)) {
            if (out_err) *out_err = UC3_ERR_FORBIDDEN_RANGE;
            return nullptr;
        }
        if (!ops_.ram_host_base || !ops_.ram_base || !ops_.ram_size) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        int reason = ops_.reason_served_host_region;
        uint32_t pa = 0;
        const int access = write ? ops_.access_write : ops_.access_read;
        uint8_t *ptr = ops_.access_ex(cur, chunk, access, &reason, &pa, nullptr);
        if (!ptr || reason == ops_.reason_served_flat_no_mmu) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        if (reason != ops_.reason_served_host_region &&
            reason != ops_.reason_served_translated) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        const uintptr_t hbase = ops_.ram_host_base();
        const uint32_t rbase = ops_.ram_base();
        const uint32_t rsize = ops_.ram_size();
        const uintptr_t paddr = reinterpret_cast<uintptr_t>(ptr);
        if (hbase == 0 || rsize == 0 || paddr < hbase ||
            (paddr - hbase) > rsize || chunk > rsize - (paddr - hbase)) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        const uint32_t backing_pa = rbase + uint32_t(paddr - hbase);
        if (reason == ops_.reason_served_translated && pa != backing_pa) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        const uint16_t pa_err = checkForbiddenRange(backing_pa, chunk);
        if (pa_err != UC3_ERR_NONE) {
            if (out_err) *out_err = pa_err;
            return nullptr;
        }
        if (isMmioSpan(backing_pa, chunk)) {
            if (out_err) *out_err = UC3_ERR_FORBIDDEN_RANGE;
            return nullptr;
        }
        if (!inRamSpan(backing_pa, chunk)) {
            if (out_err) *out_err = UC3_ERR_INVALID_BUFFER;
            return nullptr;
        }
        if (out_pa) *out_pa = backing_pa;
        if (out_non_identity) {
            *out_non_identity = (reason == ops_.reason_served_translated) || (backing_pa != cur);
        }
        if (out_err) *out_err = UC3_ERR_NONE;
        return ptr;
    }

    template<typename SlotArray>
    static bool bufferOverlapsOtherSession(const SlotArray &slots, uint32_t self_id,
                                           uint32_t addr, uint32_t len) {
        for (const auto &s : slots) {
            if (!s.active || s.id == self_id) continue;
            if (spansOverlap(addr, len, s.buf_addr, s.buf_len)) return true;
        }
        return false;
    }

    // Collect physical 4 KiB page frames belonging to all active peer sessions.
    // When force_live is false (frame hot path), peers with valid identity-mapped
    // cached page sets contribute O(1) contiguous ranges without re-walking guest
    // page tables. Any peer whose mapping was translated/non-identity (or any
    // caller requesting force_live after a VA/backing transition or slow-path op)
    // falls back to live resolution so VM-ON remaps are always detected.
    template<typename SlotArray>
    void collectLivePeerPages(const SlotArray &slots, uint32_t self_id,
                              Uc3PeerPageFilter &out, bool force_live) const {
        out.clear();
        out.forced_live = force_live;
        const uintptr_t hbase = ops_.ram_host_base ? ops_.ram_host_base() : 0;
        const uint32_t rbase = ops_.ram_base ? ops_.ram_base() : 0;
        const uint32_t rsize = ops_.ram_size ? ops_.ram_size() : 0;
        bool added_pframes = false;
        for (const auto &other : slots) {
            if (!other.active || other.id == self_id || other.buf_len == 0) continue;
            if (!force_live &&
                other.phys_pages.matchesMeta(other.buf_addr, other.buf_len, hbase, rbase, rsize) &&
                !other.phys_pages.has_non_identity) {
                if (other.phys_pages.contiguous) {
                    out.ranges.push_back({other.phys_pages.range_first_pframe,
                                          other.phys_pages.range_last_pframe});
                } else if (!other.phys_pages.sorted_pframes.empty()) {
                    out.sorted_pframes.insert(out.sorted_pframes.end(),
                                              other.phys_pages.sorted_pframes.begin(),
                                              other.phys_pages.sorted_pframes.end());
                    added_pframes = true;
                }
                continue;
            }
            if (!ops_.access_ex) continue;
            std::vector<uint32_t> live_pframes;
            bool non_identity = false;
            uint32_t cur = other.buf_addr;
            uint32_t rem = other.buf_len;
            while (rem > 0) {
                const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
                const uint32_t chunk = rem < page_rem ? rem : page_rem;
                uint16_t err = UC3_ERR_NONE;
                uint32_t pa = 0;
                bool chunk_non_id = false;
                if (resolveGuestChunk(cur, chunk, false, &err, &pa, &chunk_non_id)) {
                    const uint32_t pf = pa >> 12;
                    live_pframes.push_back(pf);
                    out.sorted_pframes.push_back(pf);
                    added_pframes = true;
                    if (chunk_non_id) non_identity = true;
                }
                cur += chunk;
                rem -= chunk;
            }
            other.phys_pages.finalize(other.buf_addr, other.buf_len, hbase, rbase, rsize,
                                      non_identity, std::move(live_pframes));
        }
        if (added_pframes && !out.sorted_pframes.empty()) {
            std::sort(out.sorted_pframes.begin(), out.sorted_pframes.end());
            out.sorted_pframes.erase(
                std::unique(out.sorted_pframes.begin(), out.sorted_pframes.end()),
                out.sorted_pframes.end());
        }
    }

    // Strictly non-mutating live peer page walk for sibling host bridges:
    // resolves active peer slots via resolveGuestChunk() without touching
    // other.phys_pages or any other slot field.
    template<typename SlotArray>
    void collectLivePeerPagesConst(const SlotArray &slots, uint32_t self_id,
                                   Uc3PeerPageFilter &out) const {
        out.clear();
        out.forced_live = true;
        if (!ops_.access_ex) return;
        for (const auto &other : slots) {
            if (!other.active || other.id == self_id || other.buf_len == 0) continue;
            uint32_t cur = other.buf_addr;
            uint32_t rem = other.buf_len;
            while (rem > 0) {
                const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
                const uint32_t chunk = rem < page_rem ? rem : page_rem;
                uint16_t err = UC3_ERR_NONE;
                uint32_t pa = 0;
                if (resolveGuestChunk(cur, chunk, false, &err, &pa, nullptr)) {
                    out.sorted_pframes.push_back(pa >> 12);
                }
                cur += chunk;
                rem -= chunk;
            }
        }
        if (!out.sorted_pframes.empty()) {
            std::sort(out.sorted_pframes.begin(), out.sorted_pframes.end());
            out.sorted_pframes.erase(
                std::unique(out.sorted_pframes.begin(), out.sorted_pframes.end()),
                out.sorted_pframes.end());
        }
    }

    uint16_t validateGuestRange(uint32_t addr, uint32_t len, bool write,
                                const Uc3PeerPageFilter *peer_pages = nullptr,
                                Uc3SlotPageSet *out_page_set = nullptr) const {
        const uint16_t range_err = checkForbiddenRange(addr, len);
        if (range_err != UC3_ERR_NONE) return range_err;
        if (!ops_.access_ex) return UC3_ERR_INVALID_BUFFER;

        std::vector<uint32_t> pframes;
        bool non_identity = false;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            uint16_t err = UC3_ERR_NONE;
            uint32_t backing_pa = 0;
            bool chunk_non_id = false;
            if (!resolveGuestChunk(cur, chunk, write, &err, &backing_pa, &chunk_non_id)) {
                return err;
            }
            const uint32_t pframe = backing_pa >> 12;
            if (peer_pages && peer_pages->contains(pframe)) {
                return UC3_ERR_INVALID_BUFFER;
            }
            if (out_page_set) {
                pframes.push_back(pframe);
                if (chunk_non_id) non_identity = true;
            }
            cur += chunk;
            rem -= chunk;
        }
        if (out_page_set) {
            const uintptr_t hbase = ops_.ram_host_base ? ops_.ram_host_base() : 0;
            const uint32_t rbase = ops_.ram_base ? ops_.ram_base() : 0;
            const uint32_t rsize = ops_.ram_size ? ops_.ram_size() : 0;
            out_page_set->finalize(addr, len, hbase, rbase, rsize,
                                   non_identity, std::move(pframes));
        }
        return UC3_ERR_NONE;
    }

    bool writeGuestBytes(uint32_t addr, const uint8_t *src, uint32_t len,
                         const Uc3PeerPageFilter *peer_pages = nullptr,
                         Uc3VmSpanStats *span_stats = nullptr, uint32_t ram_size = 0u) const {
        if (!ops_.access_ex) return false;
        if (checkForbiddenRange(addr, len) != UC3_ERR_NONE) return false;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            uint16_t err = UC3_ERR_NONE;
            uint32_t backing_pa = 0;
            uint8_t *dst = resolveGuestChunk(cur, chunk, true, &err, &backing_pa);
            if (!dst) return false;
            if (peer_pages && peer_pages->contains(backing_pa >> 12)) {
                return false;
            }
            if (span_stats) span_stats->record(cur, backing_pa, chunk, ram_size);
            memcpy(dst, src, chunk);
            cur += chunk;
            src += chunk;
            rem -= chunk;
        }
        return true;
    }

    bool readGuestBytes(uint32_t addr, uint8_t *dst, uint32_t len,
                        const Uc3PeerPageFilter *peer_pages = nullptr) const {
        if (!ops_.access_ex) return false;
        if (checkForbiddenRange(addr, len) != UC3_ERR_NONE) return false;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            uint16_t err = UC3_ERR_NONE;
            uint32_t backing_pa = 0;
            const uint8_t *src = resolveGuestChunk(cur, chunk, false, &err, &backing_pa);
            if (!src) return false;
            if (peer_pages && peer_pages->contains(backing_pa >> 12)) {
                return false;
            }
            memcpy(dst, src, chunk);
            cur += chunk;
            dst += chunk;
            rem -= chunk;
        }
        return true;
    }

    uint16_t validatePixelGeometryAndBuffer(uint32_t buf_addr, uint32_t buf_len,
                                            uint16_t width, uint16_t height,
                                            uint16_t row_bytes, uint8_t pixel_depth,
                                            const Uc3PeerPageFilter *peer_pages = nullptr,
                                            Uc3SlotPageSet *out_page_set = nullptr) const {
        if (pixel_depth != 32 && pixel_depth != 16)
            return UC3_ERR_INVALID_ARG;
        if (width < UC3_MIN_WIDTH || width > UC3_MAX_WIDTH ||
            height < UC3_MIN_HEIGHT || height > UC3_MAX_HEIGHT)
            return UC3_ERR_INVALID_ARG;
        const uint32_t bpp = pixel_depth / 8u;
        const uint32_t min_rb = uint32_t(width) * bpp;
        if (row_bytes > UC3_MAX_ROWBYTES || (row_bytes & 3u) != 0 || row_bytes < min_rb)
            return UC3_ERR_INVALID_BUFFER;
        const uint64_t needed = uint64_t(row_bytes) * uint64_t(height);
        if (buf_len == 0 || buf_len > UC3_MAX_BUFFER_BYTES || uint64_t(buf_len) < needed)
            return UC3_ERR_INVALID_BUFFER;
        return validateGuestRange(buf_addr, buf_len, true, peer_pages, out_page_set);
    }

    void logVmSpan(uint32_t session_id, uint32_t buf_addr, uint32_t buf_len,
                   const char *op_name) const {
        if (buf_len == 0 || !ops_.access_ex) return;
        Uc3VmSpanStats stats;
        const uint32_t rs = ops_.ram_size ? ops_.ram_size() : 0u;
        uint32_t cur = buf_addr;
        uint32_t rem = buf_len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            uint16_t err = UC3_ERR_NONE;
            uint32_t pa = 0;
            if (resolveGuestChunk(cur, chunk, false, &err, &pa)) {
                stats.record(cur, pa, chunk, rs);
            }
            cur += chunk;
            rem -= chunk;
        }
        stats.finalize();
        const unsigned above_ram = stats.above_ram_bytes > 0u ? 1u : 0u;
        fprintf(stderr,
                "[UC3-VM-SPAN] session=%u op=%s va=0x%08x len=%u ram_size=0x%08x above_ram=%u above_ram_bytes=%llu pages=%zu runs=%zu min_pa=0x%08x max_pa=0x%08x\n",
                session_id, op_name, buf_addr, buf_len, rs, above_ram,
                (unsigned long long)stats.above_ram_bytes,
                stats.pages, stats.runs, stats.min_pa, stats.max_pa);
    }
};

#endif /* __APPLE__ */
