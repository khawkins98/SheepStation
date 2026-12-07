/*
 * guest_instruction_mmu_backend.h - Injectable pure instruction-MMU backend.
 *
 * This is a test/mechanism surface, never live authority.  Callers can provide
 * synthetic registers and memory, so this API cannot mint a resolved witness
 * or stage an ISI regardless of the returned architectural classification.
 */
#ifndef GUEST_INSTRUCTION_MMU_BACKEND_H
#define GUEST_INSTRUCTION_MMU_BACKEND_H

#include "guest_instruction_mmu.hpp"

namespace newsheep {
namespace nkdr {

enum class InstructionEndpointKind : uint8_t {
	Invalid = 0,
	Ram,
	Rom,
	Mmio
};

enum class InstructionEndpointStatus : uint8_t {
	Resolved = 0,
	Unsupported,
	Span,
	Failure
};

struct InstructionEndpointToken {
	InstructionEndpointToken()
		: kind(InstructionEndpointKind::Invalid), pa(0), width(0),
		  identity(0), generation(0)
	{
	}

	InstructionEndpointKind kind;
	uint32_t pa;
	uint8_t width;
	uint64_t identity;
	uint64_t generation;
};

enum class InstructionEndpointRevalidation : uint8_t {
	Same = 0,
	Changed,
	Failure
};

enum class InstructionArchStateRevalidation : uint8_t {
	Same = 0,
	Changed,
	Failure
};

/* Values are logical guest-big-endian PTE1 words. Failure promises no write;
 * a production facade that cannot make that promise must escalate outside this
 * pure core after any possible side effect. */
enum class InstructionPteCasStatus : uint8_t {
	Exchanged = 0,
	Mismatch,
	Failure
};

struct GuestInstructionMmuBackend {
	GuestInstructionMmuBackend()
		: opaque(0), read_phys_be32(0), arch_state_still_current(0),
		  classify_endpoint(0), endpoint_still_current(0),
		  compare_exchange_pte1_be32(0), read_endpoint_be32(0)
	{
	}

	void *opaque;
	bool (*read_phys_be32)(void *opaque, uint32_t pa, uint32_t *out_value);
	InstructionArchStateRevalidation (*arch_state_still_current)(
		void *opaque, const paged_mmu_arch_state_t *expected);
	InstructionEndpointStatus (*classify_endpoint)(
		void *opaque, uint32_t pa, uint8_t width,
		InstructionEndpointToken *out_token);
	InstructionEndpointRevalidation (*endpoint_still_current)(
		void *opaque, const InstructionEndpointToken *token);
	InstructionPteCasStatus (*compare_exchange_pte1_be32)(
		void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
		uint32_t *out_observed);
	bool (*read_endpoint_be32)(void *opaque,
		const InstructionEndpointToken *token, uint32_t *out_value);
};

/* Testable mechanism only. Completed returns structurally checked candidate
 * evidence and an Unresolved witness; faults carry no delivery authority. */
InstructionTransactionResult guest_instruction_mmu_execute_untrusted(
	const InstructionFetchRequest &request,
	const paged_mmu_arch_state_t &state,
	const GuestInstructionMmuBackend &backend);

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_INSTRUCTION_MMU_BACKEND_H */
