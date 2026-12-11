/*
 *  ns_xlate_jit_leaf.c - #36 Item 10.2b: Tier-1 -mgeneral-regs-only JIT data-TLB leaf fast-fill
 *
 *  WHY (technical).  On AArch64, ns_xlate_jit_miss_stub previously saved/restored all 32
 *  128-bit Q-regs (512 B) and ran serializing MRS/MSR FPCR + MRS/MSR FPSR on EVERY JIT
 *  data-TLB miss, even though 80-90% of JIT data misses hit the 4096-entry C guest_tlb!
 *  Compiling full ns_xlate_jit_miss with -mgeneral-regs-only is UNSAFE because it calls
 *  extern C++ TUs (mmio_bus.cpp, guest_data_mmu_live.cpp, guest_tlb.cpp memset, fprintf)
 *  that may emit NEON STP/LDP Q and silently clobber live V8..V31.
 *
 *  This dedicated translation unit is compiled with -mgeneral-regs-only and has ZERO
 *  external function calls, ZERO memset/memcpy, and ZERO FP/SIMD/FPCR/FPSR instructions
 *  (verified automatically by SheepShaver/tools/test_xlate_leaf_nosimd.py via objdump).
 *  It handles the 80-90% C-TLB RAM hit -> asymmetric JIT-TLB fill case while the stub saves
 *  only caller-saved GPRs + NZCV, returning the host base delta (> 1).  Every other case
 *  (NS_JIT_XLATE_LEAF_FASTFILL=0, C-TLB miss, MMIO, eager aperture, page straddle, DR=0,
 *  S1 low-memory disagreement, fixture hook, or uninitialized MMIO hook) returns 0 so
 *  ns_xlate_jit_miss_stub falls back to the Tier-2 full Q0-Q31 + FPCR + FPSR path.
 *
 *  Prior art / inspiration: #36 Item 10.2 retrospective and Dolphin/Ptolemy two-tier
 *  software-TLB fast-fill idioms (leaf GPR-only refill avoiding vector register spills).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "guest_xlate.h"

/* Rollback knob latch (NS_JIT_XLATE_LEAF_FASTFILL, default 1; set by ppc-jit.cpp).
 * Starts 0 (fail-closed to Tier-2) until JIT initialization resolves the env knob. */
uint32_t ns_xlate_leaf_fastfill_armed = 0;
uint64_t ns_xlate_leaf_hits = 0;
uint64_t ns_xlate_leaf_fallbacks = 0;

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)

extern volatile uint32_t ns_s1_low_armed;
extern volatile uint32_t ns_xlate_static_low_end;

/* Low-memory S1 constants matching s1_lowmem_view.h (kept pure C here). */
#define NS_XL_LEAF_S1_LOW_END   0x00c00000u
#define NS_XL_LEAF_S1_SHIFT_END 0x00bfc000u
#define NS_XL_LEAF_S1_SHIFT     0x00004000u

