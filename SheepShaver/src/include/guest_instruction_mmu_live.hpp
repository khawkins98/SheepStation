/*
 * guest_instruction_mmu_live.hpp - Canonical live PPC instruction fetch.
 *
 * This public surface accepts only the semantic request.  CPU registers, the
 * corroborating PML shadow, physical geometry, endpoint capabilities, and PTE
 * mutation remain private to the execution-thread adapter.  No CPU or JIT
 * route consumes this checkpoint yet.
 */
#ifndef GUEST_INSTRUCTION_MMU_LIVE_HPP
#define GUEST_INSTRUCTION_MMU_LIVE_HPP

#include "guest_instruction_mmu.hpp"

namespace newsheep {
namespace nkdr {

/* CPU execution thread only. A successful return has closed the exact fetch
 * against the same CPU scope, PML snapshot, translation route, PTE, and
 * registered RAM/ROM endpoint before authenticating its witness. */
InstructionTransactionResult guest_instruction_mmu_execute_live(
	const InstructionFetchRequest &request);

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_INSTRUCTION_MMU_LIVE_HPP */
