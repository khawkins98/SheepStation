/*
 *  ppc-operations.cpp - PowerPC specific operations
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef PPC_OPERATIONS_H
#define PPC_OPERATIONS_H

#include <fenv.h>
#include <limits>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "mathlib/mathlib.hpp"

/**
 *	Define an unary/binary/trinary operation
 *
 *		NAME	Name of the operation
 *		TYPE	Type of operands and result
 *		EXPR	C++ expression defining the operation, parameters are x/y/z/t
 **/

#define DEFINE_ALIAS_OP(NAME, T_NAME, TYPE)		\
typedef op_template_##T_NAME<TYPE> op_##NAME

#define DEFINE_OP1(NAME, TYPE, EXPR)			\
struct op_##NAME {								\
	static inline TYPE apply(TYPE x) {			\
		return EXPR;							\
	}											\
}

#define DEFINE_TEMPLATE_OP1(NAME, EXPR)			\
template< class TYPE >							\
DEFINE_OP1(template_##NAME, TYPE, EXPR)

// Scalar exception collection changes host rounding and reads the flags.
// Keep that contract at the scalar arithmetic definitions and their casts.
// Retain the existing contraction of scalar multiply-add expressions.
#if defined(__clang__) && PPC_ENABLE_FPU_EXCEPTIONS
#define PPC_SCALAR_FP_ENV \
	_Pragma("STDC FENV_ACCESS ON") _Pragma("STDC FP_CONTRACT ON")
#else
#define PPC_SCALAR_FP_ENV
#endif

#define DEFINE_OP2_IMPL(NAME, TYPE, EXPR, FP_ENV)			\
struct op_##NAME {								\
	static inline TYPE apply(TYPE x, TYPE y) {	\
		FP_ENV\
		return EXPR;							\
	}											\
}

#define DEFINE_OP2(NAME, TYPE, EXPR) DEFINE_OP2_IMPL(NAME, TYPE, EXPR, )
#define DEFINE_SCALAR_FP_OP2(NAME, TYPE, EXPR) DEFINE_OP2_IMPL(NAME, TYPE, EXPR, PPC_SCALAR_FP_ENV)

#define DEFINE_TEMPLATE_OP2(NAME, EXPR)			\
template< class TYPE >							\
DEFINE_OP2(template_##NAME, TYPE, EXPR)

#define DEFINE_OP3_IMPL(NAME, TYPE, EXPR, FP_ENV)					\
struct op_##NAME {										\
	static inline TYPE apply(TYPE x, TYPE y, TYPE z) {	\
		FP_ENV\
		return EXPR;									\
	}													\
}

#define DEFINE_OP3(NAME, TYPE, EXPR) DEFINE_OP3_IMPL(NAME, TYPE, EXPR, )
#define DEFINE_SCALAR_FP_OP3(NAME, TYPE, EXPR) DEFINE_OP3_IMPL(NAME, TYPE, EXPR, PPC_SCALAR_FP_ENV)

#define DEFINE_OP4(NAME, TYPE, EXPR)							\
struct op_##NAME {												\
	static inline TYPE apply(TYPE x, TYPE y, TYPE z, TYPE t) {	\
		return EXPR;											\
	}															\
}

// Basic operations

DEFINE_TEMPLATE_OP1(nop, x);
DEFINE_TEMPLATE_OP2(add, x + y);
DEFINE_TEMPLATE_OP2(sub, x - y);
DEFINE_TEMPLATE_OP2(mul, x * y);
DEFINE_TEMPLATE_OP2(div, x / y);
DEFINE_TEMPLATE_OP2(and, x & y);
DEFINE_TEMPLATE_OP2(or,  x | y);
DEFINE_TEMPLATE_OP2(xor, x ^ y);
DEFINE_TEMPLATE_OP2(orc, x | ~y);
DEFINE_TEMPLATE_OP2(andc,x & ~y);
DEFINE_TEMPLATE_OP2(nand,~(x & y));
DEFINE_TEMPLATE_OP2(nor, ~(x | y));
DEFINE_TEMPLATE_OP2(eqv, ~(x ^ y));

// Integer basic operations

