#include <cstdint>
#include <cstdio>
#include <cstring>

typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;

#include "cpu/ppc/ppc-operations.hpp"

static float binary32(uint32_t word)
{
	float result;
	std::memcpy(&result, &word, sizeof(result));
	return result;
}

// Exercise optimized arithmetic with runtime arguments. Constant folding
// can produce the correct zero even when the emitted fused instruction does not.
extern "C" __attribute__((noinline)) float runtime_vnmsubfp(float a, float b, float c)
{
	return op_vnmsubfp::apply(a, b, c);
}

int main()
{
	constexpr uint32_t one = 0x3f800000;
	constexpr uint32_t negzero = 0x80000000;
	constexpr uint32_t inf = 0x7f800000;
	const struct {
		uint32_t a, b, c, want;
	} tests[] = {
		{one, one, one, negzero}, // Exact cancellation of nonzero terms.
		{negzero, 0, one, 0},    // Inner -0 changes to +0.
		{0, 0, one, negzero},
		{negzero, 0, 0xbf800000, negzero},
		{0x3f800001, one, 0x3f7ffffe, 0x28800000}, // Product rounding would lose 2^-46.
		{0x7f7fffff, 0x7f7fffff, 0x40000000, 0xff7fffff}, // Avoid product overflow.
		{1, 0, 0x3e800000, negzero},
		{0x80000001, 0, 0x3e800000, 0},
		{0, one, inf, 0x7fc00000},
		{inf, inf, one, 0x7fc00000},
	};
	bool passed = true;
	for (const auto &test : tests) {
		const float result = runtime_vnmsubfp(binary32(test.a), binary32(test.b), binary32(test.c));
		uint32_t actual;
		std::memcpy(&actual, &result, sizeof(actual));
		if (actual == test.want)
			continue;
		std::fprintf(stderr, "vnmsubfp A=%08x B=%08x C=%08x expected=%08x actual=%08x\n",
		             unsigned(test.a), unsigned(test.b), unsigned(test.c),
		             unsigned(test.want), unsigned(actual));
		passed = false;
	}
	if (passed)
		std::puts("vnmsubfp-fused: PASS (zero signs, single rounding and invalid operations)");
	return passed ? 0 : 1;
}
