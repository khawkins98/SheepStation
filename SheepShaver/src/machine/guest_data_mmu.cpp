/*
 * guest_data_mmu.cpp - Pure realm-native Effective data transaction mechanism.
 *
 * This file deliberately has no live PML, CPU, VM, MMIO, or JIT dependency.
 * Its backend is injectable, so a successful run proves mechanism and callback
 * ordering only. It returns an unresolved witness and cannot grant authority.
 */
#include "guest_data_mmu_backend.h"

namespace newsheep {
namespace nkdr {

static const uint32_t kPteReferenced = 0x00000100u;
static const uint32_t kPteChanged = 0x00000080u;
static const uint32_t kPteRcMask = kPteReferenced | kPteChanged;
static const unsigned kMaxRcCasAttempts = 4;

static bool resolved_status(paged_mmu_data_walk_status_t status)
{
	return status == PAGED_MMU_DATA_RESOLVED_REAL ||
	       status == PAGED_MMU_DATA_RESOLVED_BAT ||
	       status == PAGED_MMU_DATA_RESOLVED_PTE;
}

static DataTransactionResult rejected(const DataAccessRequest &request,
	                                  DataRejectCause cause,
	                                  DataTransactionStatus status =
	                                      DataTransactionStatus::Rejected)
{
	DataTransactionResult result;
	result.status = status;
	result.reject = cause;
	result.dar = request.source.bits();
	result.store_fault = request.kind == AccessKind::DataWrite;
	if (request.source.well_formed_claim())
		result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static DataTransactionResult architectural_fault(
	const DataAccessRequest &request, DataFaultCause cause)
{
	DataTransactionResult result;
	result.status = DataTransactionStatus::ArchitecturalFault;
	result.fault = cause;
	result.dar = request.source.bits();
	result.store_fault = request.kind == AccessKind::DataWrite;
	result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static DataRejectCause validate_request(const DataAccessRequest &request)
{
	if (!request.source.well_formed_claim() ||
	    request.source.realm() != GuestRealm::Effective ||
	    request.source.encoding() != GuestEncoding::RealmNative)
		return DataRejectCause::InvalidClaim;
	if ((request.kind != AccessKind::DataRead &&
	     request.kind != AccessKind::DataWrite) ||
	    !access_kind_matches(request.source.intent(), request.kind))
		return DataRejectCause::UnsupportedKind;
	if (request.width != 1 && request.width != 2 &&
	    request.width != 4 && request.width != 8)
		return DataRejectCause::UnsupportedWidth;
	if (request.byte_order != GuestByteOrder::BigEndian &&
	    request.byte_order != GuestByteOrder::LittleEndian)
		return DataRejectCause::UnsupportedByteOrder;
	const uint64_t last = static_cast<uint64_t>(request.source.bits()) +
	                      static_cast<uint64_t>(request.width) - 1u;
	if (last > UINT32_MAX)
		return DataRejectCause::AddressOverflow;
	if ((request.source.bits() >> 12) !=
	    (static_cast<uint32_t>(last) >> 12))
		return DataRejectCause::CrossPage;
	return DataRejectCause::None;
}

static DataTransactionResult classify_walk_failure(
	const DataAccessRequest &request, paged_mmu_data_walk_status_t status)
{
	switch (status) {
	case PAGED_MMU_DATA_BACKEND_FAILURE:
		return rejected(request, DataRejectCause::BackendFailure);
	case PAGED_MMU_DATA_INVALID_ARGUMENT:
	case PAGED_MMU_DATA_DIRECT_STORE:
	case PAGED_MMU_DATA_TRANSLATION_MISS:
	case PAGED_MMU_DATA_PROTECTION:
		return rejected(request, DataRejectCause::EvidenceInvalid);
	case PAGED_MMU_DATA_RESOLVED_REAL:
	case PAGED_MMU_DATA_RESOLVED_BAT:
	case PAGED_MMU_DATA_RESOLVED_PTE:
		break;
	}
	return rejected(request, DataRejectCause::EvidenceInvalid);
}

static DataFaultCause nonpte_fault_cause(paged_mmu_data_walk_status_t status)
{
	switch (status) {
	case PAGED_MMU_DATA_TRANSLATION_MISS:
		return DataFaultCause::TranslationMiss;
	case PAGED_MMU_DATA_DIRECT_STORE:
		return DataFaultCause::DirectStore;
	case PAGED_MMU_DATA_PROTECTION:
		return DataFaultCause::Protection;
	default:
		return DataFaultCause::None;
	}
}

static bool same_nonpte_architectural_fault(
	const paged_mmu_data_walk_t &first,
	const paged_mmu_data_walk_t &second)
{
	if (first.status != second.status || first.ea != second.ea)
		return false;
	switch (first.status) {
	case PAGED_MMU_DATA_TRANSLATION_MISS:
		/* A miss has no selected owner. Snapshot equality plus a second miss is
		 * the complete negative observation; no numeric fallback is authority. */
		return true;
	case PAGED_MMU_DATA_DIRECT_STORE:
		return first.relevant_sr == second.relevant_sr &&
		       (second.relevant_sr & 0x80000000u) != 0;
	case PAGED_MMU_DATA_PROTECTION:
		/* This helper handles BAT protection only. A PTE owner has a separate
		 * R-before-DSI transaction because the fault itself mutates PTE1. */
		return first.bat_pair != 0xffu && second.bat_pair == first.bat_pair &&
		       first.pte_slot == 0xffu && second.pte_slot == 0xffu &&
		       first.pa == second.pa && first.pp == second.pp &&
		       first.bat_upper == second.bat_upper &&
		       first.bat_lower == second.bat_lower;
	default:
		return false;
	}
}

static DataTransactionResult complete_nonpte_architectural_fault(
	const DataAccessRequest &request, const paged_mmu_arch_state_t &state,
	const GuestDataMmuBackend &backend, const paged_mmu_data_walk_t &first)
{
	const DataFaultCause cause = nonpte_fault_cause(first.status);
	if (cause == DataFaultCause::None || !backend.arch_state_still_current)
		return rejected(request, DataRejectCause::BackendFailure);
	const DataArchStateRevalidation state_revalidation =
		backend.arch_state_still_current(backend.opaque, &state);
	if (state_revalidation == DataArchStateRevalidation::Failure)
		return rejected(request, DataRejectCause::BackendFailure);
	if (state_revalidation != DataArchStateRevalidation::Same)
		return rejected(request, DataRejectCause::SnapshotChanged);

	/* Fault delivery is itself a stateful outcome. Rewalk after authenticating
	 * the register snapshot so a miss that became mapped, a cleared T bit, or a
	 * changed BAT cannot be reported as the earlier guest fault. */
	paged_mmu_data_walk_t second;
	const paged_mmu_data_walk_status_t second_status = paged_mmu_walk_data(
		&state, request.source.bits(), request.kind == AccessKind::DataWrite,
		backend.read_phys_be32, backend.opaque, &second);
	if (second_status == PAGED_MMU_DATA_BACKEND_FAILURE)
		return rejected(request, DataRejectCause::BackendFailure);
	if (!same_nonpte_architectural_fault(first, second))
		return rejected(request, DataRejectCause::RouteChanged);
	return architectural_fault(request, cause);
}

static DataRejectCause endpoint_failure(DataEndpointStatus status)
{
	switch (status) {
	case DataEndpointStatus::Unsupported:
		return DataRejectCause::BackingUnsupported;
	case DataEndpointStatus::Span:
		return DataRejectCause::EndpointSpan;
	case DataEndpointStatus::ReadOnly:
		return DataRejectCause::ReadOnly;
	case DataEndpointStatus::Failure:
		return DataRejectCause::BackendFailure;
	case DataEndpointStatus::Resolved:
		break;
	}
	return DataRejectCause::EvidenceInvalid;
}

static TranslationRoute candidate_route(paged_mmu_data_walk_status_t status)
{
	switch (status) {
	case PAGED_MMU_DATA_RESOLVED_REAL:
		return TranslationRoute::RealModeIdentity;
	case PAGED_MMU_DATA_RESOLVED_BAT:
		return TranslationRoute::Bat;
	case PAGED_MMU_DATA_RESOLVED_PTE:
		return TranslationRoute::Pte;
	default:
		return TranslationRoute::Unresolved;
	}
}

static bool same_walk(const paged_mmu_data_walk_t &first,
	                  const paged_mmu_data_walk_t &second)
{
	if (first.status != second.status || first.ea != second.ea ||
	    first.pa != second.pa || first.relevant_sr != second.relevant_sr ||
	    first.selected_key != second.selected_key || first.pp != second.pp)
		return false;
	switch (first.status) {
	case PAGED_MMU_DATA_RESOLVED_REAL:
		return true;
	case PAGED_MMU_DATA_RESOLVED_BAT:
		return first.bat_pair == second.bat_pair &&
		       first.bat_upper == second.bat_upper &&
		       first.bat_lower == second.bat_lower;
	case PAGED_MMU_DATA_RESOLVED_PTE:
		return first.pte_secondary == second.pte_secondary &&
		       first.pte_slot == second.pte_slot &&
		       first.pte0_address == second.pte0_address &&
		       first.pte1_address == second.pte1_address &&
		       first.pte0 == second.pte0 &&
		       ((first.pte1 ^ second.pte1) & ~kPteRcMask) == 0;
	default:
		return false;
	}
}

static bool same_protected_pte(const paged_mmu_data_walk_t &first,
	                           const paged_mmu_data_walk_t &second)
{
	return first.status == PAGED_MMU_DATA_PROTECTION &&
	       second.status == PAGED_MMU_DATA_PROTECTION &&
	       first.pte_slot != 0xffu && second.pte_slot != 0xffu &&
	       first.ea == second.ea && first.pa == second.pa &&
	       first.relevant_sr == second.relevant_sr &&
	       first.selected_key == second.selected_key && first.pp == second.pp &&
	       first.pte_secondary == second.pte_secondary &&
	       first.pte_slot == second.pte_slot &&
	       first.pte0_address == second.pte0_address &&
	       first.pte1_address == second.pte1_address &&
	       first.pte0 == second.pte0 &&
	       ((first.pte1 ^ second.pte1) & ~kPteRcMask) == 0;
}

static DataTransactionResult complete_pte_protection_fault(
	const DataAccessRequest &request, const paged_mmu_arch_state_t &state,
	const GuestDataMmuBackend &backend, const paged_mmu_data_walk_t &first)
{
	/* MPC7400UM Table 5-8 requires a matched PTE protection violation to set
	 * R=Yes and C=No before DSI. This is deliberately distinct from a BAT
	 * protection fault, which owns no PTE and performs no memory update. Rewalk
	 * first so a remap cannot be mislabeled as the original architectural fault. */
	if (!backend.arch_state_still_current)
		return rejected(request, DataRejectCause::BackendFailure);
	const DataArchStateRevalidation state_revalidation =
		backend.arch_state_still_current(backend.opaque, &state);
	if (state_revalidation == DataArchStateRevalidation::Failure)
		return rejected(request, DataRejectCause::BackendFailure);
	if (state_revalidation != DataArchStateRevalidation::Same)
		return rejected(request, DataRejectCause::SnapshotChanged);

	paged_mmu_data_walk_t second;
	const paged_mmu_data_walk_status_t second_status = paged_mmu_walk_data(
		&state, request.source.bits(), request.kind == AccessKind::DataWrite,
		backend.read_phys_be32, backend.opaque, &second);
	if (second_status == PAGED_MMU_DATA_BACKEND_FAILURE)
		return rejected(request, DataRejectCause::BackendFailure);
	if (!same_protected_pte(first, second))
		return rejected(request, DataRejectCause::PteChanged);

	uint32_t current_pte1 = second.pte1;
	unsigned attempts = 0;
	while ((current_pte1 & kPteReferenced) == 0) {
		if (!backend.compare_exchange_pte1_be32)
			return rejected(request, DataRejectCause::BackendFailure);
		if (attempts++ >= kMaxRcCasAttempts)
			return rejected(request, DataRejectCause::RcRetryLimit);
		/* Never synthesize C for a denied store. Preserve an observed C bit from
		 * another agent, but this transaction requests R and R only. */
		const uint32_t desired = current_pte1 | kPteReferenced;
		uint32_t observed = current_pte1;
		const DataPteCasStatus cas = backend.compare_exchange_pte1_be32(
			backend.opaque, second.pte1_address, current_pte1, desired,
			&observed);
		if (cas == DataPteCasStatus::Failure)
			return rejected(request, DataRejectCause::BackendFailure);
		if (cas == DataPteCasStatus::Exchanged)
			break;
		if (((observed ^ current_pte1) & ~kPteRcMask) != 0)
			return rejected(request, DataRejectCause::PteChanged);
		current_pte1 = observed;
	}
	return architectural_fault(request, DataFaultCause::Protection);
}

static TranslationEvidenceCandidate make_candidate(
	const DataAccessRequest &request, const paged_mmu_arch_state_t &state,
	const paged_mmu_data_walk_t &walk, const DataEndpointToken &endpoint,
	uint32_t pte1, uint32_t rc_delta)
{
	TranslationEvidenceCandidate candidate;
	candidate.common.source = request.source;
	candidate.common.logical_ea = request.source.bits();
	candidate.common.resolved_pa = walk.pa;
	candidate.common.kind = request.kind;
	candidate.common.width = request.width;
	candidate.common.byte_order = request.byte_order;
	candidate.common.storage = endpoint.kind == DataEndpointKind::Mmio
		? GuestStorage::Mmio : GuestStorage::Memory;
	candidate.common.permission_claim = TranslationPermission::Allowed;
	candidate.common.page_crossing = false;
	candidate.common.snapshot_present = true;
	candidate.common.msr = state.msr;
	candidate.common.relevant_sr = walk.relevant_sr;
	candidate.common.sdr1 = state.sdr1;
	candidate.common.mapping_generation = state.mapping_generation;
	candidate.route = candidate_route(walk.status);
	if (candidate.route == TranslationRoute::Bat) {
		candidate.bat.present = true;
		candidate.bat.instruction_bank = false;
		candidate.bat.pair = walk.bat_pair;
		candidate.bat.upper = walk.bat_upper;
		candidate.bat.lower = walk.bat_lower;
	} else if (candidate.route == TranslationRoute::Pte) {
		candidate.pte.present = true;
		candidate.pte.pte0_address = walk.pte0_address;
		candidate.pte.pte1_address = walk.pte1_address;
		candidate.pte.pte0 = walk.pte0;
		candidate.pte.pte1 = pte1;
		candidate.pte.requested_rc_delta = rc_delta;
	}
	return candidate;
}

static uint64_t scalar_mask(uint8_t width)
{
	return width == 8 ? UINT64_MAX :
	       ((static_cast<uint64_t>(1) << (width * 8u)) - 1u);
}

DataTransactionResult guest_data_mmu_execute_untrusted(
	const DataAccessRequest &request, const paged_mmu_arch_state_t &state,
	const GuestDataMmuBackend &backend)
{
	const DataRejectCause validation = validate_request(request);
	if (validation != DataRejectCause::None)
		return rejected(request, validation);

	paged_mmu_data_walk_t first;
	const paged_mmu_data_walk_status_t first_status = paged_mmu_walk_data(
		&state, request.source.bits(), request.kind == AccessKind::DataWrite,
		backend.read_phys_be32, backend.opaque, &first);
	if (first_status == PAGED_MMU_DATA_PROTECTION && first.pte_slot != 0xffu)
		return complete_pte_protection_fault(request, state, backend, first);
	if (first_status == PAGED_MMU_DATA_TRANSLATION_MISS ||
	    first_status == PAGED_MMU_DATA_DIRECT_STORE ||
	    (first_status == PAGED_MMU_DATA_PROTECTION &&
	     first.bat_pair != 0xffu))
		return complete_nonpte_architectural_fault(request, state, backend, first);
	if (!resolved_status(first_status))
		return classify_walk_failure(request, first_status);

	if (!backend.classify_endpoint || !backend.arch_state_still_current ||
	    !backend.endpoint_still_current ||
	    (request.kind == AccessKind::DataRead && !backend.read_endpoint) ||
	    (request.kind == AccessKind::DataWrite && !backend.write_endpoint))
		return rejected(request, DataRejectCause::BackendFailure);

	DataEndpointToken endpoint;
	const DataEndpointStatus endpoint_status = backend.classify_endpoint(
		backend.opaque, first.pa, request.width,
		request.kind == AccessKind::DataWrite, &endpoint);
	if (endpoint_status != DataEndpointStatus::Resolved)
		return rejected(request, endpoint_failure(endpoint_status));
	if ((endpoint.kind != DataEndpointKind::Ram &&
	     endpoint.kind != DataEndpointKind::Rom &&
	     endpoint.kind != DataEndpointKind::Mmio) ||
	    endpoint.pa != first.pa || endpoint.width != request.width)
		return rejected(request, DataRejectCause::EvidenceInvalid);
	if (request.kind == AccessKind::DataWrite && endpoint.kind == DataEndpointKind::Rom)
		return rejected(request, DataRejectCause::ReadOnly);

	const DataArchStateRevalidation state_revalidation =
		backend.arch_state_still_current(backend.opaque, &state);
	if (state_revalidation == DataArchStateRevalidation::Failure)
		return rejected(request, DataRejectCause::BackendFailure);
	if (state_revalidation != DataArchStateRevalidation::Same)
		return rejected(request, DataRejectCause::SnapshotChanged);

	paged_mmu_data_walk_t second;
	const paged_mmu_data_walk_status_t second_status = paged_mmu_walk_data(
		&state, request.source.bits(), request.kind == AccessKind::DataWrite,
		backend.read_phys_be32, backend.opaque, &second);
	if (second_status == PAGED_MMU_DATA_BACKEND_FAILURE)
		return rejected(request, DataRejectCause::BackendFailure);
	if (!resolved_status(second_status) || !same_walk(first, second))
		return rejected(request,
			first.status == PAGED_MMU_DATA_RESOLVED_PTE
				? DataRejectCause::PteChanged : DataRejectCause::RouteChanged);

	const DataEndpointRevalidation endpoint_revalidation =
		backend.endpoint_still_current(backend.opaque, &endpoint);
	if (endpoint_revalidation == DataEndpointRevalidation::Failure)
		return rejected(request, DataRejectCause::BackendFailure);
	if (endpoint_revalidation != DataEndpointRevalidation::Same)
		return rejected(request, DataRejectCause::RouteChanged);

	const uint32_t required_rc = request.kind == AccessKind::DataWrite
		? kPteRcMask : kPteReferenced;
	uint32_t current_pte1 = second.pte1;
	uint32_t rc_delta = second.status == PAGED_MMU_DATA_RESOLVED_PTE
		? (required_rc & ~current_pte1) : 0u;
	TranslationEvidenceCandidate candidate = make_candidate(
		request, state, second, endpoint, current_pte1, rc_delta);
	if (validate_translation_evidence_candidate(candidate) !=
	    WitnessValidation::StructurallyComplete)
		return rejected(request, DataRejectCause::EvidenceInvalid);

	if (second.status == PAGED_MMU_DATA_RESOLVED_PTE) {
		unsigned attempts = 0;
		while (rc_delta != 0) {
			if (!backend.compare_exchange_pte1_be32)
				return rejected(request, DataRejectCause::BackendFailure);
			if (attempts++ >= kMaxRcCasAttempts)
				return rejected(request, DataRejectCause::RcRetryLimit);
			const uint32_t desired = current_pte1 | rc_delta;
			uint32_t observed = current_pte1;
			const DataPteCasStatus cas = backend.compare_exchange_pte1_be32(
				backend.opaque, second.pte1_address, current_pte1, desired,
				&observed);
			if (cas == DataPteCasStatus::Failure)
				return rejected(request, DataRejectCause::BackendFailure);
			if (cas == DataPteCasStatus::Exchanged)
				break;
			if (((observed ^ current_pte1) & ~kPteRcMask) != 0)
				return rejected(request, DataRejectCause::PteChanged);
			current_pte1 = observed;
			rc_delta = required_rc & ~current_pte1;
			candidate = make_candidate(request, state, second, endpoint,
			                           current_pte1, rc_delta);
			if (validate_translation_evidence_candidate(candidate) !=
			    WitnessValidation::StructurallyComplete)
				return rejected(request, DataRejectCause::EvidenceInvalid);
		}
	}

	DataTransactionResult result;
	result.status = DataTransactionStatus::Completed;
	result.dar = request.source.bits();
	result.store_fault = request.kind == AccessKind::DataWrite;
	result.candidate_present = true;
	result.candidate = candidate;
	if (request.kind == AccessKind::DataRead) {
		uint64_t value = 0;
		if (!backend.read_endpoint(backend.opaque, &endpoint,
		                           request.byte_order, &value))
			return rejected(request, DataRejectCause::BackendFailure,
			                DataTransactionStatus::Fatal);
		result.load_value = value & scalar_mask(request.width);
	} else {
		if (!backend.write_endpoint(backend.opaque, &endpoint,
		                            request.byte_order,
		                            request.store_value & scalar_mask(request.width)))
			return rejected(request, DataRejectCause::BackendFailure,
			                DataTransactionStatus::Fatal);
	}
	/* The injectable mechanism can retain structural evidence, but it cannot
	 * claim a live snapshot or mint authority. */
	result.witness = TranslationWitness::unresolved(candidate);
	return result;
}

} // namespace nkdr
} // namespace newsheep