DEFINE_ALIAS_OP(nop, nop, uint32);
DEFINE_ALIAS_OP(add, add, uint32);
DEFINE_ALIAS_OP(sub, sub, uint32);
DEFINE_ALIAS_OP(mul, mul, uint32);
DEFINE_ALIAS_OP(smul,mul, int32);
DEFINE_ALIAS_OP(div, div, uint32);
DEFINE_ALIAS_OP(sdiv,div, int32);
DEFINE_OP1(neg, uint32, -x);
DEFINE_OP1(compl, uint32, ~x);
DEFINE_OP2(mod, uint32, x % y);
DEFINE_ALIAS_OP(and, and, uint32);
DEFINE_ALIAS_OP(or,  or,  uint32);
DEFINE_ALIAS_OP(xor, xor, uint32);
DEFINE_ALIAS_OP(orc, orc, uint32);
DEFINE_ALIAS_OP(andc,andc,uint32);
DEFINE_ALIAS_OP(nand,nand,uint32);
DEFINE_ALIAS_OP(nor, nor, uint32);
DEFINE_ALIAS_OP(eqv, eqv, uint32);
DEFINE_OP2(shll, uint32, x << y);
DEFINE_OP2(shrl, uint32, x >> y);
DEFINE_OP2(shra, uint32, (int32)x >> y);
// Rotates mask both shift counts to 0..31. `x >> (32 - y)` is undefined
// behaviour in C++ when y == 0 (a shift by the full width), and rlwinm/rlwimi
// with SH=0 is very common. AArch64 LSR happens to mask the count, so the old
// form usually gave the right answer, but by luck rather than by contract
// (UBSan flags it, and a compiler may fold it differently). Callers pass
// y < 32 (ppc_rlwnm masks with 0x1f); the masking keeps y == 0 defined.
// Tier 3 port: both masked expressions are Photosounder's, from
// Photosounder/macemu SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-operations.hpp
// at 3d20150d57 (GPL-2.0-or-later). Local adaptation: kept as DEFINE_OP2
// one-liners instead of upstream's hand-written structs.
DEFINE_OP2(rotl, uint32, ((x << (y & 31)) | (x >> ((0U - y) & 31))));
DEFINE_OP2(rotr, uint32, ((x >> (y & 31)) | (x << ((0U - y) & 31))));

DEFINE_OP4(ppc_rlwimi, uint32, (op_rotl::apply(x, y) & z) | (t & ~z));
DEFINE_OP3(ppc_rlwinm, uint32, (op_rotl::apply(x, y) & z));
DEFINE_OP3(ppc_rlwnm, uint32, (op_rotl::apply(x, (y & 0x1f)) & z));

DEFINE_ALIAS_OP(add_64, add, uint64);
DEFINE_ALIAS_OP(sub_64, sub, uint64);
DEFINE_ALIAS_OP(smul_64,mul,  int64);
DEFINE_ALIAS_OP(and_64, and, uint64);
DEFINE_ALIAS_OP(andc_64,andc,uint64);
DEFINE_ALIAS_OP(or_64,  or,  uint64);
DEFINE_ALIAS_OP(nor_64, nor, uint64);
DEFINE_ALIAS_OP(xor_64, xor, uint64);

// Floating-point basic operations

DEFINE_OP1(fnop, double, x);
DEFINE_OP1(fabs, double, fabs(x));
DEFINE_SCALAR_FP_OP2(fadd, double, x + y);
DEFINE_SCALAR_FP_OP2(fdiv, double, x / y);
DEFINE_SCALAR_FP_OP3(fmadd, double, mathlib_fmadd(x, y, z));
DEFINE_SCALAR_FP_OP3(fmsub, double, mathlib_fmsub(x, y, z));
DEFINE_SCALAR_FP_OP2(fmul, double, x * y);
DEFINE_OP1(fnabs, double, -fabs(x));
DEFINE_OP1(fneg, double, -x);
template<bool Subtract>
static inline double ppc_negated_fused_double(double a, double c, double b)
{
	PPC_SCALAR_FP_ENV
	if (isfinite(a) && isfinite(c) && isfinite(b)) {
		// PEM fnmadd/fnmsub negate after rounding the double result.
		// Materialize it first so a signed fused instruction on the host
		// cannot reverse the effect of guest RN or the sign of an exact zero.
		const volatile double rounded = fma(a, c, Subtract ? -b : b);
		return -rounded;
	}
	return Subtract ? -mathlib_fmsub(a, c, b) : -mathlib_fmadd(a, c, b);
}

