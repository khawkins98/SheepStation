#include <cstdint>
#include <cstdio>

typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;

#include "cpu/ppc/ppc-operations.hpp"

template <class Lane>
static bool check_rotate(Lane input, Lane count)
{
	const unsigned width = 8 * sizeof(Lane);
	const unsigned amount = count % width;
	uint32_t expected = 0;
	// Use bit positions rather than the production two-shift expression.
	for (unsigned bit = 0; bit < width; ++bit) {
		if ((input >> bit) & 1u)
			expected |= uint32_t(1) << ((bit + amount) % width);
	}
	const auto actual = op_vrl<Lane>::apply(input, count);
	if (actual == expected)
		return true;
	std::fprintf(stderr, "rotate width=%u input=%08x count=%08x expected=%08x actual=%08x\n",
	             width, unsigned(input), unsigned(count), expected, unsigned(actual));
	return false;
}

template <class Lane>
static bool check_width()
{
	const unsigned width = 8 * sizeof(Lane);
	const Lane inputs[] = {Lane(0), Lane(1), Lane(-1), Lane(0x81234567),
	                       Lane(0x5ac37e91), Lane(uint32_t(1) << (width - 1))};
	for (auto input : inputs) {
		for (unsigned count = 0; count < width; ++count) {
			if (!check_rotate(input, Lane(count)) ||
			    !check_rotate(input, Lane(count + width)) ||
			    !check_rotate(input, Lane(count | (uint32_t(1) << (width - 1)))))
				return false;
		}
	}
	return true;
}

int main()
{
	if (!check_width<uint8>() || !check_width<uint16>() || !check_width<uint32>())
		return 1;
	std::puts("vector-rotate-shift: PASS (8/16/32-bit lanes, every count, ignored high bits)");
	return 0;
}
