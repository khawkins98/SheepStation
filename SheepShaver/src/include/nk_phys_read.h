/*
 *  nk_phys_read.h - Checked guest-physical 32-bit word reader for NanoKernel
 *                   SPRG3 vector-table slots and unavailable-handler prefixes.
 *
 *  Pure module (stdint/stddef only, zero emulator globals) so standalone
 *  machine-layer tests and both CPU callers (sheepshaver_glue.cpp, ppc-cpu.cpp)
 *  share one checked physical read contract.
 *
 *  The NanoKernel's low-vector stubs (0x500 EXT, 0x800 FP, 0x900 DEC, 0xC00 SC,
 *  0xF20 AltiVec) execute with translation off (MSR[IR]=0, MSR[DR]=0), loading
 *  directly from the physical address in SPRG3. Speculative logical loads
 *  (ReadMacInt32 / vm_read_memory_4) and logical fallback on miss are prohibited
 *  because a paged/EDP/alias divergence either misses a valid physical slot or
 *  follows a stale logical word.
 */

#ifndef NK_PHYS_READ_H
#define NK_PHYS_READ_H

#include <stddef.h>
#include <stdint.h>

typedef bool (*NkPhysRead32)(uint32_t pa, uint32_t *out, void *ctx);

enum class NkPhysScope {
	/* 0x800 FP (+0x20) and 0xF20 AltiVec (+0x3c): live tables and handlers
	 * reside in guest main RAM only. */
	MainRamOnly,
	/* 0x500 EXT (+0x14), 0x900 DEC (+0x24), and 0xC00 SC (+0x30): guest main
	 * RAM or the 8 KiB kernel-data window [0x68ffe000, 0x69000000). */
	MainRamOrKernelData,
};

static constexpr uint32_t kNkKernelDataBase = 0x68ffe000u;
static constexpr uint32_t kNkKernelDataSize = 0x2000u;

/* Overflow-free 4-byte aligned word containment inside [base, base + size). */
inline bool nk_phys_in_span32(uint32_t pa, uint32_t base, uint32_t size)
{
	return size >= 4u && pa >= base && (pa - base) <= (size - 4u);
}

inline bool nk_phys_in_scope(uint32_t pa, NkPhysScope scope,
                             uint32_t ram_base, uint32_t ram_size)
{
	if ((pa & 3u) != 0u)
		return false;
	if (nk_phys_in_span32(pa, ram_base, ram_size))
		return true;
	if (scope == NkPhysScope::MainRamOrKernelData)
		return nk_phys_in_span32(pa, kNkKernelDataBase, kNkKernelDataSize);
	return false;
}

/* Two-entry host-page readability cache for CPU-thread hot callers (SPRG3
 * table page + handler/KDP page). Sound while guest RAM and kernel-data host
 * mappings remain static for the process lifetime; callers requiring uncached
 * probing pass cache = nullptr. */
struct NkPhysPageCache {
	uintptr_t pages[2] = { ~uintptr_t(0), ~uintptr_t(0) };
	unsigned next = 0;

	template <typename HostReadableFn>
	bool readable(uintptr_t host_addr, HostReadableFn probe)
	{
		const uintptr_t page = host_addr & ~uintptr_t(0xfffu);
		if (page == pages[0] || page == pages[1])
			return true;
		if (!probe(host_addr, 4))
			return false;
		pages[next] = page;
		next ^= 1u;
		return true;
	}

	void reset()
	{
		pages[0] = ~uintptr_t(0);
		pages[1] = ~uintptr_t(0);
		next = 0;
	}
};

/* Enforce in strict order:
 *   1. 4-byte alignment (and non-null output pointer)
 *   2. Explicit per-route address limits (overflow-free subtraction)
 *   3. MMIO refusal across the full 4-byte word [pa, pa + 3]
 *   4. Host page backing check (with optional CPU-thread page cache)
 *   5. Raw physical 32-bit word load
 */
template <typename IsMmioFn, typename HostAddrFn, typename HostReadableFn, typename RawReadFn>
inline bool nk_phys_checked_read32(uint32_t pa, uint32_t *out, NkPhysScope scope,
                                   uint32_t ram_base, uint32_t ram_size,
                                   IsMmioFn is_mmio, HostAddrFn host_addr_fn,
                                   HostReadableFn host_readable,
                                   NkPhysPageCache *cache, RawReadFn raw_read)
{
	if (!out || !nk_phys_in_scope(pa, scope, ram_base, ram_size))
		return false;
	if (is_mmio(pa) || is_mmio(pa + 3u))
		return false;
	const uintptr_t host = host_addr_fn(pa);
	const bool ok = cache ? cache->readable(host, host_readable)
	                      : host_readable(host, 4);
	if (!ok)
		return false;
	*out = raw_read(pa);
	return true;
}

#endif /* NK_PHYS_READ_H */