DEFINE_SCALAR_FP_OP3(fnmadd, double, (ppc_negated_fused_double<false>(x, y, z)));
DEFINE_SCALAR_FP_OP3(fnmsub, double, (ppc_negated_fused_double<true>(x, y, z)));
// Inspect the FPR bits to recognize exactly representable finite binary32
// operands without raising a host FP exception by narrowing them.
static inline bool ppc_exact_finite_binary32(double value)
{
	uint64 bits;
	memcpy(&bits, &value, sizeof(bits));
	bits &= (uint64(1) << 63) - 1;
	if (bits == 0)
		return true;
	const int exponent = int(bits >> 52) - 1023;
	if (exponent < -149 || exponent > 127)
		return false;
	// Binary64 has 29 extra fraction bits. Binary32 subnormals must
	// also have zeros below the fixed 2^-149 place.
	const int low_bits = exponent < -126 ? -97 - exponent : 29;
	return (bits & ((uint64(1) << low_bits) - 1)) == 0;
}

template<bool Subtract, bool Negate>
static inline double ppc_fused_single(double a, double c, double b)
{
#if defined(__clang__)
	_Pragma("STDC FENV_ACCESS ON")
#endif
	float result;
	if (ppc_exact_finite_binary32(a) && ppc_exact_finite_binary32(c) &&
		ppc_exact_finite_binary32(b)) {
		// PEM single fused arithmetic rounds the exact product and addend
		// once. A binary64 intermediate can erase which side of a tie
		// the exact sum was on before the binary32 rounding.
		const float addend = static_cast<float>(b);
		result = fmaf(static_cast<float>(a), static_cast<float>(c),
					  Subtract ? -addend : addend);
	} else if (isfinite(a) && isfinite(c) && isfinite(b)) {
		// Non-binary32 finite operands cannot use fmaf(), and casting
		// (float)fma(a, c, +/-b) double-rounds (e.g. a = 1 + 2^-24, c = 1,
		// b = 2^-80 rounds to even in binary64, discarding the sticky tail
		// before binary32 tie-breaking). Compute the binary64 FMA under
		// round-toward-zero and jam bit 0 if inexact (round-to-odd, per
		// Dolphin `dolphin-emu/dolphin#13868` by Geotale and
		// `dolphin-emu/dolphin#13900` by JosJuice) so the cast to float
		// yields the exact single-rounded binary32 value.
		const int saved_round = fegetround();
#if PPC_ENABLE_FPU_EXCEPTIONS
		fexcept_t saved_flags;
		fegetexceptflag(&saved_flags, FE_ALL_EXCEPT);
#endif
		fesetround(FE_TOWARDZERO);
		feclearexcept(FE_ALL_EXCEPT);
		const double addend = Subtract ? -b : b;
		const double truncated = fma(a, c, addend);
		const int fma_except = fetestexcept(FE_ALL_EXCEPT);
		fesetround(saved_round);
#if PPC_ENABLE_FPU_EXCEPTIONS
		fesetexceptflag(&saved_flags, FE_ALL_EXCEPT);
		feraiseexcept(fma_except & (FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT));
#endif
		if (truncated == 0.0 && !(fma_except & FE_INEXACT)) {
			// Exact zero: re-evaluate under the active rounding mode to
			// preserve IEEE-754 signed zero (e.g. x - x under FE_DOWNWARD).
			result = static_cast<float>(fma(a, c, addend));
		} else {
			uint64_t bits;
			memcpy(&bits, &truncated, sizeof(bits));
			if (fma_except & FE_INEXACT)
				bits |= 1ULL;
			double odd;
			memcpy(&odd, &bits, sizeof(odd));
			result = static_cast<float>(odd);
		}
	} else {
		// Preserve the prior NaN, infinity and out-of-domain input path.
		result = static_cast<float>(Subtract ? mathlib_fmsub(a, c, b)
											: mathlib_fmadd(a, c, b));
	}
	if (Negate) {
		// The negative forms negate after rounding, even under directed RN.
		// Materialize the rounded float so the compiler cannot fold the
		// sign into the fused operation. This also preserves signed zero.
		const volatile float rounded = result;
		return -rounded;
	}
	return result;
}

