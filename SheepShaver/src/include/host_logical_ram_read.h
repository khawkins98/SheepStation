/* Shared Coherent host-thread RAM read policy. This is per-page architectural
 * generation validation, not an atomic snapshot of guest objects. Callers must
 * qualify their published object identities before/after a multi-page walk.
 * Refusals never fall back to a flat logical-address read. */
#ifndef HOST_LOGICAL_RAM_READ_H
#define HOST_LOGICAL_RAM_READ_H
#include <stdint.h>
#include <string.h>
static inline bool host_logical_ram_span_inside(uint32_t base, uint32_t size,
                                               uint32_t addr, uint32_t len)
{
    return size != 0 && (uint64_t)addr >= base &&
           (uint64_t)addr + len <= (uint64_t)base + size &&
           (uint64_t)addr + len <= 0x100000000ULL;
}
// Ops follows the read-only callback contract used by the RPC memory guard;
// the caller supplies its existing backed-lowmem policy separately.
template <typename ArchState, typename Ops, typename LowmemBacked>
static inline bool host_logical_ram_read_page(uint32_t ram_base, uint32_t ram_size,
                                             bool paged_mmu_enabled,
                                             const Ops &ops, LowmemBacked lowmem_backed,
                                             uint32_t cur, uint32_t chunk, uint8_t *out)
{
    if (!out || !chunk || chunk > 4096u ||
        (uint64_t)(cur & 0xfffu) + chunk > 4096u ||
        (uint64_t)cur + chunk > 0x100000000ULL)
        return false;
    if (ops.is_mmio && ops.is_mmio(cur, chunk))
        return false;
    uint8_t page_buf[4096];
    // S1a lowmem (r == 0) never consults BAT/SR/HTAB, so arch_state churn cannot stale
    // its mapping; bumped retries keep paged reads (r > 0) resilient to brief rfi/MSR bursts.
    for (int attempt = 0; attempt < 12; ++attempt) {
        ArchState arch_st{};
        const bool check_arch = paged_mmu_enabled && ops.try_arch_state && ops.arch_state_matches;
        const bool have_arch = check_arch && ops.try_arch_state(&arch_st);

        uint32_t pa = 0;
        const int r = ops.xlate_host_thread_pa ? ops.xlate_host_thread_pa(cur, &pa) : -1;
        if (r < 0)
            return false; // Never fall back to flat ReadMacInt* / Mac2HostAddr on refusal.

        bool read_ok = false;
        if (r > 0) {
            if (!host_logical_ram_span_inside(ram_base, ram_size, pa, chunk))
                return false;
            if (ops.is_mmio && ops.is_mmio(pa, chunk))
                return false;
            read_ok = ops.read_phys_bytes && ops.read_phys_bytes(pa, chunk, page_buf);
        } else {
            // r == 0: low-memory < 0x3000 S1a alias, must still be backed.
            if (!lowmem_backed(cur, chunk))
                return false;
            read_ok = ops.read_low_bytes
                ? ops.read_low_bytes(cur, chunk, page_buf)
                : (ops.read_phys_bytes && ops.read_phys_bytes(cur, chunk, page_buf));
        }
        if (!read_ok)
            return false;

        if (r > 0 && check_arch) {
            if (have_arch) {
                if (!ops.arch_state_matches(&arch_st))
                    continue;
            } else {
                ArchState after_st{};
                if (ops.try_arch_state(&after_st))
                    continue;
            }
        }
        memcpy(out, page_buf, chunk);
        return true;
    }
    return false;
}
#endif
