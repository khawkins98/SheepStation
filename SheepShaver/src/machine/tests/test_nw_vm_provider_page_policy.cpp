/* #1947 F2: offline contract for ns_nw_vm_provider_page_install()'s decision.
 *
 * WHY THIS EXISTS.  The install runs inside PPC_OP_NW_VM_SHADOW_PUBLISH, which
 * calls abort() when the install returns false.  F2 makes the RAMBase==0 case
 * skip the seam; if the skip ever returned false, every VM-on boot would abort
 * at publish.  These checks execute every outcome of the pure rule offline:
 *   - RAMBase == 0, authenticated      -> skip, and install returns TRUE
 *   - RAMBase != 0, authenticated      -> seam written, install returns TRUE
 *   - not authenticated / not NewWorld -> REFUSED, install returns FALSE
 *   - force switch at RAMBase == 0     -> seam written (the pre-#1947 control)
 *
 * WHAT IT DOES NOT ESTABLISH.  That the glue computes `authenticated` from the
 * right guest bytes, or that the guest behaves the same with the seam skipped.
 * tools/test_nw_vm_range_adapter.py pins that the glue routes its returns and
 * its guest-code write through these helpers; the #1947 matched VM-on pair
 * measures the guest. */
#include "nw_vm_provider_page_policy.h"

#include <cstdio>

static int failures = 0;
static int passes = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } else ++passes; } while (0)

int main()
{
	/* The shipped NewWorld geometry: RAM at physical zero. */
	{
		const NsProviderPageVerdict v = ns_nw_vm_provider_page_verdict(true, true, 0u, false);
		CHECK(v == NS_PROVIDER_PAGE_SKIP_PHYS_ZERO);
		CHECK(ns_nw_vm_provider_page_install_ok(v));      /* publish must not abort */
		CHECK(!ns_nw_vm_provider_page_writes_seam(v));    /* guest code untouched */
	}
	/* A relocated base still gets the rebase seam. */
	static const uint32_t relocated[] = { 0x10000000u, 0x00001000u, 0x02000000u, 0xfffff000u };
	for (unsigned i = 0; i < sizeof(relocated) / sizeof(relocated[0]); ++i) {
		const NsProviderPageVerdict v =
			ns_nw_vm_provider_page_verdict(true, true, relocated[i], false);
		CHECK(v == NS_PROVIDER_PAGE_INSTALL_SEAM);
		CHECK(ns_nw_vm_provider_page_install_ok(v));
		CHECK(ns_nw_vm_provider_page_writes_seam(v));
		/* force_seam is irrelevant when a seam is needed anyway. */
		CHECK(ns_nw_vm_provider_page_verdict(true, true, relocated[i], true) ==
		      NS_PROVIDER_PAGE_INSTALL_SEAM);
	}
	/* The within-binary control arm: pre-#1947 behaviour at RAMBase 0. */
	{
		const NsProviderPageVerdict v = ns_nw_vm_provider_page_verdict(true, true, 0u, true);
		CHECK(v == NS_PROVIDER_PAGE_INSTALL_SEAM);
		CHECK(ns_nw_vm_provider_page_install_ok(v));
		CHECK(ns_nw_vm_provider_page_writes_seam(v));
	}
	/* Fail-closed is unchanged: the skip never rescues a failed authentication,
	 * in either geometry, with or without the control switch. */
	static const uint32_t bases[] = { 0u, 0x10000000u };
	for (unsigned i = 0; i < 2; ++i) {
		for (int force = 0; force < 2; ++force) {
			const NsProviderPageVerdict unauth =
				ns_nw_vm_provider_page_verdict(true, false, bases[i], force != 0);
			CHECK(unauth == NS_PROVIDER_PAGE_REFUSED);
			CHECK(!ns_nw_vm_provider_page_install_ok(unauth));
			CHECK(!ns_nw_vm_provider_page_writes_seam(unauth));
			const NsProviderPageVerdict oldworld =
				ns_nw_vm_provider_page_verdict(false, true, bases[i], force != 0);
			CHECK(oldworld == NS_PROVIDER_PAGE_REFUSED);
			CHECK(!ns_nw_vm_provider_page_install_ok(oldworld));
			CHECK(!ns_nw_vm_provider_page_writes_seam(oldworld));
		}
	}

	if (failures) {
		fprintf(stderr, "test_nw_vm_provider_page_policy: %d FAILED, %d passed\n", failures, passes);
		return 1;
	}
	printf("test_nw_vm_provider_page_policy: %d checks passed\n", passes);
	return 0;
}