DEFINE_SCALAR_FP_OP3(fmadds, double, (ppc_fused_single<false, false>(x, y, z)));
DEFINE_SCALAR_FP_OP3(fmsubs, double, (ppc_fused_single<true, false>(x, y, z)));
DEFINE_SCALAR_FP_OP3(fnmadds, double, (ppc_fused_single<false, true>(x, y, z)));
DEFINE_SCALAR_FP_OP3(fnmsubs, double, (ppc_fused_single<true, true>(x, y, z)));
DEFINE_SCALAR_FP_OP2(fsub, double, x - y);
DEFINE_OP3(fsel, double, (x >= 0.0) ? y : z);
DEFINE_OP1(frim, double, floor(x));
DEFINE_OP1(frin, double, round(x));
DEFINE_OP1(frip, double, ceil(x));
DEFINE_OP1(friz, double, trunc(x));

DEFINE_OP2(fadds, float, x + y);
DEFINE_OP2(fsubs, float, x - y);
DEFINE_OP1(exp2, float, exp2f(x));
DEFINE_OP1(log2, float, log2f(x));
static inline double ppc_reciprocal_estimate(double input)
{
	if (isnan(input)) {
		// PEM §3.3.1.7 propagates the source payload. Quiet it without
		// discarding binary64 payload bits in a binary32 conversion.
		uint64 bits;
		memcpy(&bits, &input, sizeof(bits));
		bits |= uint64(1) << 51;
		memcpy(&input, &bits, sizeof(input));
		return input;
	}
	return static_cast<float>(1.0 / input);
}

DEFINE_OP1(fres, double, ppc_reciprocal_estimate(x));
DEFINE_OP1(vrefp, float, 1 / x);
DEFINE_OP1(vrsqrtefp, float, 1 / sqrt(x));
static inline double ppc_reciprocal_sqrt_estimate(double input)
{
#if defined(__clang__)
	// FPSCR observes host exceptions. Clang otherwise speculates the
	// float conversion and signals range on inputs using the double path.
#pragma STDC FENV_ACCESS ON
#endif
	const double estimate = 1.0 / sqrt(input);
	// Legacy Book I guarantees a single-representable estimate when the
	// input fits single precision. Keep wider inputs in binary64 so a
	// valid positive operand cannot become zero before the division.
	if (ppc_exact_finite_binary32(input) && input > 0.0)
		return static_cast<float>(estimate);
	return estimate;
}

DEFINE_OP1(frsqrte, double, ppc_reciprocal_sqrt_estimate(x));
// ALTIVECPEM §3.2.5.1–3.2.5.3 select NaN sources in operand order, but a selected
// signaling binary32 NaN is returned with only its quiet bit set.  Work on the
// guest representation: a host FP operation may quiet or canonicalize it.
static inline float quiet_selected_nan(float value)
{
	uint32 bits;
	memcpy(&bits, &value, sizeof(bits));
	if ((bits & 0x7f800000) == 0x7f800000 && (bits & 0x007fffff) != 0)
		bits |= 0x00400000;
	memcpy(&value, &bits, sizeof(value));
	return value;
}

DEFINE_OP1(frsim, float, floorf(x));
// AltiVec vrfin uses IEEE round-to-nearest with halfway cases going to the
// even integer, independently of the host rounding mode and VSCR[NJ].  C's
// roundf is halfway-away, so using it made interpreter/JIT agreement bless a
// non-architectural result.  Work on the magnitude so a result rounded to
// zero retains the input sign. The AltiVec NaN rule also applies here:
// quiet signaling inputs without losing their sign or other payload bits.
struct op_frsin {
	static inline float apply(float x)
	{
		if (!isfinite(x))
			return quiet_selected_nan(x);
		if (x == 0.0f)
			return x;

		const float magnitude = fabsf(x);
		const float lower = floorf(magnitude);
		const float fraction = magnitude - lower;
		float rounded = lower;
		if (fraction > 0.5f ||
		    (fraction == 0.5f && fmodf(lower, 2.0f) != 0.0f))
			rounded = lower + 1.0f;
		return copysignf(rounded, x);
	}
};
DEFINE_OP1(frsip, float, ceilf(x));
DEFINE_OP1(frsiz, float, truncf(x));

// Misc operations used in AltiVec instructions

template< class TYPE >
struct op_vrl {
	static inline TYPE apply(TYPE v, TYPE n) {
		const int sh = n & ((8 * sizeof(TYPE)) - 1);
		// AltiVec counts that mask to zero leave the lane unchanged.
		// For a word, the expression below would otherwise shift by 32.
		if (sh == 0)
			return v;
		return ((v << sh) | (v >> ((8 * sizeof(TYPE)) - sh)));
	}
};

