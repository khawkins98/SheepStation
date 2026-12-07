/*
 *  rsrc_thng_patch.h - #1897: the 'thng' audio-sifter patch, on host bytes only.
 *
 *  WHY (technical): CheckLoad used to rebuild a guest address from the resolved host
 *  pointer (Host2MacAddr(p)) and read the 'thng' through ReadMacInt32. That inverse is
 *  valid only for pointers into the flat RAM mapping. A resource whose logical address
 *  falls in the NanoKernel window is resolved (#1691/#1695) into the #1882 split's
 *  separate "blue" backing, and Host2MacAddr of that pointer is garbage. MEASURED
 *  2026-10-03 (ROM 9.2.2 x VM switched off, extensions load): a 'thng' at logical
 *  0x00fbe5c0; the host died with SIGSEGV in ReadMacInt32 on EA = blue_backing + 0xbf5c0,
 *  4/4 runs.
 *  WHY (plain): read and patch the resource through the pointer we were handed, bounded
 *  by its size, so where the bytes physically live no longer matters.
 *
 *  Pure: no guest memory access, no globals. The caller passes the sifters on to
 *  AddSifter. DOES NOT validate the component beyond its type/subtype words.
 */
#ifndef RSRC_THNG_PATCH_H
#define RSRC_THNG_PATCH_H

#include <stdint.h>

namespace rsrc_thng {

/* ComponentResource offsets (audio_defs.h: componentResType .. componentPFResID). */
enum : uint32_t {
	kResType = 20, kResID = 24, kPFCount = 54, kPFResType = 62, kPFResID = 66,
	kMinSize = kPFResID + 2,
};

struct Sifter { uint32_t type; int16_t id; };

struct Result {
	bool patched;          /* 'sdev'/'sing' rewritten to 'sdev'/'awgc' */
	unsigned sifters;      /* 0, 1 or 2 valid entries in sifter[] */
	Sifter sifter[2];
};

static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline int16_t be16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] << 8 | p[1]); }

/* Patch an 'sdev'/'sing' sound component to SheepShaver's 'awgc' and report the sifters
 * it names. A resource shorter than kMinSize is left untouched (no overrun). */
static inline Result patch(uint8_t *thing, uint32_t size)
{
	Result r = {false, 0, {{0, 0}, {0, 0}}};
	if (thing == nullptr || size < kMinSize)
		return r;
	if (be32(thing) != 0x73646576u /* 'sdev' */ || be32(thing + 4) != 0x73696e67u /* 'sing' */)
		return r;
	thing[4] = 'a'; thing[5] = 'w'; thing[6] = 'g'; thing[7] = 'c';
	r.patched = true;
	r.sifter[r.sifters++] = Sifter{be32(thing + kResType), be16(thing + kResID)};
	if (be32(thing + kPFCount))
		r.sifter[r.sifters++] = Sifter{be32(thing + kPFResType), be16(thing + kPFResID)};
	return r;
}

}  // namespace rsrc_thng

#endif  // RSRC_THNG_PATCH_H
