/*
 *  rpc_mem_guard.h - Pure, VM-aware guest memory read policy for RPC handlers
 *
 *  Header-only so rpc_server.cpp and the offline unit suite (test_rpc_server_mem.py)
 *  execute the exact same bounds, wraparound, aperture, page-splitting, and
 *  cross-thread VM translation + generation-retry logic.
 *
 *  WHY (technical): rpc_dispatch() runs on the SDL3 video/main thread, NOT on
 *  the PPC CPU thread and NOT inside ns_xlate_hle_scope. Calling flat
 *  Mac2HostAddr() or ReadMacInt*() off-thread bypasses Coherent ns_xlate
 *  translation (ns_xlate_vmgb_precheck returns pass-through off-thread) and
 *  SIGSEGVs on unmapped/non-resident guest spans or side-effects MMIO.
 *  Instead, host-thread RAM reads resolve page-by-page via
 *  ns_xlate_host_thread_pa() + physical reads, guarded by an arch-state
 *  generation capture/match retry loop (up to 3 attempts) so concurrent
 *  FlatPageList/HTAB mutations cannot pair a stale translation with a new
 *  read. Non-resident or unmapped spans fail closed (never falling back to
 *  flat ReadMacInt* / Mac2HostAddr).
 */

#ifndef RPC_MEM_GUARD_H
#define RPC_MEM_GUARD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct RpcMemGuardState {
	uint32_t ram_base;
	uint32_t ram_size;
	uint32_t rom_base;
	uint32_t rom_area_size;
	uint32_t sheepmem_base;
	uint32_t sheepmem_size;
	uint32_t kernel_data_base;
	uint32_t kernel_data2_base;
	uint32_t kernel_area_size;
	uint32_t lowmem_aperture_size;
	uint32_t nw_kmem_base;
	uint32_t nw_kmem_end;
	bool dr_alias_24bit_mapped;
	bool is_newworld;
	bool is_newclassic;
	bool paged_mmu_enabled;
	bool xlate_armed;
	bool data_translation_on;
};

struct RpcMemGuardOps {
	bool (*is_mmio)(uint32_t addr, uint32_t len);
	bool (*pk_range_mapped)(uint32_t addr, uint32_t len);
	int (*xlate_host_thread_pa)(uint32_t ea, uint32_t *pa);
	bool (*translate_arch_data)(uint32_t ea, uint32_t *pa);
	bool (*try_arch_state)(void *arch_state);
	bool (*arch_state_matches)(const void *arch_state);
	bool (*read_phys_bytes)(uint32_t pa, uint32_t len, uint8_t *out);
	bool (*read_low_bytes)(uint32_t ea, uint32_t len, uint8_t *out);
};

static inline bool rpc_span_inside(uint32_t base, uint32_t size,
                                   uint32_t addr, uint32_t len)
{
	if (size == 0)
		return false;
	const uint64_t r_end = (uint64_t)base + (uint64_t)size;
	const uint64_t s_end = (uint64_t)addr + (uint64_t)len;
	if (s_end < (uint64_t)addr || s_end > 0x100000000ULL)
		return false;
	return (uint64_t)addr >= (uint64_t)base && s_end <= r_end;
}

static inline void rpc_compute_nw_kmem_range(uint32_t kdp, uint32_t ram_size,
                                             uint32_t *out_base, uint32_t *out_end)
{
	*out_base = 0;
	*out_end = 0;
	if (kdp < 0x100000u || ram_size == 0)
		return;
	const uint32_t sub_kdp_size = 0x8000u;
	const uint32_t shmem_base = kdp & ~0x3FFFu;  // SHMLBA=0x4000 on arm64
	if (shmem_base < sub_kdp_size)
		return;
	const uint32_t sub_kdp_base = shmem_base - sub_kdp_size;
	const uint32_t htab_size = 0x10000u;
	const uint64_t htab_end = (uint64_t)kdp + 0x2000u + htab_size;
	if (htab_end > 0x100000000ULL)
		return;
	const uint32_t page_count = ram_size / 4096u;
	const uint32_t pgdesc_size = (page_count * 4u + 0xFFFu) & ~0xFFFu;
	if (sub_kdp_base < pgdesc_size)
		return;
	const uint32_t kmem_base = (sub_kdp_base - pgdesc_size) & ~0xFFFFu;
	const uint32_t kmem_end = (uint32_t)htab_end;
	if (kmem_end > kmem_base) {
		*out_base = kmem_base;
		*out_end = kmem_end;
	}
}

