#ifndef NS_VM_IRP_APERTURE_H
#define NS_VM_IRP_APERTURE_H
#include <stdint.h>

/*
 * Note (#2871 Phase C prep): the unused NsVmIrpAperture / ns_m18_vm_irp_aperture_*
 * scaffold (dead classifier path VM_DATA_IRP_DIRECT, never called at runtime;
 * see FALSIFICATION-LEDGER 1620-VM-DATA-IRP-DIRECT-IS-RUNTIME-PRECEDENT) has been
 * removed.  The #2041 K2 host-page collateral record below remains live while
 * ns_m18_irp_alias is active.
 *
 * #2041: the IRP alias's host-page COLLATERAL, in guest (NATMEM_EMU logical) space.
 *
 * WHY (technical): ns_m18_irp_alias shares ONE 4 KiB guest page (the logical IRP) with
 * the live NK IRP in the 68k context's NATMEM_EMU view.  On a 16 KiB host the kernel
 * can only share whole 16 KiB granules, so [lo,hi) minus [req_lo,req_hi) -- guest
 * 0x68ff5000..0x68ff7fff on the measured layout -- is ALSO shared with the live pages
 * behind it, but only in NATMEM_EMU.  Every lane that serves the forge realm through
 * NATMEM_EMU would then read different bytes there than host C++ and the legacy JIT,
 * which serve it through NATMEM (#2041 split-view analysis).  Emulator-authored cells
 * live in those pages: the table[0] cold/warm word 0x68ff6080 and the Mixed Mode save
 * pool 0x68ff5800 (rom_patches.cpp).  An interpreted or ijit table[0] entry would read
 * the live word (0), take the cold arm and restart the 68k.
 * WHY (plain): one guest address had two different contents depending on which engine
 * ran the instruction.  This record lets the non-arena lanes serve the collateral from
 * the same bytes host code sees, so only the page the alias was meant for is shared.
 *
 * Contains() admits only an operand FULLY inside the collateral.  An operand that
 * straddles the requested page and the collateral keeps its previous route: neither
 * view is right for it, and no such access is known.  NOT covered: arena PCs (the 68k
 * emulator itself, whose A64 JIT adds NATMEM_EMU directly and cannot be rerouted per
 * access).  They keep seeing the live pages, which the NK's own PageMap puts behind
 * those logical addresses (SUSPECTED from the NK's CreateArea [68ff5000 68ffefff] log).
 */
struct NsVmAliasCollateral {
	uint32_t lo, hi;          /* whole mapped range, [lo,hi); hi==lo means unpublished */
	uint32_t req_lo, req_hi;  /* the page the site asked for, [req_lo,req_hi) */
};

static inline bool NsVmAliasCollateralContains(const NsVmAliasCollateral &c,
	uint32_t ea, uint32_t width)
{
	if (!width || c.hi <= c.lo)
		return false;
	const uint64_t end = (uint64_t)ea + width;
	if (ea < c.lo || end > (uint64_t)c.hi)
		return false;
	/* disjoint from the requested page */
	return end <= (uint64_t)c.req_lo || ea >= c.req_hi;
}

/* Published once by ns_m18_irp_alias when it installs a WIDENED alias; all zero
 * otherwise (guard off, exact alias on a 4 KiB host, refusal, or alias not armed).
 * Emulation-thread owned, like ns_m18_vm_shadow_geometry. */
extern "C" NsVmAliasCollateral ns_m18_irp_collateral;
/* Operands rerouted to the NATMEM (forge) view: [0] interpreter, [1] ijit scalar. */
extern "C" volatile uint64_t ns_m18_irp_collateral_routes[2];

#endif
