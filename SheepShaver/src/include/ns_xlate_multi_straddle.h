/*
 *  ns_xlate_multi_straddle.h -- Round 3 Track 3.4: 2-page mapped-RAM straddle
 *  helper for lmw/stmw (`NS_JIT_XLATE_STRADDLE`).
 *
 *  WHY (technical). Under Mac OS 9 VM-on, stack/heap frames frequently map
 *  adjacent virtual 4 KiB pages to non-contiguous physical frames, causing
 *  lmw/stmw operands that straddle a page boundary to take GUEST_XLATE_STRADDLE
 *  slow exits out of the JIT block. This helper pre-validates BOTH pages
 *  non-mutatingly (ZERO PTE R/C writes, ZERO TLB insertions if either page
 *  fails), then resolves/commits strictly single-page translations via
 *  guest_xlate_data() and copies big-endian words between RSTATE.gpr[start..31]
 *  and (host0[0..len0), host1[0..len1)) for both aligned and unaligned EAs.
 *
 *  Shared header-only core so `ppc-execute.cpp` (`ns_xlate_multi_straddle_c`)
 *  and standalone machine unit tests (`test_xlate_multi_straddle.cpp`) compile
 *  the exact same logic without duplicating it.
 *
 *  WHAT THIS DOES NOT ESTABLISH: does not handle r31-only (start_reg > 30),
 *  32-bit EA wrap, MMIO/aperture/EDP/KDP/IRP spans, or real mode (DR=0);
 *  all such cases return 1u so the caller falls through cleanly to slow_exit.
 */
#ifndef NEWSHEEP_NS_XLATE_MULTI_STRADDLE_H
#define NEWSHEEP_NS_XLATE_MULTI_STRADDLE_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "guest_xlate.h"
#include "mmio_bus.h"
#include "edp_redirect.h"
#include "ns_kdp_inforec_alias.h"
#include "ns_irp_redirect.h"

struct powerpc_registers;