static inline bool rpc_in_host_aperture(const RpcMemGuardState &st,
                                        uint32_t addr, uint32_t len)
{
	if (st.rom_base != 0 && rpc_span_inside(st.rom_base, st.rom_area_size, addr, len))
		return true;
	if (st.sheepmem_size != 0 && rpc_span_inside(st.sheepmem_base, st.sheepmem_size, addr, len))
		return true;
	if (st.kernel_area_size != 0 &&
	    rpc_span_inside(st.kernel_data_base, st.kernel_area_size, addr, len))
		return true;
	if (st.kernel_area_size != 0 &&
	    rpc_span_inside(st.kernel_data2_base, st.kernel_area_size, addr, len))
		return true;
	if (st.is_newworld && st.nw_kmem_end > st.nw_kmem_base &&
	    rpc_span_inside(st.nw_kmem_base, st.nw_kmem_end - st.nw_kmem_base, addr, len))
		return true;
	return false;
}

static inline bool rpc_lowmem_backed(const RpcMemGuardState &st,
                                     uint32_t addr, uint32_t len)
{
	if (rpc_span_inside(st.ram_base, st.ram_size, addr, len))
		return true;
	if (st.lowmem_aperture_size != 0 &&
	    rpc_span_inside(0u, st.lowmem_aperture_size, addr, len))
		return true;
	return false;
}