template< class TYPE >
struct op_vsl {
	static inline TYPE apply(TYPE v, TYPE n) {
		const int sh = n & ((8 * sizeof(TYPE)) - 1);
		return v << sh;
	}
};

template< class TYPE >
struct op_vsr {
	static inline TYPE apply(TYPE v, TYPE n) {
		const int sh = n & ((8 * sizeof(TYPE)) - 1);
		return v >> sh;
	}
};

template< uint16 round = 0 >
struct op_mhraddsh {
	static inline int32 apply(int32 a, int32 b, int32 c) {
		return (((a * b) + round) >> 15) + c;
	}
};

struct op_cvt_fp2si {
	static inline int64 apply(uint32 a, float b) {
		if (mathlib_isnan(b))
			return 0;
		// AltiVec scales by a power of two before truncation. Binary64
		// represents every finite binary32 value scaled by the 5-bit UIMM,
		// so a large finite input cannot overflow in this intermediate.
		const double scaled = static_cast<double>(b) * (1U << a);
		constexpr int64 lower = std::numeric_limits<int64>::min();
		constexpr double upper_limit = -static_cast<double>(lower);
		// Return out-of-range sentinels before casting. The caller clamps
		// them to the guest's signed or unsigned word and sets sticky SAT.
		if (scaled >= upper_limit)
			return std::numeric_limits<int64>::max();
		if (scaled <= -upper_limit)
			return lower;
		return static_cast<int64>(scaled);
	}
};

template< class TYPE >
struct op_cvt_si2fp {
	static inline float apply(uint32 a, TYPE b) {
		return ((float)b) / ((float)(1U << a));
	}
};

template< class TYPE >
struct op_max {
	static inline TYPE apply(TYPE a, TYPE b) {
		return (a > b) ? a : b;
	}
};

template<>
struct op_max<float> {
	static inline float apply(float a, float b) {
		// A is selected before B. Quiet only the selected SNaN; preserve QNaN bits.
		if (mathlib_isnan(a))
			return quiet_selected_nan(a);
		if (mathlib_isnan(b))
			return quiet_selected_nan(b);
		// AltiVec vmaxfp distinguishes signed zero: mixed +/- zero yields +0.
		// A plain comparison treats the inputs equal and leaks operand B's sign.
		if (a == 0.0f && b == 0.0f)
			return signbit(a) ? b : a;
		return a > b ? a : b;
	}
};

template< class TYPE >
struct op_min {
	static inline TYPE apply(TYPE a, TYPE b) {
		return (a < b) ? a : b;
	}
};

template<>
struct op_min<float> {
	static inline float apply(float a, float b) {
		// A is selected before B. Quiet only the selected SNaN; preserve QNaN bits.
		if (mathlib_isnan(a))
			return quiet_selected_nan(a);
		if (mathlib_isnan(b))
			return quiet_selected_nan(b);
		// AltiVec vminfp distinguishes signed zero: mixed +/- zero yields -0.
		// Do not use the ordinary equal-value tie rule: it loses that sign.
		if (a == 0.0f && b == 0.0f)
			return signbit(a) ? a : b;
		return a < b ? a : b;
	}
};

template< int nbytes >
struct op_all_ones {
	static const uint32 value = (1U << (8 * nbytes)) - 1;
};

template<>
struct op_all_ones<4> {
	static const uint32 value = 0xffffffff;
};

template< class VX >
struct op_cmp {
	static const uint32 result = op_all_ones<sizeof(VX)>::value;
};

template< class VX >
struct op_cmp_eq {
	static inline uint32 apply(VX a, VX b) {
		return a == b ? op_cmp<VX>::result : 0;
	}
};

template< class VX >
struct op_cmp_ge {
	static inline uint32 apply(VX a, VX b) {
		return a >= b ? op_cmp<VX>::result : 0;
	}
};

template< class VX >
struct op_cmp_gt {
	static inline uint32 apply(VX a, VX b) {
		return a > b ? op_cmp<VX>::result : 0;
	}
};

struct op_cmpbfp {
	static inline uint32 apply(float a, float b) {
		const bool le = a <= b;
		const bool ge = a >= -b;
		return (le ? 0 : (1 << 31)) | (ge ? 0 : (1 << 30));
	}
};

