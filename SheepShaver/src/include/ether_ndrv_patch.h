/*
 *  ether_ndrv_patch.h - Pure PEF byte-patcher for SheepShaver's bundled
 *  EthernetDriverFull.i NDRV (#2853 / #3739).
 *
 *  Shared between OpenFirmware CI (openfirmware_ci.cpp) and New Classic's
 *  packed device tree (pk_device_tree.cpp) without coupling the two trees.
 *  Header-only with zero emulator or mmap dependencies.
 */

#ifndef ETHER_NDRV_PATCH_H
#define ETHER_NDRV_PATCH_H

#include <cstddef>
#include <cstdint>
#include <cstring>

enum { ETHER_NDRV_FULL_PEF_SIZE = 11780u };

/*
 * Patch host-call NativeOpcode selectors and optional guest-imports TOC
 * capture into an in-memory copy of EthernetDriverFull.i. Returns false if
 * `pef` is null or `pef_size != ETHER_NDRV_FULL_PEF_SIZE`.
 */
static inline bool ether_ndrv_patch_pef(uint8_t *pef, size_t pef_size, bool guest_imports)
{
	if (!pef || pef_size != ETHER_NDRV_FULL_PEF_SIZE)
		return false;

	/* Six host wrappers plus trace-only returns after the original discovery
	 * functions have computed r3. FN=1 returns to the guest caller via LR. */
	static const struct { unsigned offset, selector; } entries[] = {
		{0x240, 9}, {0x290, 10}, {0x2e0, 4}, {0x330, 5},
		{0x380, 6}, {0x3d0, 7}, {0x224, 45}, {0x234, 45}
	};
	for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
		const uint32_t word = 0x18001002u | (entries[i].selector << 6);
		pef[entries[i].offset + 0] = (uint8_t)(word >> 24);
		pef[entries[i].offset + 1] = (uint8_t)(word >> 16);
		pef[entries[i].offset + 2] = (uint8_t)(word >> 8);
		pef[entries[i].offset + 3] = (uint8_t)word;
	}

	/* Full-driver lookup results live in the relocated TOC. Carry only the
	 * vectors used by the full driver's host receive path. r31 contains the
	 * guest init result at its call to NativeInitStreamModule (PEF +0x71c). */
	if (guest_imports) {
		/* Replace the final blr after guest InitStreamModule combined both results. */
		static const uint8_t init_return[] = {0x18, 0x00, 0x1b, 0x82};
		std::memcpy(pef + 0x740, init_return, sizeof(init_return));
		static const uint32_t words[] = {
			0x808200c8u, /* lwz r4,OTEnterInterrupt(r2) */
			0x80a200c4u, /* lwz r5,OTLeaveInterrupt(r2) */
			0x7fe6fb78u, /* mr r6,r31 */
			0x18001242u  /* NativeOpcode(NATIVE_ETHER_INIT), FN=1 */
		};
		for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
			for (unsigned j = 0; j < 4; ++j)
				pef[0x240 + 4 * i + j] = (uint8_t)(words[i] >> (24 - 8 * j));
		}
	}
	return true;
}

#endif /* ETHER_NDRV_PATCH_H */
