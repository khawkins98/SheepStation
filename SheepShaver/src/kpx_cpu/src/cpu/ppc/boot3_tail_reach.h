#ifndef NS_BOOT3_TAIL_REACH_H
#define NS_BOOT3_TAIL_REACH_H

#include <stddef.h>
#include <stdint.h>

/* Portable content identity for MakeBootDriveWDRefNum's straight-line tail.
 * Dynamic System-heap addresses are not identities, so the observer admits a
 * reach only after these fetched 68k words agree at one candidate base. */
static const uint16_t kNsBoot3TailWords[] = {
	0x42a8u, 0x0012u, 0xa014u, 0x31e8u, 0x0016u, 0x0210u,
};

enum NsBoot3TailStage {
	kNsBoot3TailNone = 0,
	kNsBoot3TailClear = 1,
	kNsBoot3TailGetVol = 2,
	kNsBoot3TailPreStore = 3,
	kNsBoot3TailPostStore = 4,
};

static inline NsBoot3TailStage NsBoot3TailStageAtOffset(uint32_t offset)
{
	switch (offset) {
	case 0u: return kNsBoot3TailClear;
	case 4u: return kNsBoot3TailGetVol;
	case 6u: return kNsBoot3TailPreStore;
	case 12u: return kNsBoot3TailPostStore;
	default: return kNsBoot3TailNone;
	}
}

static inline const char *NsBoot3TailStageName(NsBoot3TailStage stage)
{
	switch (stage) {
	case kNsBoot3TailClear: return "CLEAR";
	case kNsBoot3TailGetVol: return "GETVOL";
	case kNsBoot3TailPreStore: return "PRE-STORE";
	case kNsBoot3TailPostStore: return "POST-STORE";
	default: return "NONE";
	}
}

static inline bool NsBoot3TailSignatureMatches(const uint16_t *words, size_t count)
{
	if (count != sizeof(kNsBoot3TailWords) / sizeof(kNsBoot3TailWords[0]))
		return false;
	for (size_t i = 0; i < count; ++i)
		if (words[i] != kNsBoot3TailWords[i]) return false;
	return true;
}

#endif
