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
 *  It handles:
 *    1) The 80-90% single-page C-TLB RAM hit -> asymmetric JIT-TLB fill case while the stub
 *       saves only caller-saved GPRs + NZCV, returning the host base delta (> 1).
 *    2) Contiguous-PA 4 KiB page straddles (NS_JIT_XLATE_LEAF_STRADDLE, default ON) for
 *       scalar, lmw/stmw, and SEQ-SPAN-COALESCE spans when BOTH page0 and page1 already hit
 *       in the C-TLB with pa1 == pa0 + 0x1000 within one RAM extent, zero eager-aperture
 *       overlap, and S1 consistency -- returning the host base delta directly WITHOUT
 *       inserting into the single-page JIT TLB and WITHOUT mutating PTE R/C bits.
 *  Every other case (NS_JIT_XLATE_LEAF_FASTFILL=0, C-TLB miss, MMIO, eager aperture,
 *  discontiguous or cold-page straddle, DR=0, S1 low-memory disagreement, fixture hook, or
 *  uninitialized MMIO hook) returns 0 so ns_xlate_jit_miss_stub falls back to the Tier-2
 *  full Q0-Q31 + FPCR + FPSR path.
 *
 *  Prior art / inspiration: #36 Item 10.2 retrospective and Dolphin/Ptolemy two-tier
 *  software-TLB fast-fill idioms (leaf GPR-only refill avoiding vector register spills).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "guest_xlate.h"

/* Rollback knob latches (NS_JIT_XLATE_LEAF_FASTFILL & NS_JIT_XLATE_LEAF_STRADDLE, default 1;
 * set by ppc-jit.cpp). Start 0 (fail-closed to Tier-2) until JIT init resolves env knobs. */
uint32_t ns_xlate_leaf_fastfill_armed = 0;
uint64_t ns_xlate_leaf_hits = 0;
uint64_t ns_xlate_leaf_fallbacks = 0;
uint32_t ns_xlate_leaf_straddle_armed = 0;
uint64_t ns_xlate_leaf_straddle_hits = 0;
uint64_t ns_xlate_leaf_straddle_fallbacks = 0;

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)

extern volatile uint32_t ns_s1_low_armed;
extern volatile uint32_t ns_xlate_static_low_end;

/* Low-memory S1 constants matching s1_lowmem_view.h (kept pure C here). */
#define NS_XL_LEAF_S1_LOW_END   0x00c00000u
#define NS_XL_LEAF_S1_SHIFT_END 0x00bfc000u
#define NS_XL_LEAF_S1_SHIFT     0x00004000u

static inline __attribute__((always_inline)) bool ns_xl_leaf_s1_consistent(uint32_t ea, uint32_t pa)
{
	if (ea < NS_XL_LEAF_S1_LOW_END) {
		if (ns_s1_low_armed != 0u) {
			if (ea < ns_xlate_static_low_end &&
			    ea < NS_XL_LEAF_S1_SHIFT_END &&
			    pa != ea + NS_XL_LEAF_S1_SHIFT)
				return false;
		} else {
			if (pa != ea)
				return false;
		}
	}
	return true;
}

