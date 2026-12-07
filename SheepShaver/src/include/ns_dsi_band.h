/*
 *  ns_dsi_band.h - pure logic for the default-off [DSI-BAND] census (#1451).
 *
 *  WHY: the census body lives in ppc-execute.cpp next to the two FaultPrepared DSI sites
 *  and reads emulator globals; its band classification and first-N-distinct tables are
 *  the parts that can be wrong silently (a key that never matches, a band boundary off by
 *  one, an overflow that drops instead of counting), so they are here and unit-tested by
 *  src/machine/test_ns_dsi_band.cpp.
 *  DOES NOT: read guest state, decide policy, or know whether the census is armed.
 */
#ifndef NS_DSI_BAND_H
#define NS_DSI_BAND_H

#include <cstdint>

enum { NS_DSI_BAND_RAM = 0, NS_DSI_BAND_SHADOW = 1, NS_DSI_BAND_OTHER = 2 };

/* RAM = [0, ram_size); SHADOW = [shadow_ea, shadow_ea + shadow_size) and only when
 * post_publish and shadow_size != 0 (SHADOW wins over RAM on overlap, as on the branch);
 * OTHER = everything else. */
static inline unsigned ns_dsi_band_classify(uint32_t dar, uint32_t ram_size, bool post_publish,
                                            uint32_t shadow_ea, uint32_t shadow_size)
{
	unsigned band = NS_DSI_BAND_OTHER;
	if (dar < ram_size) band = NS_DSI_BAND_RAM;
	if (post_publish && shadow_size && dar >= shadow_ea && dar - shadow_ea < shadow_size)
		band = NS_DSI_BAND_SHADOW;
	return band;
}

/* First-N-distinct table: an existing key is counted, a new key takes the first empty
 * slot, and once the table is full a new key is counted in *overflow (never dropped
 * silently).  NOT a top-N by frequency. */
static inline void ns_dsi_top_bump(uint32_t *keys, uint64_t *ns, unsigned cap, uint64_t *overflow, uint32_t key)
{
	for (unsigned i = 0; i < cap; ++i) {
		if (ns[i] == 0) { keys[i] = key; ns[i] = 1; return; }
		if (keys[i] == key) { ns[i]++; return; }
	}
	(*overflow)++;
}

#endif /* NS_DSI_BAND_H */