uint64_t ns_xlate_jit_leaf_fill(uint32_t ea, uint32_t flags, const void *regs_ptr)
{
	if (!ns_xlate_leaf_fastfill_armed)
		return 0;

	/* Fail closed to Tier-2 when the unit fixture hook is installed or before the
	 * first Tier-2 miss installs ns_xlate_mmio_registry_hook. */
	if (*ns_xlate_leaf_test_data_slot_ptr != NULL)
		goto fallback;
	if (*ns_xlate_leaf_mmio_hook_slot_ptr != ns_xlate_leaf_expected_mmio_hook)
		goto fallback;

	const uint32_t width = flags & 0xffu;
	const uint32_t store = (flags & 0x100u) != 0u ? 1u : 0u;
	if (width == 0u)
		goto fallback;

	/* Reject page straddles up front: matches guest_xlate_data() straddle check,
	 * proves ns_edp_crosses_edge_u8(ea, width) is false (EDP is 4 KiB-aligned),
	 * and guarantees pa + width cannot overflow uint32_t. */
	if ((ea & 0xfffu) + width > 0x1000u)
		goto fallback;

	if (!ns_xlate_armed || !*ns_xlate_leaf_ready_ptr)
		goto fallback;

	const uint32_t msr = *(const uint32_t *)((const uint8_t *)regs_ptr + ns_xlate_leaf_msr_offset);
	if ((msr & 0x10u) == 0u)
		goto fallback;

	/* Provably below every registered MMIO region and aperture (mmio_fast_clear_lo == 0
	 * before lazy init, when NS_MMIO_SPAN_HULL=0, or when NS_MMIO_SPAN_CENSUS=1). */
	const uint64_t clear_lo = *ns_xlate_leaf_mmio_fast_clear_lo_ptr;
	if (clear_lo == 0u || (uint64_t)ea + (uint64_t)width > clear_lo)
		goto fallback;

	guest_tlb_t *const tlb = ns_xlate_leaf_tlb_ptr;
	/* Conservative 16 MiB-chunk eager-aperture pre-filter (false guarantees no eager
	 * aperture, including EDP/KDP/IRP/68k-arena/ROM-area, overlaps ea). */
	if (guest_tlb_maybe_eager_aperture(tlb, ea))
		goto fallback;

	/* Direct-mapped C-TLB lookup (4096 entries, READ=0 / WRITE=1). */
	const uint32_t slot = (ea >> 12) & (GUEST_TLB_ENTRIES - 1u);
	const uint32_t tag = (ea & 0xfffff000u) | ((msr & 0x4000u) ? 0x2u : 0x0u) | 0x1u;
	const guest_tlb_entry_t *const ent = &tlb->table[store][slot];
	if (ent->tag != tag)
		goto fallback;

	const uint32_t pa = ent->pa_page | (ea & 0xfffu);

	/* Verify PA span lies inside registered RAM geometry (matches ram_extent_for_span). */
	if (!ns_xlate_leaf_geo_state.valid)
		goto fallback;
	const uint32_t ram_count = ns_xlate_leaf_geo_state.ram_count;
	uintptr_t host_addr = 0;
	uint32_t found = 0;
	for (uint32_t i = 0; i < ram_count && i < 2u; ++i) {
		const ns_xlate_leaf_ram_extent_t *const ext = &ns_xlate_leaf_geo_state.ram[i];
		if (!ext->present || pa < ext->base)
			continue;
		const uint64_t off = (uint64_t)pa - (uint64_t)ext->base;
		if (off + (uint64_t)width <= (uint64_t)ext->size) {
			host_addr = ext->host_base + (uintptr_t)off;
			found = 1;
			break;
		}
	}
	if (!found)
		goto fallback;

	/* Match ns_xlate_low_note / s1::xlate_low_consistent: on disagreement, fall back
	 * to Tier-2 so ns_xlate_low_disagree activates S1a or fail-stops. */
	if (ea < NS_XL_LEAF_S1_LOW_END) {
		if (ns_s1_low_armed != 0u) {
			if (ea < ns_xlate_static_low_end &&
			    ea < NS_XL_LEAF_S1_SHIFT_END &&
			    pa != ea + NS_XL_LEAF_S1_SHIFT)
				goto fallback;
		} else {
			if (pa != ea)
				goto fallback;
		}
	}

	const uint64_t base = (uint64_t)host_addr - (uint64_t)ea;
	/* Never collide with Tier-2 sentinel returns 0 (slow exit) or 1 (keep route). */
	if (base <= 1u)
		goto fallback;

	/* Commit identical counters and mirror entries as Tier-2 ns_xlate_jit_miss(). */
	++tlb->stats.hits[store];
	++ns_xlate_leaf_counts_ptr->data[store][GUEST_XLATE_OK];
	++(*ns_xlate_leaf_jit_miss_ptr);
	++(*ns_xlate_leaf_jit_fill_ptr);
	++ns_xlate_leaf_hits;

	if (store) {
		ns_xlate_jit_tlb_put(1u, ea, msr, base);
		ns_xlate_jit_tlb_put(0u, ea, msr, base);
	} else {
		ns_xlate_jit_tlb_put(0u, ea, msr, base);
	}
	return base;

fallback:
	++ns_xlate_leaf_fallbacks;
	return 0;
}

#else

uint64_t ns_xlate_jit_leaf_fill(uint32_t ea, uint32_t flags, const void *regs_ptr)
{
	(void)ea;
	(void)flags;
	(void)regs_ptr;
	return 0;
}

#endif
