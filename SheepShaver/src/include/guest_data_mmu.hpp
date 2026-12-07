/*
 * guest_data_mmu.hpp - Pure typed data-side MMU transaction result contract.
 *
 * This layer admits only realm-native Effective scalar data claims. The
 * injectable mechanism intentionally returns an unresolved witness: synthetic
 * snapshots and callbacks are useful for exhaustive tests, but are not live
 * translation authority. The separate request-only live facade revalidates
 * CPU, shadow, route, and endpoint state before it may use
 * TranslationWitness's sealed resolved constructor.
 */
#ifndef GUEST_DATA_MMU_HPP
#define GUEST_DATA_MMU_HPP

#include "guest_address.hpp"
#include "paged_mmu.h"

#include <stdint.h>

namespace newsheep {
namespace nkdr {

enum class DataTransactionStatus : uint8_t {
	Invalid = 0,
	Completed,
	ArchitecturalFault,
	Rejected,
	Fatal
};

enum class DataFaultCause : uint8_t {
	None = 0,
	TranslationMiss,
	Protection,
	DirectStore
};

enum class DataRejectCause : uint8_t {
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
	ReadOnly,
	SnapshotChanged,
	RouteChanged,
	PteChanged,
	RcRetryLimit,
	BackendFailure,
	EvidenceInvalid
};

struct DataAccessRequest {
	DataAccessRequest()
		: source(), kind(AccessKind::Unknown), width(0),
		  byte_order(GuestByteOrder::Unknown), fault_pc(0), store_value(0)
	{
	}

	GuestAddress source;
	AccessKind kind;
	uint8_t width;
	GuestByteOrder byte_order;
	uint32_t fault_pc;
	uint64_t store_value;
};

struct DataTransactionResult {
	DataTransactionResult()
		: status(DataTransactionStatus::Invalid), fault(DataFaultCause::None),
		  reject(DataRejectCause::None), dar(0), store_fault(false),
		  load_value(0), candidate_present(false), candidate(), witness()
	{
	}

	DataTransactionStatus status;
	DataFaultCause fault;
	DataRejectCause reject;
	uint32_t dar;
	bool store_fault;
	uint64_t load_value;
	bool candidate_present;
	TranslationEvidenceCandidate candidate;
	TranslationWitness witness;
};

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_DATA_MMU_HPP */
