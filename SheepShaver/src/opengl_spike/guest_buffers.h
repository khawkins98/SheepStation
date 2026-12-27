#ifndef SHEEPSTATION_OPENGL_GUEST_BUFFERS_H
#define SHEEPSTATION_OPENGL_GUEST_BUFFERS_H

#include "guest_xlate.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace opengl_spike {

// A renderer receives host-owned copies of client data. Resolve each guest
// page under the trapping PPC MSR because a single client array can span
// discontiguous physical frames with Virtual Memory enabled.
inline bool ReadRam(uint32_t msr, uint32_t ea, void *output, uint32_t size)
{
	if (!ea || uint64_t(ea) + size > (uint64_t(1) << 32))
		return false;
	auto *destination = static_cast<uint8_t *>(output);
	while (size) {
		const uint32_t chunk = std::min(size, 4096u - (ea & 4095u));
		uint8_t *host = nullptr;
		if (guest_xlate_data(ea, chunk, false, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK)
			return false;
		memcpy(destination, host, chunk);
		ea += chunk;
		destination += chunk;
		size -= chunk;
	}
	return true;
}

// Per-draw guest-page read cache for glDrawElements / glDrawArrays.
// Deliberate bound: construct strictly on the stack for one draw call inside a
// single PPC trap; never store on Context/Process or retain across draws/traps,
// and never cache refused translations. Splits every access at 4 KiB boundaries
// in ascending EA order and validates the full 4 KiB page via guest_xlate_data,
// so discontiguous VM frames and refused pages match ReadRam semantics.
struct ReadPageCache {
	static constexpr uint32_t kSets = 32;
	static constexpr uint32_t kSetMask = kSets - 1;

	struct Entry {
		uint32_t page;
		const uint8_t *host;
	};

	uint64_t valid_mask = 0;
	uint32_t replace_way = 0;
	Entry entries[kSets * 2];

	const uint8_t *TranslatePage(uint32_t msr, uint32_t page)
	{
		const uint32_t set = (page >> 12) & kSetMask;
		const uint32_t base = set * 2u;
		const uint64_t bit0 = uint64_t(1) << base;
		if ((valid_mask & bit0) && entries[base].page == page)
			return entries[base].host;
		const uint64_t bit1 = bit0 << 1;
		if ((valid_mask & bit1) && entries[base + 1].page == page)
			return entries[base + 1].host;
		uint8_t *host = nullptr;
		if (guest_xlate_data(page, 4096u, false, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK)
			return nullptr;
		uint32_t way;
		if (!(valid_mask & bit0)) {
			way = 0;
		} else if (!(valid_mask & bit1)) {
			way = 1;
		} else {
			way = (replace_way >> set) & 1u;
			replace_way ^= uint32_t(1) << set;
		}
		entries[base + way] = {page, host};
		valid_mask |= uint64_t(1) << (base + way);
		return host;
	}

	bool ReadRam(uint32_t msr, uint32_t ea, void *output, uint32_t size)
	{
		if (!ea || uint64_t(ea) + size > (uint64_t(1) << 32))
			return false;
		auto *destination = static_cast<uint8_t *>(output);
		while (size) {
			const uint32_t offset = ea & 4095u;
			const uint32_t chunk = std::min(size, 4096u - offset);
			const uint8_t *page_host = TranslatePage(msr, ea & ~4095u);
			if (!page_host)
				return false;
			memcpy(destination, page_host + offset, chunk);
			ea += chunk;
			destination += chunk;
			size -= chunk;
		}
		return true;
	}

	// Returns a direct pointer into the translated page when the span stays
	// within one 4 KiB page; otherwise copies across discontiguous pages into
	// caller-supplied scratch and returns scratch.
	const uint8_t *ReadInlineOrCopy(uint32_t msr, uint32_t ea, uint32_t size, void *scratch)
	{
		if (!ea || uint64_t(ea) + size > (uint64_t(1) << 32))
			return nullptr;
		const uint32_t offset = ea & 4095u;
		if (offset + size <= 4096u) {
			const uint8_t *page_host = TranslatePage(msr, ea & ~4095u);
			return page_host ? page_host + offset : nullptr;
		}
		return ReadRam(msr, ea, scratch, size) ? static_cast<const uint8_t *>(scratch) : nullptr;
	}
};

inline bool ReadWord(uint32_t msr, uint32_t ea, uint32_t &value)
{
	uint8_t bytes[4];
	if ((ea & 3) || !ReadRam(msr, ea, bytes, sizeof(bytes)))
		return false;
	value = (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
	        (uint32_t(bytes[2]) << 8) | bytes[3];
	return true;
}

// Guest output buffers must exclude LowMem and the XLM bridge globals.
constexpr uint32_t kWriteFloor = 0x3000;

inline bool WriteRam(uint32_t msr, uint32_t ea, const uint8_t *input, uint32_t size)
{
	if (ea < kWriteFloor || uint64_t(ea) + size > (uint64_t(1) << 32))
		return false;
	struct Chunk { uint8_t *host; uint32_t size; };
	std::vector<Chunk> chunks;
	while (size) {
		const uint32_t chunk = std::min(size, 4096u - (ea & 4095u));
		uint8_t *host = nullptr;
		if (guest_xlate_data(ea, chunk, true, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK)
			return false;
		chunks.push_back({host, chunk});
		ea += chunk;
		size -= chunk;
	}
	// Resolve the full output before writing so a refused page leaves no partial result.
	for (const Chunk &chunk : chunks) {
		memcpy(chunk.host, input, chunk.size);
		input += chunk.size;
	}
	return true;
}

}

#endif
