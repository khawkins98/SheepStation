#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;

#include "cpu/ppc/ppc-operations.hpp"

int main()
{
	constexpr int64_t lo = std::numeric_limits<int64_t>::min();
	constexpr int64_t hi = std::numeric_limits<int64_t>::max();
	const struct {
		uint32_t bits;
		uint32_t scale;
		int64_t expected;
	} cases[] = {
		{0x5e7fffff, 1, INT64_C(9223371487098961920)}, // Just below +2^63.
		{0x5e800000, 1, hi},                        // +2^63 is outside int64_t.
		{0xde800000, 1, lo},                        // Exactly -2^63.
		{0xde800001, 1, lo},                        // Below -2^63.
		{0x7f7fffff, 31, hi},                       // Finite source, scaled past binary32.
		{0xff7fffff, 31, lo},
		{0x3fc00000, 0, 1},
		{0xbfc00000, 0, -1},
		{0xbf000000, 0, 0},                         // Truncate before guest saturation.
		{0xbf800000, 0, -1},
		{0x7f800000, 31, hi},
		{0xff800000, 31, lo},
		{0x7fc00001, 31, 0},
		{0xff800001, 31, 0},
	};
	bool passed = true;
	for (const auto &test : cases) {
		float input;
		std::memcpy(&input, &test.bits, sizeof(input));
		const int64_t actual = op_cvt_fp2si::apply(test.scale, input);
		if (actual == test.expected)
			continue;
		std::fprintf(stderr, "fixed cast input=%08x scale=%u expected=%lld actual=%lld\n",
		             unsigned(test.bits), unsigned(test.scale), static_cast<long long>(test.expected),
		             static_cast<long long>(actual));
		passed = false;
	}
	if (passed)
		std::puts("vector-fixed-cast: PASS (int64 limits, truncation, infinities and NaNs)");
	return passed ? 0 : 1;
}
