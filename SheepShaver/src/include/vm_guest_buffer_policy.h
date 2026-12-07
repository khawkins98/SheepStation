/*
 *  vm_guest_buffer_policy.h - #2017: the routing decision of
 *  vm_guest_buffer_host_ex(), as a pure function.
 *
 *  WHY IT IS SEPARATE.  The decision "fast path, flat path, slow path or refuse"
 *  is where #2017's behaviour lives, and vm_guest_buffer.cpp cannot be compiled
 *  offline (it needs the CPU core, the paged-MMU singleton and the NATMEM
 *  globals).  Keeping the decision here, with no dependency beyond <stdint.h>,
 *  lets tools/test_hle_guest_span.py compile THIS file unchanged and check every
 *  route, with mutations, without a boot.  vm_guest_buffer.cpp is the only
 *  production caller.
 *
 *  The route does not produce a pointer.  The caller turns a SERVED route into
 *  vm_do_get_real_address_width(addr, len), the same function every flat
 *  accessor uses, so a served pointer is the flat pointer by construction.
 */

#ifndef NS_VM_GUEST_BUFFER_POLICY_H
#define NS_VM_GUEST_BUFFER_POLICY_H

#include <stdint.h>

#include "vm_guest_buffer.h"

/* One host-backed guest range [base, base + size).  size == 0 declares nothing. */
typedef struct {
	uint32_t base;
	uint32_t size;
} vmgb_region_t;

/* Returned by vmgb_route() when the span needs the paged-MMU slow path. */
#define VMGB_ROUTE_SLOW (-1)

/* Is [addr, addr+len) wholly inside [base, base+size)?  64-bit throughout so a
 * span that wraps the 32-bit guest space is rejected rather than aliased -- the
 * wrong-field/wrong-bound class (#1653) is exactly this arithmetic done in 32
 * bits against a field that happened to be nearby. */
static inline int vmgb_span_inside(uint32_t base, uint32_t size, uint32_t addr, uint32_t len)
{
	if (size == 0)
		return 0;
	const uint64_t lo = (uint64_t)base;
	const uint64_t hi = lo + (uint64_t)size;
	const uint64_t a = (uint64_t)addr;
	return a >= lo && a + (uint64_t)len <= hi;
}

/* Route one span.  Returns a VMGB_* code (a refusal, VMGB_SERVED_HOST_REGION or
 * VMGB_SERVED_FLAT_NO_MMU) or VMGB_ROUTE_SLOW.  `is_mmio` is vm_is_mmio() in
 * production; it is asked about both endpoints and only for a non-empty,
 * non-wrapping span.
 *
 * ORDER, and why each step is where it is:
 *   1. len == 0 and a wrapping span are refused before anything else: there is
 *      no byte to resolve, or no single span to resolve.
 *   2. Trapped device space is never a buffer, on any arm.  The flat path
 *      aborted in Mac2HostAddr there too.
 *   3. Declared host-backed regions are served on every arm (the fast path).
 *   4. #2017: with NO paged MMU (OldWorld, or NS_M18_PAGED_MMU=0) every other
 *      span is served FLAT.
 *        WHY (technical).  With g_paged_mmu_active clear there is no guest
 *        translation anywhere in the emulator: vm_do_get_real_address_width() is
 *        VMBaseDiff + addr, every ReadMacInt/WriteMacInt in the same handler
 *        already trusts that, and the #1691 hazard -- a legal LOGICAL address
 *        whose translation our consult cannot see -- has no logical space to
 *        live in.  A refusal here therefore protected against nothing the rest
 *        of the handler was not already exposed to, and it changed behaviour
 *        where the pre-#1934 flat path worked: ROM/SheepMem pointers when the
 *        [HOST-EXEC-WINDOW] declaration was withheld (#2017 a), and a Prime
 *        ioBuffer aimed at host-backed video memory (#2017 b).
 *        WHY (plain).  Without a guest MMU the address the guest gives us IS the
 *        address; refusing it only broke things that used to work.
 *        WHAT THIS DOES NOT ESTABLISH.  That the span is host-backed.  A pointer
 *        into unmapped NATMEM faults exactly as the flat accessor did before
 *        #1934 -- this restores that behaviour, it does not improve on it.
 *   5. Otherwise the paged MMU is asked (VMGB_ROUTE_SLOW).  Step 4 cannot widen a
 *      VM-on arm: guest VM requires the paged MMU, so such an arm never gets
 *      there. */
static inline int vmgb_route(const vmgb_region_t *regions, unsigned n_regions,
                             int paged_mmu_active, int (*is_mmio)(uint32_t),
                             uint32_t addr, uint32_t len)
{
	if (len == 0)
		return VMGB_REFUSED_ZERO_LEN;
	if ((uint64_t)addr + (uint64_t)len > UINT64_C(0x100000000))
		return VMGB_REFUSED_WRAP;
	if (is_mmio(addr) || is_mmio(addr + len - 1))
		return VMGB_REFUSED_MMIO;
	for (unsigned i = 0; i < n_regions; i++)
		if (vmgb_span_inside(regions[i].base, regions[i].size, addr, len))
			return VMGB_SERVED_HOST_REGION;
	if (!paged_mmu_active)
		return VMGB_SERVED_FLAT_NO_MMU;
	return VMGB_ROUTE_SLOW;
}

#endif
