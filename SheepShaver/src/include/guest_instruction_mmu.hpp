/*
 * guest_instruction_mmu.hpp - Pure typed PPC instruction-fetch transaction.
 *
 * This contract admits one aligned, big-endian, realm-native Effective PPC
 * instruction word.  The injectable mechanism can exercise translation,
 * endpoint, and PTE-R ordering, but it can never authenticate its own evidence:
 * even a successful result carries only an Unresolved TranslationWitness.
 */
#ifndef GUEST_INSTRUCTION_MMU_HPP
#define GUEST_INSTRUCTION_MMU_HPP

#include "guest_address.hpp"
#include "paged_mmu.h"

#include <stdint.h>

namespace newsheep {
namespace nkdr {

enum class InstructionTransactionStatus : uint8_t {
	Invalid = 0,
	Completed,
	ArchitecturalFault,
	Rejected,
	Fatal
};

/* Keep architecturally distinct causes separate even where a later MPC7400
 * ISI encoder assigns the same SRR1 syndrome bit.  This pure layer does not
 * stage or deliver an exception. */
enum class InstructionFaultCause : uint8_t {
	None = 0,
	TranslationMiss,
	Protection,
	NoExecute,
	DirectStore,
	Guarded
};

enum class InstructionRejectCause : uint8_t {
	None = 0,
	InvalidClaim,
	UnsupportedKind,
	UnsupportedWidth,
	UnsupportedByteOrder,
	Unaligned,
	AddressOverflow,
	CrossPage,
	BackingUnsupported,
	EndpointSpan,
	SnapshotChanged,
	RouteChanged,
	PteChanged,
	RcRetryLimit,
	BackendFailure,
	EvidenceInvalid
};

struct InstructionFetchRequest {
	InstructionFetchRequest()
		: source(), kind(AccessKind::Unknown), width(0),
		  byte_order(GuestByteOrder::Unknown)
	{
	}

	GuestAddress source;
	AccessKind kind;
	uint8_t width;
	GuestByteOrder byte_order;
};

struct InstructionTransactionResult {
	InstructionTransactionResult()
		: status(InstructionTransactionStatus::Invalid),
		  fault(InstructionFaultCause::None),
		  reject(InstructionRejectCause::None), fault_ea(0), opcode(0),
		  candidate_present(false), candidate(), witness()
	{
	}

	InstructionTransactionStatus status;
	InstructionFaultCause fault;
	InstructionRejectCause reject;
	uint32_t fault_ea;
	uint32_t opcode;
	bool candidate_present;
	TranslationEvidenceCandidate candidate;
	TranslationWitness witness;
};

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_INSTRUCTION_MMU_HPP */