static inline __attribute__((always_inline)) const guest_tlb_entry_t *
ns_xl_leaf_lookup_ctlb(const guest_tlb_t *tlb, uint32_t store, uint32_t slot, uint32_t tag)
{
	const guest_tlb_entry_t *const ways = tlb->table[store][slot];
	const uint32_t nways = tlb->data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;
	for (uint32_t w = 0; w < nways; ++w) {
		if (ways[w].tag == tag)
			return &ways[w];
	}
	return NULL;
}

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

	/* Check whether [ea, ea + width) crosses a 4 KiB page boundary.  Since width <= 255
	 * (< 4096), any non-wrapping straddle crosses at most one boundary (page0 -> page1). */
	const bool straddle = ((ea & 0xfffu) + width) > 0x1000u;
	if (straddle && !ns_xlate_leaf_straddle_armed)
		goto straddle_fallback;

	/* Reject 32-bit EA wrap up front so ea_end and page1 cannot wrap uint32_t. */
	const uint64_t ea_end_excl = (uint64_t)ea + (uint64_t)width;
	if (ea_end_excl > UINT64_C(0x100000000))
		goto any_fallback;

	if (!ns_xlate_armed || !*ns_xlate_leaf_ready_ptr)
		goto any_fallback;

	const uint32_t msr = *(const uint32_t *)((const uint8_t *)regs_ptr + ns_xlate_leaf_msr_offset);
	if ((msr & 0x10u) == 0u)
		goto any_fallback;

	/* Provably below every registered MMIO region and aperture (mmio_fast_clear_lo == 0
	 * before lazy init, when NS_MMIO_SPAN_HULL=0, or when NS_MMIO_SPAN_CENSUS=1). */
	const uint64_t clear_lo = *ns_xlate_leaf_mmio_fast_clear_lo_ptr;
	if (clear_lo == 0u || ea_end_excl > clear_lo)
		goto any_fallback;

	guest_tlb_t *const tlb = ns_xlate_leaf_tlb_ptr;
	/* Conservative 16 MiB-chunk eager-aperture pre-filter (false guarantees no eager
	 * aperture, including EDP/KDP/IRP/68k-arena/ROM-area, overlaps the span).  For a
	 * straddle, check BOTH endpoints so a span entering an eager chunk fails closed. */
	if (guest_tlb_maybe_eager_aperture(tlb, ea))
		goto any_fallback;
	if (straddle && guest_tlb_maybe_eager_aperture(tlb, (uint32_t)(ea_end_excl - 1u)))
		goto straddle_fallback;

	const uint32_t pr_bit = (msr & 0x4000u) ? 0x2u : 0x0u;
	const uint32_t page0 = ea & 0xfffff000u;
	const uint32_t slot0 = (page0 >> 12) & (GUEST_TLB_ENTRIES - 1u);
	const uint32_t tag0 = page0 | pr_bit | 0x1u;
	const guest_tlb_entry_t *const ent0 = ns_xl_leaf_lookup_ctlb(tlb, store, slot0, tag0);
	if (ent0 == NULL)
		goto any_fallback;

	const uint32_t pa_page0 = ent0->pa_page;
	if (straddle) {
		/* Both pages must already reside in the C-TLB for this PR and access kind
		 * (proving R and, for stores, C are already set with zero PTE mutation) AND
		 * map to physically adjacent frames so [host0, host0 + width) is contiguous. */
		if (pa_page0 >= 0xfffff000u)
			goto straddle_fallback;
		const uint32_t page1 = page0 + 0x1000u;
		const uint32_t slot1 = (page1 >> 12) & (GUEST_TLB_ENTRIES - 1u);
		const uint32_t tag1 = page1 | pr_bit | 0x1u;
		const guest_tlb_entry_t *const ent1 = ns_xl_leaf_lookup_ctlb(tlb, store, slot1, tag1);
		if (ent1 == NULL || ent1->pa_page != pa_page0 + 0x1000u)
			goto straddle_fallback;
	}

	const uint32_t pa = pa_page0 | (ea & 0xfffu);

	/* Verify the ENTIRE PA span [pa, pa + width) lies inside a single registered RAM
	 * extent (matches ram_extent_for_span and rejects cross-extent straddles). */
	if (!ns_xlate_leaf_geo_state.valid)
		goto any_fallback;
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
		goto any_fallback;

	/* Match ns_xlate_low_note / s1::xlate_low_consistent on both pages: on disagreement,
	 * fall back to Tier-2 so ns_xlate_low_disagree activates S1a or fail-stops. */
	if (!ns_xl_leaf_s1_consistent(ea, pa))
		goto any_fallback;
	if (straddle && !ns_xl_leaf_s1_consistent(page0 + 0x1000u, pa_page0 + 0x1000u))
		goto straddle_fallback;

	const uint64_t base = (uint64_t)host_addr - (uint64_t)ea;
	/* Never collide with Tier-2 sentinel returns 0 (slow exit) or 1 (keep route). */
	if (base <= 1u)
		goto any_fallback;

	/* Commit counters matching Tier-2 ns_xlate_jit_miss(). */
	++tlb->stats.hits[store];
	++ns_xlate_leaf_counts_ptr->data[store][GUEST_XLATE_OK];
	++(*ns_xlate_leaf_jit_miss_ptr);
	++(*ns_xlate_leaf_jit_fill_ptr);
	++ns_xlate_leaf_hits;

	if (straddle) {
		/* Never insert a straddling translation into the single-page JIT TLB: keeping
		 * ns_xlate_jit_tlb strictly single-page guarantees a later tlbie/mtsr on page1
		 * cannot leave a stale page0 entry serving a straddle across page0|page1. */
		++ns_xlate_leaf_straddle_hits;
		return base;
	}

	if (store) {
		ns_xlate_jit_tlb_put(1u, ea, msr, base);
		ns_xlate_jit_tlb_put(0u, ea, msr, base);
	} else {
		ns_xlate_jit_tlb_put(0u, ea, msr, base);
	}
	return base;

any_fallback:
	if (straddle) {
straddle_fallback:
		++ns_xlate_leaf_straddle_fallbacks;
	}
fallback:
	++ns_xlate_leaf_fallbacks;
	return 0;
}

#else

static inline __attribute__((always_inline)) const guest_tlb_entry_t *
ns_xl_leaf_lookup_ctlb(const guest_tlb_t *tlb, uint32_t store, uint32_t slot, uint32_t tag)
{
	const guest_tlb_entry_t *const ways = tlb->table[store][slot];
	const uint32_t nways = tlb->data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;
	for (uint32_t w = 0; w < nways; ++w) {
		if (ways[w].tag == tag)
			return &ways[w];
	}
	return NULL;
}

uint64_t ns_xlate_jit_leaf_fill(uint32_t ea, uint32_t flags, const void *regs_ptr)
{
	(void)ea;
	(void)flags;
	(void)regs_ptr;
	return 0;
}

#endif
