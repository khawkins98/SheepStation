/*
 * Locate the native AWACS Sound Component dispatcher without tying the hook to
 * one System-file byte count or code offset.
 *
 * Apple moved this function between otherwise compatible Mac OS 9 resources.
 * A two-word function prologue is not a safe locator because this resource has
 * dozens of them. The candidate below must also establish the ComponentParameters
 * ABI (r3 copied to r9, signed selector loaded from +2) and contain a conditional
 * case for PlaySourceBuffer selector 0x108 in the bounded dispatch region.
 */

#ifndef AUDIO_DISPATCH_LOCATOR_H
#define AUDIO_DISPATCH_LOCATOR_H

#include <cstddef>
#include <cstdint>

namespace newsheep {

inline uint32_t audio_dispatch_be32(const uint8_t *p)
{
	return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
	       (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline bool audio_dispatch_candidate(const uint8_t *data, size_t size, size_t offset)
{
	static const uint32_t prefix[] = {
		0x7c0802a6, // mflr r0
		0x90010008, // stw r0,8(r1)
		0,          // stwu r1,frame(r1), with the frame size allowed to vary
		0x7c691b78, // mr r9,r3: retain ComponentParameters
		0xa9090002, // lha r8,2(r9): signed ComponentParameters.what selector
		0x2c080003, // cmpwi r8,3: first dispatch-tree comparison
	};
	const size_t prefix_size = sizeof(prefix);
	if (offset > size || prefix_size > size - offset)
		return false;

	for (size_t i = 0; i < sizeof(prefix) / sizeof(prefix[0]); ++i) {
		const uint32_t word = audio_dispatch_be32(data + offset + i * 4);
		if (i == 2) {
			// Match stwu r1,imm(r1) but do not make an ordinary stack-frame-size
			// change look like an incompatible Sound Component ABI.
			if ((word & 0xffff0000u) != 0x94210000u)
				return false;
		} else if (word != prefix[i]) {
			return false;
		}
	}

	// The measured dispatchers compare selector 0x108 about 0xbc bytes from the
	// entry. Bound the search to this function's decision-tree neighborhood so a
	// later, unrelated comparison cannot make a partial prologue look admissible.
	const size_t selector_begin = offset + 0x40;
	const size_t selector_limit = offset + 0x180 < size ? offset + 0x180 : size;
	unsigned selector_cases = 0;
	for (size_t p = selector_begin; p + 8 <= selector_limit; p += 4) {
		if (audio_dispatch_be32(data + p) != 0x2c080108) // cmpwi r8,0x108
			continue;
		const uint32_t branch = audio_dispatch_be32(data + p + 4);
		if ((branch & 0xffff0003u) == 0x41820000u) // beq, displacement may move
			++selector_cases;
	}
	return selector_cases == 1;
}

inline bool find_native_audio_dispatcher(const uint8_t *data, size_t size, uint32_t *offset_out)
{
	if (!data || !offset_out)
		return false;

	bool found = false;
	uint32_t found_offset = 0;
	for (size_t offset = 0; offset + 24 <= size; offset += 4) {
		if (!audio_dispatch_candidate(data, size, offset))
			continue;
		// Ambiguity fails closed. Picking the first plausible function would turn a
		// future resource layout into an arbitrary native-code patch.
		if (found)
			return false;
		found = true;
		found_offset = uint32_t(offset);
	}
	if (!found)
		return false;
	*offset_out = found_offset;
	return true;
}

} // namespace newsheep

#endif
