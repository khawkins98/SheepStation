#ifndef PPC_FUSED_ADJUSTED_HPP
#define PPC_FUSED_ADJUSTED_HPP

#include <stdint.h>

namespace ppc_adjusted_fused {

static constexpr uint64_t sign_bit = uint64_t(1) << 63;
static constexpr uint64_t fraction_mask = (uint64_t(1) << 52) - 1;

// Two uint64_t limbs keep the 106-bit exact product portable to hosts
// whose compiler has no native 128-bit integer type.
struct Magnitude {
	uint64_t high;
	uint64_t low;

	bool zero() const { return !(high | low); }
};

inline bool less(Magnitude a, Magnitude b)
{
	return a.high < b.high || (a.high == b.high && a.low < b.low);
}

inline Magnitude add(Magnitude a, Magnitude b)
{
	const uint64_t low = a.low + b.low;
	return {a.high + b.high + (low < a.low), low};
}

inline Magnitude subtract(Magnitude a, Magnitude b)
{
	return {a.high - b.high - (a.low < b.low), a.low - b.low};
}

inline Magnitude multiply_significands(uint64_t a, uint64_t b)
{
	const uint64_t low = uint64_t(uint32_t(a)) * uint32_t(b);
	const uint64_t middle = (low >> 32) + (a >> 32) * uint32_t(b) +
		uint64_t(uint32_t(a)) * (b >> 32);
	return {(a >> 32) * (b >> 32) + (middle >> 32),
		(middle << 32) | uint32_t(low)};
}

// Left shifts only place a retained value within the 128-bit interval.
inline Magnitude shift_left(Magnitude value, unsigned count)
{
	if (!count)
		return value;
	if (count < 64)
		return {(value.high << count) | (value.low >> (64 - count)),
			value.low << count};
	return {value.low << (count - 64), 0};
}

inline Magnitude shift_right(Magnitude value, unsigned count)
{
	if (!count)
		return value;
	if (count < 64)
		return {value.high >> count,
			(value.low >> count) | (value.high << (64 - count))};
	if (count < 128)
		return {0, value.high >> (count - 64)};
	return {0, 0};
}

inline int leading_bit(Magnitude value)
{
	if (value.high)
		return 127 - __builtin_clzll(value.high);
	return value.low ? 63 - __builtin_clzll(value.low) : -1;
}

struct Operand {
	uint64_t significand;
	int exponent;
	bool negative;
};

inline Operand decode(uint64_t bits)
{
	const int encoded_exponent = (bits >> 52) & 0x7ff;
	const uint64_t significand = (bits & fraction_mask) |
		(encoded_exponent ? uint64_t(1) << 52 : 0);
	return {significand, (encoded_exponent ? encoded_exponent : 1) - 1075,
		bool(bits & sign_bit)};
}

inline Magnitude align(Magnitude value, int shift)
{
	if (value.zero())
		return value;
	if (shift >= 0)
		return shift_left(value, unsigned(shift));

	const unsigned count = unsigned(-shift);
	Magnitude aligned = shift_right(value, count);
	if (count >= 128 || less(shift_left(aligned, count), value))
		aligned.low |= 1;
	return aligned;
}

struct Result {
	uint64_t bits;
	bool inexact;
	bool incremented;
};

// PEM Tables 3-14/3-16 adjust the fused result's exponent before RN.
// Align with the larger term's leading bit at 119. It has at most 106
// significant bits and is exact here. Terms that nearly cancel both
// align exactly. If the smaller term loses bits, the result still
// leads at bit 118 or higher. The odd retained value is within one
// alignment unit of the exact sum, so it cannot cross an even binary64
// endpoint or midpoint and turning discarded bits into sticky is safe.
template<unsigned Precision = 53>
inline bool round(uint64_t a_bits, uint64_t c_bits, uint64_t addend_bits,
		  int adjustment, unsigned rn, Result &result)
{
	static_assert(Precision == 24 || Precision == 53, "PPC scalar significand width");
	const int fraction_bits = Precision - 1;
	const uint64_t infinity = uint64_t(0x7ff) << 52;
	if ((a_bits & ~sign_bit) >= infinity || (c_bits & ~sign_bit) >= infinity ||
	    (addend_bits & ~sign_bit) >= infinity)
		return false;

	const Operand a = decode(a_bits);
	const Operand c = decode(c_bits);
	const Operand b = decode(addend_bits);
	const Magnitude product = multiply_significands(a.significand, c.significand);
	const Magnitude addend = {0, b.significand};
	const int product_exp = a.exponent + c.exponent;
	const int product_top = product.zero() ? -4096 : product_exp + leading_bit(product);
	const int addend_top = addend.zero() ? -4096 : b.exponent + leading_bit(addend);
	const int common = (product_top > addend_top ? product_top : addend_top) - 119;
	const Magnitude lhs = align(product, product_exp - common);
	const Magnitude rhs = align(addend, b.exponent - common);
	bool negative = a.negative != c.negative;
	Magnitude magnitude;
	if (negative == b.negative) {
		magnitude = add(lhs, rhs);
	} else if (less(lhs, rhs)) {
		magnitude = subtract(rhs, lhs);
		negative = b.negative;
	} else {
		magnitude = subtract(lhs, rhs);
	}

	// This path starts after a genuine nonzero range event. Such a fused
	// result is always normal after adjustment: its minimum nonzero
	// magnitude is 2^-2148, and it is strictly below 2^2048 before scaling.
	if (magnitude.zero())
		return false;
	const int top = leading_bit(magnitude);
	int exponent = top + common + adjustment;
	const unsigned discarded = top > fraction_bits ? unsigned(top - fraction_bits) : 0;
	uint64_t significand = discarded ? shift_right(magnitude, discarded).low
					 : magnitude.low << (fraction_bits - top);
	const Magnitude remainder = discarded ? subtract(magnitude, shift_left({0, significand}, discarded))
					     : Magnitude{0, 0};
	const bool inexact = discarded && !remainder.zero();
	bool increment = false;
	if (inexact) {
		if (rn == 0) {
			const Magnitude half = shift_left({0, 1}, discarded - 1);
			increment = !less(remainder, half) &&
				(less(half, remainder) || (significand & 1));
		} else {
			increment = (rn == 2 && !negative) || (rn == 3 && negative);
		}
	}
	significand += increment;
	if (significand == (uint64_t(1) << Precision)) {
		significand >>= 1;
		++exponent;
	}
	if (exponent < -1022 || exponent > 1023)
		return false;
	result = {(negative ? sign_bit : 0) | (uint64_t(exponent + 1023) << 52) |
		((significand << (53 - Precision)) & fraction_mask), inexact, increment};
	return true;
}

} // namespace ppc_adjusted_fused

#endif
