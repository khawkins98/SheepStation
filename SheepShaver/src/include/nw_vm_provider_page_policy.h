/*
 *  nw_vm_provider_page_policy.h - #1947 F2: whether the ptch 420 provider-page
 *  `fe4a` seam is written, and what ns_nw_vm_provider_page_install() returns.
 *
 *  WHAT THE SEAM IS (technical).  At VM-shadow publish the glue authenticates the
 *  live ptch 420 provider (services = [$0CF0], provider = services+0x4c, exactly
 *  one `move.l d7,-(sp); jsr d16(pc)` caller with its full helper prologue and
 *  continuation) and replaces that `move.l d7,-(sp)` (0x2f07) with `fe4a`
 *  OP_FIX_MEMTOP.  The consumer in execute_emul_op() rebases D7 from a relocated
 *  page number (carrying RAMBase>>12) to Apple's zero-based page number, then
 *  performs the push.
 *
 *  WHY RAMBase == 0 SKIPS IT (technical).  With RAM at physical zero D7 is
 *  already zero-based; the consumer's shape test (`RAMBase != 0`) fails on every
 *  arrival and it pushes D7 unchanged, i.e. it re-implements the authored
 *  instruction through a host round trip.  Measured on the #1883 review's VM-on
 *  arms: 4,833-7,864 arrivals per boot, every one `REFUSED`, 77% of control
 *  `c1`'s log (docs/newworld-boot/I1883-DEPTH1-EMULOP-REVIEW.md §4.2, F2).  This
 *  mirrors the range adapter's `physical-zero-organic` rule in rsrc_patches.cpp,
 *  which authenticates its seam in both geometries but arms it only for
 *  relocated RAM.
 *
 *  WHY (plain).  We were swapping one guest instruction for a trap that did the
 *  exact same thing, thousands of times a boot, and logging "REFUSED" each time
 *  as if something had gone wrong.  Leave the guest's own instruction in place.
 *
 *  THE RETURN CONTRACT - DO NOT CHANGE WITHOUT READING THE CALLER.  The install
 *  runs inside PPC_OP_NW_VM_SHADOW_PUBLISH, which calls abort() when it returns
 *  false.  A skip is a SUCCESSFUL outcome (the guest's instruction is already
 *  correct), so it must return true.  Returning false here would turn this
 *  noise fix into a crash on every VM-on boot.
 *
 *  DELIBERATE LIMITS - do not widen:
 *    - Authentication still runs first in BOTH geometries.  A missing table,
 *      an out-of-range provider or matches != 1 is REFUSED (install returns
 *      false, publish aborts) exactly as before this change; the skip only
 *      applies to an authenticated provider.  Do not move the skip ahead of
 *      authentication - that would silently drop the fail-closed check.
 *    - Only RAMBase == 0 skips.  Any relocated base keeps the seam, because
 *      there the rebase is the whole point.
 *    - `force_seam` (NS_NW_VM_PROVIDER_PAGE_PHYS_ZERO_SEAM=1) exists only to run
 *      a within-binary control arm of the pre-#1947 behaviour.
 *
 *  WHAT THIS DOES NOT ESTABLISH.  It is a pure decision.  It says nothing about
 *  whether the authentication read the right guest bytes, whether the guest
 *  reaches the provider, or whether dropping the host round trip changes guest
 *  timing - that is what the #1947 matched VM-on pair measures.
 */
#ifndef NW_VM_PROVIDER_PAGE_POLICY_H
#define NW_VM_PROVIDER_PAGE_POLICY_H

#include <stdint.h>

enum NsProviderPageVerdict {
	NS_PROVIDER_PAGE_REFUSED = 0,        /* not NewWorld, or authentication failed */
	NS_PROVIDER_PAGE_INSTALL_SEAM = 1,   /* write fe4a and arm the continuation */
	NS_PROVIDER_PAGE_SKIP_PHYS_ZERO = 2  /* authored move.l d7,-(sp) is already correct */
};

/* `authenticated` means: services and provider inside RAM AND exactly one
 * complete caller/helper match.  The caller computes it; this decides. */
static inline NsProviderPageVerdict
ns_nw_vm_provider_page_verdict(bool newworld, bool authenticated,
                               uint32_t ram_base, bool force_seam)
{
	if (!newworld || !authenticated)
		return NS_PROVIDER_PAGE_REFUSED;
	if (ram_base == 0 && !force_seam)
		return NS_PROVIDER_PAGE_SKIP_PHYS_ZERO;
	return NS_PROVIDER_PAGE_INSTALL_SEAM;
}

/* What ns_nw_vm_provider_page_install() returns to the shadow publish. */
static inline bool ns_nw_vm_provider_page_install_ok(NsProviderPageVerdict v)
{
	return v != NS_PROVIDER_PAGE_REFUSED;
}

/* Whether the guest's code is modified (fe4a written, continuation armed). */
static inline bool ns_nw_vm_provider_page_writes_seam(NsProviderPageVerdict v)
{
	return v == NS_PROVIDER_PAGE_INSTALL_SEAM;
}

#endif /* NW_VM_PROVIDER_PAGE_POLICY_H */
