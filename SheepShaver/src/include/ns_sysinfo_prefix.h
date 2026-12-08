#ifndef NS_SYSINFO_PREFIX_H
#define NS_SYSINFO_PREFIX_H

#include <stdint.h>
#include <string.h>

struct NsSystemInfoPrefix {
	uint32_t physical;
	uint32_t usable;
	uint32_t logical;

	bool operator==(const NsSystemInfoPrefix &other) const
	{
		return physical == other.physical && usable == other.usable &&
		       logical == other.logical;
	}
};

inline NsSystemInfoPrefix NsReadSystemInfoArenaPrefix(const volatile uint32_t *words)
{
	return {__builtin_bswap32(words[0]), __builtin_bswap32(words[1]),
	        __builtin_bswap32(words[2])};
}

inline bool NsRepairSystemInfoArenaPrefix(uint32_t *arena, const NsSystemInfoPrefix &expected)
{
	// Equality after the normal PPC writes is enough to skip the arena write.
	// A separate or stale view still gets the original 12-byte repair.
	if (NsReadSystemInfoArenaPrefix(arena) == expected)
		return false;
	// Copy the same validated snapshot as the public view. Re-reading a source
	// pointer here could cross physical/logical domains or observe newer values.
	const uint32_t captured_bytes[] = {__builtin_bswap32(expected.physical),
	        __builtin_bswap32(expected.usable), __builtin_bswap32(expected.logical)};
	memcpy(arena, captured_bytes, 3u * sizeof(uint32_t));
	return true;
}

#endif
