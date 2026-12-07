/* Unit tests for Coherent VM-on (#2871) live-KDP InfoRecord alias. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "ns_kdp_inforec_alias.h"

static void test_legacy_rebase_preserved(void)
{
	const uint32_t live_kdp = 0x0fdfe000u;
	const uint32_t forge_kdp = 0x68ffe000u;
	/* Legacy Routed/VM-off behavior must remain byte-for-byte identical. */
	assert(ns_kdp_inforec_rebase_ptr(0xfc0u, 0x68ffefc0u, live_kdp, forge_kdp, false) == 0x0fdfefc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xfc8u, 0x68ffdb30u, live_kdp, forge_kdp, false) == 0x0fdfdb30u);
	assert(ns_kdp_inforec_rebase_ptr(0xfd8u, 0x68ffef20u, live_kdp, forge_kdp, false) == 0x0fdfef20u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe0u, 0x68ffedc0u, live_kdp, forge_kdp, false) == 0x0fdfedc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe8u, 0x68ffda30u, live_kdp, forge_kdp, false) == 0x0fdfda30u);
	assert(ns_kdp_inforec_rebase_ptr(0xff0u, 0x5fffedc0u, live_kdp, forge_kdp, false) == 0x5fffedc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xff8u, 0x68ffef20u, live_kdp, forge_kdp, false) == 0x0fdfef20u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe4u, 0x02280160u, live_kdp, forge_kdp, false) == 0x02280160u);
}

static void test_coherent_vmon_rebase_avoids_vm_space(void)
{
	const uint32_t live_kdp = 0x0fdfe000u;
	const uint32_t forge_kdp = 0x68ffe000u;
	/* All 16 v02.28 live_kdp+0xfc0..0xffc words under Coherent VM-on: */
	/* +0xfc0 NKConfigurationInfo self-pointer stays on forge_kdp+0xfc0 so walkers
	 * stay on the coherent forge table (including +0xfd0 Hnfo). */
	assert(ns_kdp_inforec_rebase_ptr(0xfc0u, 0x68ffefc0u, live_kdp, forge_kdp, true) == 0x68ffefc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xfc4u, 0x00000000u, live_kdp, forge_kdp, true) == 0x00000000u);
	/* +0xfc8 NKDiagInfo & +0xfe8 NKProcessorState (0x68ffdxxx -> 0x68ff2xxx). */
	assert(ns_kdp_inforec_rebase_ptr(0xfc8u, 0x68ffdb30u, live_kdp, forge_kdp, true) == 0x68ff2b30u);
	assert(ns_kdp_inforec_rebase_ptr(0xfccu, 0x01000080u, live_kdp, forge_kdp, true) == 0x01000080u);
	/* +0xfd4 NKHWInfo ver/len copied as-is. */
	assert(ns_kdp_inforec_rebase_ptr(0xfd4u, 0x010800c0u, live_kdp, forge_kdp, true) == 0x010800c0u);
	/* +0xfd8 NKProcessorInfo, +0xfe0 NKNanoKernelInfo, +0xff8 alias (0x68ffexxx -> 0x68ff3xxx). */
	assert(ns_kdp_inforec_rebase_ptr(0xfd8u, 0x68ffef20u, live_kdp, forge_kdp, true) == 0x68ff3f20u);
	assert(ns_kdp_inforec_rebase_ptr(0xfdcu, 0x011200a0u, live_kdp, forge_kdp, true) == 0x011200a0u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe0u, 0x68ffedc0u, live_kdp, forge_kdp, true) == 0x68ff3dc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe4u, 0x02280160u, live_kdp, forge_kdp, true) == 0x02280160u);
	assert(ns_kdp_inforec_rebase_ptr(0xfe8u, 0x68ffda30u, live_kdp, forge_kdp, true) == 0x68ff2a30u);
	assert(ns_kdp_inforec_rebase_ptr(0xfecu, 0x01000100u, live_kdp, forge_kdp, true) == 0x01000100u);
	/* +0xff0 NKSystemInfo stays on HTAB-mapped 0x5fffedc0. */
	assert(ns_kdp_inforec_rebase_ptr(0xff0u, 0x5fffedc0u, live_kdp, forge_kdp, true) == 0x5fffedc0u);
	assert(ns_kdp_inforec_rebase_ptr(0xff4u, 0x01070140u, live_kdp, forge_kdp, true) == 0x01070140u);
	assert(ns_kdp_inforec_rebase_ptr(0xff8u, 0x68ffef20u, live_kdp, forge_kdp, true) == 0x68ff3f20u);
	assert(ns_kdp_inforec_rebase_ptr(0xffcu, 0x011200a0u, live_kdp, forge_kdp, true) == 0x011200a0u);
	/* Other 0x68ffxxxx sub-regions (forge Hnfo, EDP) stay untouched. */
	assert(ns_kdp_inforec_rebase_ptr(0xfd0u, 0x68ff4f00u, live_kdp, forge_kdp, true) == 0x68ff4f00u);
	assert(ns_kdp_inforec_rebase_ptr(0xfd8u, 0x68fff070u, live_kdp, forge_kdp, true) == 0x68fff070u);
}

