/*
 * guest_data_mmu_backend.h - Injectable backend for the pure data transaction.
 *
 * Deliberately machine-internal: accepting one of these backends can exercise
 * the mechanism and mutate synthetic memory, but can never authenticate a
 * TranslationWitness. Production live authority must not expose this injection
 * surface through its eventual facade.
 */
#ifndef GUEST_DATA_MMU_BACKEND_H
#define GUEST_DATA_MMU_BACKEND_H

#include "guest_data_mmu.hpp"

namespace newsheep {
namespace nkdr {

enum class DataEndpointKind : uint8_t {
	Invalid = 0,
	Ram,
	Rom,
	Mmio
};

enum class DataEndpointStatus : uint8_t {
	Resolved = 0,
	Unsupported,
	Span,
	ReadOnly,
	Failure
};

struct DataEndpointToken {
	DataEndpointToken()
		: kind(DataEndpointKind::Invalid), pa(0), width(0),
		  identity(0), generation(0)
	{
	}

	DataEndpointKind kind;
	uint32_t pa;
	uint8_t width;
	uint64_t identity;
	uint64_t generation;
};

enum class DataEndpointRevalidation : uint8_t {
	Same = 0,
	Changed,
	Failure
};

enum class DataArchStateRevalidation : uint8_t {
	Same = 0,
	Changed,
	Failure
};

/* expected/desired/observed are logical guest-big-endian PTE1 values. Failure
 * promises that the backend did not mutate the word; an implementation that
 * cannot make that promise must stop as a fatal invariant outside this core. */
enum class DataPteCasStatus : uint8_t {
	Exchanged = 0,
	Mismatch,
	Failure
};

struct GuestDataMmuBackend {
	GuestDataMmuBackend()
		: opaque(0), read_phys_be32(0), arch_state_still_current(0),
		  classify_endpoint(0), endpoint_still_current(0),
		  compare_exchange_pte1_be32(0), read_endpoint(0), write_endpoint(0)
	{
	}

	void *opaque;
	bool (*read_phys_be32)(void *opaque, uint32_t pa, uint32_t *out_value);
	DataArchStateRevalidation (*arch_state_still_current)(
		void *opaque, const paged_mmu_arch_state_t *expected);
	DataEndpointStatus (*classify_endpoint)(void *opaque, uint32_t pa,
	                                       uint8_t width, bool write_access,
	                                       DataEndpointToken *out_token);
	DataEndpointRevalidation (*endpoint_still_current)(
		void *opaque, const DataEndpointToken *token);
	DataPteCasStatus (*compare_exchange_pte1_be32)(
		void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
		uint32_t *out_observed);
	bool (*read_endpoint)(void *opaque, const DataEndpointToken *token,
	                     GuestByteOrder order, uint64_t *out_value);
	bool (*write_endpoint)(void *opaque, const DataEndpointToken *token,
	                      GuestByteOrder order, uint64_t value);
};

/* Testable mechanism only. Even Completed returns an Unresolved witness carrying
 * structurally checked but untrusted evidence. */
DataTransactionResult guest_data_mmu_execute_untrusted(
	const DataAccessRequest &request, const paged_mmu_arch_state_t &state,
	const GuestDataMmuBackend &backend);

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_DATA_MMU_BACKEND_H */