template <typename ArchState>
static inline bool rpc_guard_read_chunk(const RpcMemGuardState &st,
                                        const RpcMemGuardOps &ops,
                                        uint32_t cur, uint32_t chunk,
                                        uint8_t *out)
{
	enum { kMaxArchAttempts = 3 };
	if (chunk == 0 || chunk > 4096u)
		return false;
	if (ops.is_mmio && ops.is_mmio(cur, chunk))
		return false;

	if (st.is_newclassic) {
		const bool mapped =
			(st.sheepmem_size != 0 && rpc_span_inside(st.sheepmem_base, st.sheepmem_size, cur, chunk)) ||
			(ops.pk_range_mapped && ops.pk_range_mapped(cur, chunk));
		if (!mapped)
			return false;
		if (cur < 0x3000u && ops.read_low_bytes)
			return ops.read_low_bytes(cur, chunk, out);
		return ops.read_phys_bytes && ops.read_phys_bytes(cur, chunk, out);
	}

	if (rpc_in_host_aperture(st, cur, chunk))
		return ops.read_phys_bytes && ops.read_phys_bytes(cur, chunk, out);

	if (st.xlate_armed) {
		uint8_t page_buf[4096];
		// S1a lowmem (r == 0) never consults BAT/SR/HTAB, so arch_state churn cannot stale
		// its mapping; bumped retries keep paged reads (r > 0) resilient to brief rfi/MSR bursts.
		for (int attempt = 0; attempt < 12; ++attempt) {
			ArchState arch_st{};
			const bool check_arch = st.paged_mmu_enabled && ops.try_arch_state && ops.arch_state_matches;
			const bool have_arch = check_arch && ops.try_arch_state(&arch_st);

			uint32_t pa = 0;
			const int r = ops.xlate_host_thread_pa ? ops.xlate_host_thread_pa(cur, &pa) : -1;
			if (r < 0)
				return false; // Never fall back to flat ReadMacInt* / Mac2HostAddr on refusal.

			bool read_ok = false;
			if (r > 0) {
				if (!rpc_span_inside(st.ram_base, st.ram_size, pa, chunk))
					return false;
				if (ops.is_mmio && ops.is_mmio(pa, chunk))
					return false;
				read_ok = ops.read_phys_bytes && ops.read_phys_bytes(pa, chunk, page_buf);
			} else {
				// r == 0: low-memory < 0x3000 S1a alias, must still be backed.
				if (!rpc_lowmem_backed(st, cur, chunk))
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

	if (st.data_translation_on) {
		uint8_t page_buf[4096];
		for (int attempt = 0; attempt < kMaxArchAttempts; ++attempt) {
			ArchState arch_st{};
			if (!ops.try_arch_state || !ops.arch_state_matches || !ops.translate_arch_data)
				return false;
			if (!ops.try_arch_state(&arch_st))
				return false;
			uint32_t pa = 0;
			if (!ops.translate_arch_data(cur, &pa))
				return false;
			if (!rpc_span_inside(st.ram_base, st.ram_size, pa, chunk))
				return false;
			if (ops.is_mmio && ops.is_mmio(pa, chunk))
				return false;
			if (!ops.read_phys_bytes || !ops.read_phys_bytes(pa, chunk, page_buf))
				return false;
			if (!ops.arch_state_matches(&arch_st))
				continue;
			memcpy(out, page_buf, chunk);
			return true;
		}
		return false;
	}

	// Flat physical mode (!xlate_armed && !data_translation_on).
	// Do NOT admit blind [0, 0x2000000) or 0xFF000000.. unless backed by RAM,
	// an acquired lowmem aperture, or an acquired Wave-1 24-bit DR alias.
	const bool flat_ok =
		rpc_span_inside(st.ram_base, st.ram_size, cur, chunk) ||
		(st.lowmem_aperture_size != 0 && rpc_span_inside(0u, st.lowmem_aperture_size, cur, chunk)) ||
		(st.is_newworld && st.dr_alias_24bit_mapped && rpc_span_inside(0xFF000000u, 0x01000000u, cur, chunk));
	if (!flat_ok)
		return false;
	if (cur < 0x3000u && ops.read_low_bytes)
		return ops.read_low_bytes(cur, chunk, out);
	return ops.read_phys_bytes && ops.read_phys_bytes(cur, chunk, out);
}

template <typename ArchState>
static inline bool rpc_guard_read_bytes(const RpcMemGuardState &st,
                                        const RpcMemGuardOps &ops,
                                        uint32_t addr, uint32_t len,
                                        uint8_t *out)
{
	if (len == 0)
		return true;
	const uint64_t end = (uint64_t)addr + (uint64_t)len;
	if (end < (uint64_t)addr || end > 0x100000000ULL)
		return false;
	if (!out)
		return false;

	uint32_t done = 0;
	while (done < len) {
		const uint32_t cur = addr + done;
		const uint32_t page_left = 0x1000u - (cur & 0xFFFu);
		const uint32_t rem = len - done;
		const uint32_t chunk = rem < page_left ? rem : page_left;
		if (!rpc_guard_read_chunk<ArchState>(st, ops, cur, chunk, out + done))
			return false;
		done += chunk;
	}
	return true;
}

template <typename ArchState>
static inline bool rpc_guard_read_u32(const RpcMemGuardState &st,
                                      const RpcMemGuardOps &ops,
                                      uint32_t addr, uint32_t *out_word)
{
	if (!out_word)
		return false;
	uint8_t b[4];
	if (!rpc_guard_read_bytes<ArchState>(st, ops, addr, 4u, b))
		return false;
	*out_word = ((uint32_t)b[0] << 24) |
	            ((uint32_t)b[1] << 16) |
	            ((uint32_t)b[2] << 8)  |
	            (uint32_t)b[3];
	return true;
}

template <typename ArchState>
static inline bool rpc_guard_is_mapped_chunk(const RpcMemGuardState &st,
                                             const RpcMemGuardOps &ops,
                                             uint32_t cur, uint32_t chunk)
{
	if (chunk == 0 || chunk > 4096u)
		return false;
	if (ops.is_mmio && ops.is_mmio(cur, chunk))
		return false;
	if (st.is_newclassic) {
		return (st.sheepmem_size != 0 && rpc_span_inside(st.sheepmem_base, st.sheepmem_size, cur, chunk)) ||
		       (ops.pk_range_mapped && ops.pk_range_mapped(cur, chunk));
	}
	if (rpc_in_host_aperture(st, cur, chunk))
		return true;
	if (st.xlate_armed) {
		uint32_t pa = 0;
		const int r = ops.xlate_host_thread_pa ? ops.xlate_host_thread_pa(cur, &pa) : -1;
		if (r < 0)
			return false;
		if (r > 0)
			return rpc_span_inside(st.ram_base, st.ram_size, pa, chunk) &&
			       !(ops.is_mmio && ops.is_mmio(pa, chunk));
		return rpc_lowmem_backed(st, cur, chunk);
	}
	if (st.data_translation_on) {
		ArchState arch_st{};
		if (!ops.try_arch_state || !ops.translate_arch_data || !ops.try_arch_state(&arch_st))
			return false;
		uint32_t pa = 0;
		if (!ops.translate_arch_data(cur, &pa))
			return false;
		return rpc_span_inside(st.ram_base, st.ram_size, pa, chunk) &&
		       !(ops.is_mmio && ops.is_mmio(pa, chunk));
	}
	return rpc_span_inside(st.ram_base, st.ram_size, cur, chunk) ||
	       (st.lowmem_aperture_size != 0 && rpc_span_inside(0u, st.lowmem_aperture_size, cur, chunk)) ||
	       (st.is_newworld && st.dr_alias_24bit_mapped && rpc_span_inside(0xFF000000u, 0x01000000u, cur, chunk));
}

template <typename ArchState>
static inline bool rpc_guard_is_mapped(const RpcMemGuardState &st,
                                       const RpcMemGuardOps &ops,
                                       uint32_t addr, uint32_t len)
{
	if (len == 0)
		return false;
	const uint64_t end = (uint64_t)addr + (uint64_t)len;
	if (end < (uint64_t)addr || end > 0x100000000ULL)
		return false;
	uint32_t done = 0;
	while (done < len) {
		const uint32_t cur = addr + done;
		const uint32_t page_left = 0x1000u - (cur & 0xFFFu);
		const uint32_t rem = len - done;
		const uint32_t chunk = rem < page_left ? rem : page_left;
		if (!rpc_guard_is_mapped_chunk<ArchState>(st, ops, cur, chunk))
			return false;
		done += chunk;
	}
	return true;
}

// Compute aligned search bounds without 32-bit wraparound.
static inline void rpc_mem_search_bounds(uint32_t req_start, uint32_t req_end,
                                         uint32_t ram_base, uint32_t ram_size,
                                         uint64_t *out_start, uint64_t *out_end)
{
	uint64_t s = req_start;
	uint64_t e = req_end;
	if (req_start == 0 && req_end == 0) {
		s = ram_base;
		e = (uint64_t)ram_base + (uint64_t)ram_size;
	}
	s = (s + 3ULL) & ~3ULL;
	if (e > 0x100000000ULL)
		e = 0x100000000ULL;
	*out_start = s;
	*out_end = e;
}

enum RpcVcbWalkStatus {
	RPC_VCB_UNREADABLE = -1,
	RPC_VCB_NOT_FOUND = 0,
	RPC_VCB_FOUND = 1,
};

// Walk Mac OS VCBQHdr (0x0358) off-thread through rpc_guard_read_* so host RPC
// calls never read un-translated physical RAM under Coherent/Routed VM-on.
template <typename ArchState>
static inline RpcVcbWalkStatus rpc_guard_find_vcb_for_drive(
	const RpcMemGuardState &st,
	const RpcMemGuardOps &ops,
	int16_t drive,
	char *name_out,
	unsigned name_size)
{
	if (name_out && name_size > 0)
		name_out[0] = 0;

	uint32_t vcb = 0;
	if (!rpc_guard_read_u32<ArchState>(st, ops, 0x0358u, &vcb))
		return RPC_VCB_UNREADABLE;
	if (vcb == 0u || vcb == 0xFFFFFFFFu || (vcb & 1u) != 0u)
		return RPC_VCB_UNREADABLE;

	enum { kVcbReadBytes = 0x4cu, kMaxVcbNodes = 128 };
	uint8_t buf[kVcbReadBytes];
	for (int n = 0; n < kMaxVcbNodes; ++n) {
		if ((vcb & 1u) != 0u || vcb == 0xFFFFFFFFu)
			return RPC_VCB_UNREADABLE;
		if (!rpc_guard_read_bytes<ArchState>(st, ops, vcb, kVcbReadBytes, buf))
			return RPC_VCB_UNREADABLE;

		const uint16_t sig = (uint16_t)(((uint16_t)buf[0x08] << 8) | buf[0x09]);
		const int16_t vcb_drive = (int16_t)(((uint16_t)buf[0x48] << 8) | buf[0x49]);
		if (vcb_drive == drive && (sig == 0x4244u || sig == 0x482bu)) {
			if (name_out && name_size > 0) {
				unsigned len = buf[0x2c];
				if (len > 27u)
					len = 27u;
				if (len > name_size - 1u)
					len = name_size - 1u;
				if (len > 0)
					memcpy(name_out, buf + 0x2d, len);
				name_out[len] = 0;
			}
			return RPC_VCB_FOUND;
		}

		vcb = ((uint32_t)buf[0] << 24) |
		      ((uint32_t)buf[1] << 16) |
		      ((uint32_t)buf[2] << 8)  |
		      (uint32_t)buf[3];
		if (vcb == 0u)
			return RPC_VCB_NOT_FOUND;
	}
	return RPC_VCB_UNREADABLE;
}

#endif /* RPC_MEM_GUARD_H */
