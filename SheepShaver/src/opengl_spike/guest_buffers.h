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
