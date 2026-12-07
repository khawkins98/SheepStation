#ifndef PPC_FP_ADJUSTED_DIVISION_HPP
#define PPC_FP_ADJUSTED_DIVISION_HPP

#include <stdint.h>

namespace ppc_adjusted_division {

struct Result {
	uint64_t bits;
	bool inexact;
	bool incremented;
};

static constexpr uint64_t sign_bit = uint64_t(1) << 63;
static constexpr uint64_t fraction_mask = (uint64_t(1) << 52) - 1;

struct Operand {
	uint64_t significand;
	int exponent;
};

// The caller has checked for a finite nonzero binary64 operand.
inline Operand normalized(uint64_t bits)
{
	const int encoded_exponent = (bits >> 52) & 0x7ff;
	const uint64_t significand = (bits & fraction_mask) |
		(encoded_exponent ? uint64_t(1) << 52 : 0);
	const int shift = __builtin_clzll(significand) - 11;
	return {significand << shift, (encoded_exponent ? encoded_exponent : 1) - 1075 - shift};
}

// PEM Tables 3-14/3-16 adjust the quotient exponent before rounding.
// Preserve the exact remainder so a host division and second rounding
// cannot obscure whether the target significand increased.
inline bool round(uint64_t dividend, uint64_t divisor, unsigned precision,
		  int adjustment, unsigned rn, Result &result)
{
	const uint64_t infinity = uint64_t(0x7ff) << 52;
	const uint64_t a = dividend & ~sign_bit;
	const uint64_t b = divisor & ~sign_bit;
	if (!a || !b || a >= infinity || b >= infinity)
		return false;

	const Operand numerator = normalized(a);
	const Operand denominator = normalized(b);
	int exponent = numerator.exponent - denominator.exponent + adjustment;
	uint64_t remainder = numerator.significand;
	const uint64_t divisor_significand = denominator.significand;
	if (remainder < divisor_significand) {
		remainder <<= 1;
		--exponent;
	}

	remainder -= divisor_significand;
	uint64_t significand = 1;
	// The remainder is smaller than a 53-bit divisor at each step.
	// Doubling it and setting the next quotient bit fits in uint64_t.
	for (unsigned bit = 1; bit < precision; ++bit) {
		remainder <<= 1;
		significand <<= 1;
		if (remainder >= divisor_significand) {
			remainder -= divisor_significand;
			significand |= 1;
		}
	}

	const bool negative = (dividend ^ divisor) & sign_bit;
	const bool inexact = remainder != 0;
	bool incremented = false;
	if (rn == 0) {
		const uint64_t twice = remainder << 1;
		incremented = twice > divisor_significand ||
			(twice == divisor_significand && (significand & 1));
	} else if (inexact) {
		incremented = (rn == 2 && !negative) || (rn == 3 && negative);
	}
	significand += incremented;
	if (significand == (uint64_t(1) << precision)) {
		significand >>= 1;
		++exponent;
	}
	// Adjusted results use a binary64 FPR even for a 24-bit significand.
	if (exponent < -1022 || exponent > 1023)
		return false;
	const uint64_t widened = significand << (53 - precision);
	result = {(negative ? sign_bit : 0) | (uint64_t(exponent + 1023) << 52) |
		(widened & fraction_mask), inexact, incremented};
	return true;
}

} // namespace ppc_adjusted_division

#endif