#ifdef __cplusplus
extern "C" {
#endif

/* Cold helper invoked from `ns_xlate_multi_straddle_stub` with caller-saved
 * args (X0=W0 ea, W1=W11 desc = start_reg[4:0] | (is_store << 5), X2=X20
 * rstate). Returns 0u on success, 1u on fallback to slow_exit (with zero PTE
 * R/C, RAM, or RSTATE mutation). */
uint64_t ns_xlate_multi_straddle_c(uint32_t ea, uint32_t desc, struct powerpc_registers *rstate);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus

enum {
	NS_XLATE_PPCR_GPR_OFFSET = 0u,
	NS_XLATE_PPCR_MSR_OFFSET = 1224u
};

/* Core implementation parameterized on `DropPage2WriteCheck` (always `false`
 * in production; `true` only in Required-RED mutant unit tests to verify the
 * Page-1 PTE C-bit / RAM atomicity assertion catches a dropped Page-2 write
 * check). */
template<bool DropPage2WriteCheck = false>
static inline uint64_t ns_xlate_multi_straddle_exec(
	uint32_t ea, uint32_t desc, void *rstate_ptr,
	bool s1_low_armed, uint32_t static_low_end,
	void (*low_note_fn)(uint32_t, uint32_t, const char *) = nullptr,
	uint32_t gpr_offset = NS_XLATE_PPCR_GPR_OFFSET,
	uint32_t msr_offset = NS_XLATE_PPCR_MSR_OFFSET)
{
	uint8_t *const rstate = reinterpret_cast<uint8_t *>(rstate_ptr);
	if (!rstate)
		return 1u;
	const uint32_t start_reg = desc & 0x1fu;
	const bool is_store = (desc & 0x20u) != 0;
	if (start_reg > 30u)
		return 1u;
	const uint32_t num_regs = 32u - start_reg;
	const uint32_t width = num_regs * 4u;
	const uint32_t msr = *reinterpret_cast<const uint32_t *>(rstate + msr_offset);
	if (!ns_xlate_armed || (msr & 0x10u) == 0 || (msr & 1u) != 0)
		return 1u;
	const uint64_t ea_end = static_cast<uint64_t>(ea) + static_cast<uint64_t>(width);
	if (ea_end > UINT64_C(0x100000000))
		return 1u;
	if (MMIOApertureSpanInRange(ea, width) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(ea, width)))
		return 1u;
	if (ns_edp_redirect_live_edp != 0 &&
	    (((ea & 0xfffff000u) == NS_EDP_REDIRECT_FORGE_EDP) ||
	     (static_cast<uint64_t>(ea) < static_cast<uint64_t>(NS_EDP_REDIRECT_FORGE_EDP) + NS_EDP_REDIRECT_PAGE &&
	      ea_end > static_cast<uint64_t>(NS_EDP_REDIRECT_FORGE_EDP)) ||
	     ns_edp_crosses_edge_u8(ea, static_cast<uint8_t>(width))))
		return 1u;
	if (ns_kdp_inforec_alias_live_kdp != 0 &&
	    static_cast<uint64_t>(ea) < static_cast<uint64_t>(NS_KDP_INFOREC_ALIAS_BASE) + NS_KDP_INFOREC_ALIAS_SIZE &&
	    ea_end > static_cast<uint64_t>(NS_KDP_INFOREC_ALIAS_BASE))
		return 1u;
	if (ns_irp_redirect_live_irp != 0 &&
	    ((static_cast<uint64_t>(ea) < static_cast<uint64_t>(NS_IRP_REDIRECT_FORGE_BASE) + NS_IRP_REDIRECT_PAGE_SIZE &&
	      ea_end > static_cast<uint64_t>(NS_IRP_REDIRECT_FORGE_BASE)) ||
	     ns_irp_redirect_crosses_edge(ea, width)))
		return 1u;

	const uint32_t off0 = ea & 0xfffu;
	const bool straddle = (static_cast<uint64_t>(off0) + static_cast<uint64_t>(width)) > 0x1000u;
	const uint32_t len0 = straddle ? (0x1000u - off0) : width;
	const uint32_t page1 = straddle ? ((ea & 0xfffff000u) + 0x1000u) : 0u;
	const uint32_t len1 = straddle ? (width - len0) : 0u;

	/* Strictly non-mutating 2-page validation BEFORE any PTE R/C commit or
	 * TLB insertion. */
	if (!DropPage2WriteCheck) {
		if (guest_xlate_probe_ram_nopte_mutate(ea, width, is_store, msr,
		                                       s1_low_armed, static_low_end,
		                                       nullptr, nullptr) != GUEST_XLATE_OK)
			return 1u;
	} else {
		if (guest_xlate_probe_ram_nopte_mutate(ea, len0, is_store, msr,
		                                       s1_low_armed, static_low_end,
		                                       nullptr, nullptr) != GUEST_XLATE_OK)
			return 1u;
		if (straddle &&
		    guest_xlate_probe_ram_nopte_mutate(page1, len1, false, msr,
		                                       s1_low_armed, static_low_end,
		                                       nullptr, nullptr) != GUEST_XLATE_OK)
			return 1u;
	}

	/* Both pages are proven valid mapped RAM; now resolve/commit single-page
	 * entries (never inserting a straddling entry into s_xlate_tlb). */
	uint8_t *host0 = nullptr;
	uint8_t *host1 = nullptr;
	uint32_t pa0 = 0, pa1 = 0;
	if (guest_xlate_data(ea, len0, is_store, msr, &host0, &pa0, nullptr) != GUEST_XLATE_OK ||
	    !host0)
		return 1u;
	if (straddle) {
		if (guest_xlate_data(page1, len1, is_store, msr, &host1, &pa1, nullptr) != GUEST_XLATE_OK ||
		    !host1)
			return 1u;
	}
	if (low_note_fn) {
		low_note_fn(ea, pa0, "jit-data");
		if (straddle)
			low_note_fn(page1, pa1, "jit-data");
	}

	uint32_t *const gpr = reinterpret_cast<uint32_t *>(rstate + gpr_offset);
	for (uint32_t i = 0; i < num_regs; ++i) {
		const uint32_t base_off = i * 4u;
		if (is_store) {
			const uint32_t v = gpr[start_reg + i];
			const uint8_t be[4] = {
				static_cast<uint8_t>(v >> 24),
				static_cast<uint8_t>(v >> 16),
				static_cast<uint8_t>(v >> 8),
				static_cast<uint8_t>(v)
			};
			if (base_off + 4u <= len0) {
				memcpy(host0 + base_off, be, 4u);
			} else if (base_off >= len0) {
				memcpy(host1 + (base_off - len0), be, 4u);
			} else {
				for (uint32_t b = 0; b < 4u; ++b) {
					const uint32_t idx = base_off + b;
					if (idx < len0)
						host0[idx] = be[b];
					else
						host1[idx - len0] = be[b];
				}
			}
		} else {
			uint8_t be[4];
			if (base_off + 4u <= len0) {
				memcpy(be, host0 + base_off, 4u);
			} else if (base_off >= len0) {
				memcpy(be, host1 + (base_off - len0), 4u);
			} else {
				for (uint32_t b = 0; b < 4u; ++b) {
					const uint32_t idx = base_off + b;
					be[b] = (idx < len0) ? host0[idx] : host1[idx - len0];
				}
			}
			gpr[start_reg + i] =
				(static_cast<uint32_t>(be[0]) << 24) |
				(static_cast<uint32_t>(be[1]) << 16) |
				(static_cast<uint32_t>(be[2]) << 8) |
				static_cast<uint32_t>(be[3]);
		}
	}
	return 0u;
}

#endif /* __cplusplus */

#endif /* NEWSHEEP_NS_XLATE_MULTI_STRADDLE_H */