static void test_alias_mapping_bounds(void)
{
	const uint32_t live_kdp = 0x0fdfe000u;
	uint32_t pa = 0;

	/* Inactive / underflow live_kdp rejected. */
	assert(!ns_kdp_inforec_alias_map(0u, 0x68ff3f20u, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(0x00000000u, 0x68ff2000u, 4u, &pa));

	/* Key live InfoRecord offsets map cleanly to [live_kdp-0x1000, live_kdp+0x1000). */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff2000u, 4u, &pa) && pa == 0x0fdfd000u);
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff2a30u, 4u, &pa) && pa == 0x0fdfda30u); /* NKProcessorState */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff2b30u, 4u, &pa) && pa == 0x0fdfdb30u); /* NKDiagInfo */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3dc0u, 4u, &pa) && pa == 0x0fdfedc0u); /* NKNanoKernelInfo */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3eccu, 4u, &pa) && pa == 0x0fdfeeccu); /* NKNanoKernelInfo+0x10c */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3f20u, 4u, &pa) && pa == 0x0fdfef20u); /* NKProcessorInfo */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3f2cu, 4u, &pa) && pa == 0x0fdfef2cu); /* TimebaseFrequency */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3fa0u, 4u, &pa) && pa == 0x0fdfefa0u); /* CurrentDriftPPB */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3ffcu, 4u, &pa) && pa == 0x0fdfeffcu);
	/* Bare pointer (width==0) maps start byte. */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3f20u, 0u, &pa) && pa == 0x0fdfef20u);
	/* Internal cross-page straddle inside contiguous 8 KiB physical block succeeds. */
	assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff2ffeu, 4u, &pa) && pa == 0x0fdfdffeu);

	/* Outside window and outer-boundary straddles rejected. */
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68ff1ffcu, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68ff1ffeu, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68ff3ffeu, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68ff4000u, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68ffe000u, 4u, &pa));
	assert(!ns_kdp_inforec_alias_map(live_kdp, 0x68fff000u, 4u, &pa));
}

static void test_ram_matrix_alias_geometry(void)
{
	/* Verify live_kdp alias geometry across 128 MiB, 256 MiB, and 512 MiB
	 * (derived from NewWorldV0228QualifiedKernelLayoutFor):
	 *   128 MiB (0x08000000): HTAB=0x07f00000 (1 MiB), live_kdp=0x07efe000
	 *   256 MiB (0x10000000): HTAB=0x0fe00000 (2 MiB), live_kdp=0x0fdfe000
	 *   512 MiB (0x20000000): HTAB=0x1fc00000 (4 MiB), live_kdp=0x1fbfe000
	 * The alias window [0x68ff2000, 0x68ff4000) is above the 1 GiB VM logical
	 * space [0, 0x40000000) and disjoint from all three RAM capacities. */
	const struct {
		uint32_t ram_size;
		uint32_t live_kdp;
	} cases[] = {
		{ 0x08000000u, 0x07efe000u },
		{ 0x10000000u, 0x0fdfe000u },
		{ 0x20000000u, 0x1fbfe000u },
	};
	const uint32_t forge_kdp = 0x68ffe000u;
	assert(NS_KDP_INFOREC_ALIAS_BASE >= 0x40000000u);
	assert(NS_KDP_INFOREC_ALIAS_BASE + NS_KDP_INFOREC_ALIAS_SIZE <= 0x68ff4000u);

	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		const uint32_t ram_size = cases[i].ram_size;
		const uint32_t live_kdp = cases[i].live_kdp;
		assert(live_kdp >= 0x1000u);
		assert((uint64_t)live_kdp + 0x1000u <= (uint64_t)ram_size);

		/* Rebase pointers stay inside [0x68ff2000, 0x68ff4000) regardless of RAM size. */
		const uint32_t diag_ea = ns_kdp_inforec_rebase_ptr(0xfc8u, 0x68ffdb30u, live_kdp, forge_kdp, true);
		const uint32_t pstate_ea = ns_kdp_inforec_rebase_ptr(0xfe8u, 0x68ffda30u, live_kdp, forge_kdp, true);
		const uint32_t pinfo_ea = ns_kdp_inforec_rebase_ptr(0xfd8u, 0x68ffef20u, live_kdp, forge_kdp, true);
		const uint32_t nkinfo_ea = ns_kdp_inforec_rebase_ptr(0xfe0u, 0x68ffedc0u, live_kdp, forge_kdp, true);
		assert(diag_ea == 0x68ff2b30u);
		assert(pstate_ea == 0x68ff2a30u);
		assert(pinfo_ea == 0x68ff3f20u);
		assert(nkinfo_ea == 0x68ff3dc0u);

		/* Alias maps each rebased EA to the exact physical record in [live_kdp-0x1000, live_kdp+0x1000). */
		uint32_t pa = 0;
		assert(ns_kdp_inforec_alias_map(live_kdp, diag_ea, 4u, &pa) && pa == live_kdp - 0x1000u + 0xb30u);
		assert(ns_kdp_inforec_alias_map(live_kdp, pstate_ea, 4u, &pa) && pa == live_kdp - 0x1000u + 0xa30u);
		assert(ns_kdp_inforec_alias_map(live_kdp, pinfo_ea, 4u, &pa) && pa == live_kdp + 0xf20u);
		assert(ns_kdp_inforec_alias_map(live_kdp, nkinfo_ea, 4u, &pa) && pa == live_kdp + 0xdc0u);
		/* All mapped PAs lie strictly within [0, ram_size). */
		assert(pa + 4u <= ram_size);
		assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff2000u, 4u, &pa) && pa == live_kdp - 0x1000u);
		assert(ns_kdp_inforec_alias_map(live_kdp, 0x68ff3ffcu, 4u, &pa) && pa == live_kdp + 0xffcu && pa + 4u <= ram_size);
	}
}

int main(void)
{
	test_legacy_rebase_preserved();
	test_coherent_vmon_rebase_avoids_vm_space();
	test_alias_mapping_bounds();
	test_ram_matrix_alias_geometry();
	puts("test_kdp_inforec_alias: PASS");
	return 0;
}