DEFINE_OP3(vsel, uint32, ((y & z) | (x & ~z)));
DEFINE_OP3(vmaddfp, float, ((x * z) + y));
struct op_vnmsubfp {
	static inline float apply(float a, float b, float c)
	{
		const float difference = fmaf(a, c, -b);
		// Altivec PEM 6-109 rounds the difference, then inverts its sign.
		// Negating the fused operands can yield +0 for exact cancellation
		// instead of -0. Select the sign explicitly from the rounded zero.
		if (difference == 0.0f) {
			uint32 bits;
			memcpy(&bits, &difference, sizeof(bits));
			return (bits & 0x80000000) ? 0.0f : -0.0f;
		}
		// The decoder path handles input NaNs first. An invalid arithmetic
		// result uses the architectural positive QNaN, with no inversion.
		if (mathlib_isnan(difference)) {
			const uint32 bits = 0x7fc00000;
			float result;
			memcpy(&result, &bits, sizeof(result));
			return result;
		}
		return -difference;
	}
};
DEFINE_OP3(mladduh, uint32, ((x * y) + z) & 0xffff);
DEFINE_OP2(addcuw, uint32, ((uint64)x + (uint64)y) >> 32);
DEFINE_OP2(subcuw, uint32, (~((int64)x - (int64)y) >> 32) & 1);
DEFINE_OP2(avgsb, int8,   (((int16)x + (int16)y + 1) >> 1));
DEFINE_OP2(avgsh, int16,  (((int32)x + (int32)y + 1) >> 1));
DEFINE_OP2(avgsw, int32,  (((int64)x + (int64)y + 1) >> 1));
DEFINE_OP2(avgub, uint8,  ((uint16)x + (uint16)y + 1) >> 1);
DEFINE_OP2(avguh, uint16, ((uint32)x + (uint32)y + 1) >> 1);
DEFINE_OP2(avguw, uint32, ((uint64)x + (uint64)y + 1) >> 1);


#undef DEFINE_OP1
#undef DEFINE_OP2
#undef DEFINE_OP3
#undef DEFINE_OP4

#undef DEFINE_TEMPLATE_OP1
#undef DEFINE_TEMPLATE_OP2
#undef DEFINE_TEMPLATE_OP3

#undef DEFINE_ALIAS_OP


// Sign/Zero-extend operation

struct op_sign_extend_5_32 {
	static inline uint32 apply(uint32 value) {
		if (value & 0x10)
			value -= 0x20;
		return value;
	}
};

struct op_sign_extend_16_32 {
	static inline uint32 apply(uint32 value) {
		return (uint32)(int32)(int16)value;
	}
};

struct op_sign_extend_8_32 {
	static inline uint32 apply(uint32 value) {
		return (uint32)(int32)(int8)value;
	}
};

struct op_zero_extend_16_32 {
	static inline uint32 apply(uint32 value) {
		return (uint32)(uint16)value;
	}
};

struct op_zero_extend_8_32 {
	static inline uint32 apply(uint32 value) {
		return (uint32)(uint8)value;
	}
};

struct op_sign_extend_16_32_shifted {
	static inline uint32 apply(uint32 value) {
		return op_sign_extend_16_32::apply(value) << 16;
	}
};

struct op_zero_extend_16_32_shifted {
	static inline uint32 apply(uint32 value) {
		return op_zero_extend_16_32::apply(value) << 16;
	}
};

struct op_sign_extend_BD_32 {
	static inline uint32 apply(uint32 value) {
		return op_sign_extend_16_32::apply(value << 2);
	}
};

struct op_sign_extend_LI_32 {
	static inline uint32 apply(uint32 value) {
		if (value & 0x800000)
			value |= 0xff000000;
		return value << 2;
	}
};


// And Word with Immediate value

template< uint32 value >
struct op_andi {
	static inline uint32 apply(uint32 x) {
		return x & value;
	}
};


// Count Leading Zero Word

struct op_cntlzw {
	static inline uint32 apply(uint32 x) {
		uint32 n;
		uint32 m = 0x80000000;
		for (n = 0; n < 32; n++, m >>= 1)
			if (x & m)
				break;
		return n;
	}
};

#endif /* PPC_OPERATIONS_H */
