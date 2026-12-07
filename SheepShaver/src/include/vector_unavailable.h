#ifndef NS_M18_VECTOR_UNAVAILABLE_H
#define NS_M18_VECTOR_UNAVAILABLE_H
#include <stdint.h>

/* #2210 retired the research NS_M18_VECTOR_LANE synthesizer that lived here
 * (lane_enabled(), prepare() and its Outcome/Plan, plus the CPU's guard, raw
 * physical-F20 fetch, nested custody and fatal refusals). The genuine MSR[VEC]
 * path is NS_VEC_GATE in vec_unavailable_nk.h, which never used any of it.
 *
 * What remains is the finite three-site pin list, kept because it is shared:
 * the A64 JIT refuses to compile these exact instructions and audits that
 * none was compiled (ppc-jit.cpp, #1249), and unpinning them is a separate
 * default change owned by #2211. Plain terms: these three ROM AltiVec words
 * still always run in the interpreter, exactly as before this cleanup; with the
 * research lane gone (it was default-off) the interpreter simply executes them. */
namespace ns_m18_vector {
inline bool exact_instruction(uint32_t pc, uint32_t op)
{
	return (pc == 0x500f50f4u && op == 0x7c4918ceu) ||
	       (pc == 0x500f5108u && op == 0x7c4921ceu) ||
	       (pc == 0x50318230u && op == 0x7c40b9ceu);
}
}
#endif
