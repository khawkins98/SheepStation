#include <cfenv>
#include <cmath>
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

#include "../src/kpx_cpu/src/cpu/ppc/ppc-operations.hpp"

static uint32_t bits(float value)
{
	uint32_t word;
	std::memcpy(&word, &value, sizeof(word));
	return word;
}

static float binary32(uint32_t word)
{
	float value;
	std::memcpy(&value, &word, sizeof(value));
	return value;
}

int main()
{
	const int original_round = std::fegetround();
	const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
	const float input[] = {2.5f, -2.5f, 3.5f, -3.5f, 0.5f, -0.5f};
	const uint32_t expected[] = {
		0x40000000, 0xc0000000, 0x40800000, 0xc0800000,
		0x00000000, 0x80000000
	};

	const uint32_t nan_input[] = {0x7f800001, 0xffa54321, 0x7fc00009, 0xffc00001};
	const uint32_t nan_result[] = {0x7fc00001, 0xffe54321, 0x7fc00009, 0xffc00001};

	for (size_t mode = 0; mode < sizeof(modes) / sizeof(modes[0]); ++mode) {
		if (std::fesetround(modes[mode]) != 0)
			return 2;
		for (size_t lane = 0; lane < sizeof(input) / sizeof(input[0]); ++lane) {
			if (bits(op_frsin::apply(input[lane])) != expected[lane]) {
				std::fprintf(stderr, "vrfin fenv mode=%d lane=%zu failed\n",
				             modes[mode], lane);
				std::fesetround(original_round);
				return 1;
			}
		}
		for (size_t lane = 0; lane < sizeof(nan_input) / sizeof(nan_input[0]); ++lane) {
			const uint32_t actual = bits(op_frsin::apply(binary32(nan_input[lane])));
			if (actual != nan_result[lane]) {
				std::fprintf(stderr, "vrfin NaN input=%08x expected=%08x actual=%08x\n",
				             unsigned(nan_input[lane]), unsigned(nan_result[lane]), unsigned(actual));
				std::fesetround(original_round);
				return 1;
			}
		}
	}

	if (std::fesetround(original_round) != 0)
		return 2;
	std::puts("vrfin-rounding: PASS (4 host modes, ties and NaN payloads)");
	return 0;
}
