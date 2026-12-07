/*
 * guest_instruction_mmu.cpp - Pure canonical PPC instruction transaction.
 *
 * Architecture order is translation, fault ownership, backing admission,
 * exact rewalk, PTE R update, then one bounded big-endian word read.  Synthetic
 * callbacks make this exhaustively testable, but never confer live authority.
 */
#include "guest_instruction_mmu_backend.h"

#include <limits.h>

namespace newsheep {
namespace nkdr {
namespace {

static const uint32_t kPteReferenced = 0x00000100u;
static const uint32_t kPteChanged = 0x00000080u;
static const uint32_t kPteRcMask = kPteReferenced | kPteChanged;
static const unsigned kMaxRcCasAttempts = 4;

static InstructionRejectCause validate_request(
	const InstructionFetchRequest &request)
{
	if (!request.source.well_formed_claim() ||
	    request.source.realm() != GuestRealm::Effective ||
	    request.source.encoding() != GuestEncoding::RealmNative ||
	    request.source.intent() != AccessIntent::PpcFetch)
		return InstructionRejectCause::InvalidClaim;
	if (request.kind != AccessKind::PpcInstructionFetch ||
	    !access_kind_matches(request.source.intent(), request.kind))
		return InstructionRejectCause::UnsupportedKind;
	if (request.width != 4u)
		return InstructionRejectCause::UnsupportedWidth;
	if (request.byte_order != GuestByteOrder::BigEndian)
		return InstructionRejectCause::UnsupportedByteOrder;
	const uint64_t last = static_cast<uint64_t>(request.source.bits()) +
	                      request.width - 1u;
	if (last > UINT32_MAX)
		return InstructionRejectCause::AddressOverflow;
	if ((request.source.bits() >> 12) !=
	    (static_cast<uint32_t>(last) >> 12))
		return InstructionRejectCause::CrossPage;
	if ((request.source.bits() & 3u) != 0)
		return InstructionRejectCause::Unaligned;
	return InstructionRejectCause::None;
}

static InstructionTransactionResult failure_result(
	const InstructionFetchRequest &request, InstructionRejectCause cause,
	InstructionTransactionStatus status = InstructionTransactionStatus::Rejected)
{
	InstructionTransactionResult result;
	result.status = status;
	result.reject = cause;
	result.fault_ea = request.source.bits();
	if (request.source.well_formed_claim())
		result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static InstructionTransactionResult architectural_fault(
	const InstructionFetchRequest &request, InstructionFaultCause cause)
{
	InstructionTransactionResult result;
	result.status = InstructionTransactionStatus::ArchitecturalFault;
	result.fault = cause;
	result.fault_ea = request.source.bits();
	result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static bool resolved_status(paged_mmu_instruction_walk_status_t status)
{
	return status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
	       status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT ||
	       status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE;
}

static InstructionFaultCause walk_fault_cause(
	paged_mmu_instruction_walk_status_t status)
{
	switch (status) {
	case PAGED_MMU_INSTRUCTION_TRANSLATION_MISS:
		return InstructionFaultCause::TranslationMiss;
	case PAGED_MMU_INSTRUCTION_PROTECTION:
		return InstructionFaultCause::Protection;
	case PAGED_MMU_INSTRUCTION_NO_EXECUTE:
		return InstructionFaultCause::NoExecute;
	case PAGED_MMU_INSTRUCTION_DIRECT_STORE:
		return InstructionFaultCause::DirectStore;
	case PAGED_MMU_INSTRUCTION_GUARDED:
		return InstructionFaultCause::Guarded;
	default:
		return InstructionFaultCause::None;
	}
}

static InstructionTransactionResult classify_walk_failure(
	const InstructionFetchRequest &request,
	paged_mmu_instruction_walk_status_t status)
{
	if (status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE)
		return failure_result(request, InstructionRejectCause::BackendFailure);
	return failure_result(request, InstructionRejectCause::EvidenceInvalid);
}

/* Exact route identity ignores only R/C, the two PTE1 fields hardware may set
 * concurrently without changing translation. Retaining protection+guarded
 * attributes makes a combined denied/G PTE stable across the second walk. */
static bool same_walk(const paged_mmu_instruction_walk_t &first,
	                  const paged_mmu_instruction_walk_t &second)
{
	if (first.status != second.status || first.ea != second.ea ||
	    first.pa != second.pa || first.relevant_sr != second.relevant_sr ||
	    first.selected_key != second.selected_key || first.pp != second.pp ||
	    first.bat_pair != second.bat_pair ||
	    first.pte_slot != second.pte_slot ||
	    first.bat_upper != second.bat_upper ||
	    first.bat_lower != second.bat_lower ||
	    first.pte0_address != second.pte0_address ||
	    first.pte1_address != second.pte1_address ||
	    first.pte0 != second.pte0 ||
	    ((first.pte1 ^ second.pte1) & ~kPteRcMask) != 0 ||
	    first.pte_secondary != second.pte_secondary ||
	    first.protection_denied != second.protection_denied ||
	    first.guarded != second.guarded)
		return false;
	return true;
}

static InstructionRejectCause revalidate_state(
	const InstructionFetchRequest &request,
	const paged_mmu_arch_state_t &state,
	const GuestInstructionMmuBackend &backend,
	const paged_mmu_instruction_walk_t &first,
	paged_mmu_instruction_walk_t *out_second)
{
	if (!backend.arch_state_still_current || !out_second)
		return InstructionRejectCause::BackendFailure;
	const InstructionArchStateRevalidation current =
		backend.arch_state_still_current(backend.opaque, &state);
	if (current == InstructionArchStateRevalidation::Failure)
		return InstructionRejectCause::BackendFailure;
	if (current != InstructionArchStateRevalidation::Same)
		return InstructionRejectCause::SnapshotChanged;

	const paged_mmu_instruction_walk_status_t second_status =
		paged_mmu_walk_instruction(&state, request.source.bits(),
		                           backend.read_phys_be32, backend.opaque,
		                           out_second);
	if (second_status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE)
		return InstructionRejectCause::BackendFailure;
	if (!same_walk(first, *out_second))
		return first.pte_slot != 0xffu
			? InstructionRejectCause::PteChanged
			: InstructionRejectCause::RouteChanged;
	return InstructionRejectCause::None;
}

/* Request R and R only. The returned base/delta describe the final structural
 * evidence: an R/C-only mismatch may change the base word, while any other
 * difference is a remap and therefore cannot authorize this transaction. */
static InstructionRejectCause ensure_pte_referenced(
	const GuestInstructionMmuBackend &backend,
	const paged_mmu_instruction_walk_t &walk,
	uint32_t *out_pte1, uint32_t *out_delta, bool *out_mutated)
{
	if (!out_pte1 || !out_delta || !out_mutated || walk.pte_slot == 0xffu)
		return InstructionRejectCause::EvidenceInvalid;
	*out_mutated = false;
	uint32_t current_pte1 = walk.pte1;
	uint32_t delta = kPteReferenced & ~current_pte1;
	unsigned attempts = 0;
	while (delta != 0) {
		if (!backend.compare_exchange_pte1_be32)
			return InstructionRejectCause::BackendFailure;
		if (attempts++ >= kMaxRcCasAttempts)
			return InstructionRejectCause::RcRetryLimit;
		const uint32_t desired = current_pte1 | delta;
		uint32_t observed = current_pte1;
		const InstructionPteCasStatus cas =
			backend.compare_exchange_pte1_be32(
				backend.opaque, walk.pte1_address, current_pte1, desired,
				&observed);
		if (cas == InstructionPteCasStatus::Failure)
			return InstructionRejectCause::BackendFailure;
		if (cas == InstructionPteCasStatus::Exchanged) {
			*out_mutated = true;
			break;
		}
		if (((observed ^ current_pte1) & ~kPteRcMask) != 0)
			return InstructionRejectCause::PteChanged;
		current_pte1 = observed;
		delta = kPteReferenced & ~current_pte1;
	}
	*out_pte1 = current_pte1;
	*out_delta = delta;
	return InstructionRejectCause::None;
}

static TranslationRoute candidate_route(
	paged_mmu_instruction_walk_status_t status)
{
	switch (status) {
	case PAGED_MMU_INSTRUCTION_RESOLVED_REAL:
		return TranslationRoute::RealModeIdentity;
	case PAGED_MMU_INSTRUCTION_RESOLVED_BAT:
		return TranslationRoute::Bat;
	case PAGED_MMU_INSTRUCTION_RESOLVED_PTE:
		return TranslationRoute::Pte;
	default:
		return TranslationRoute::Unresolved;
	}
}

static TranslationEvidenceCandidate make_candidate(
	const InstructionFetchRequest &request,
	const paged_mmu_arch_state_t &state,
	const paged_mmu_instruction_walk_t &walk,
	uint32_t pte1, uint32_t rc_delta)
{
	TranslationEvidenceCandidate candidate;
	candidate.common.source = request.source;
	candidate.common.logical_ea = request.source.bits();
	candidate.common.resolved_pa = walk.pa;
	candidate.common.kind = request.kind;
	candidate.common.width = request.width;
	candidate.common.byte_order = request.byte_order;
	candidate.common.storage = GuestStorage::Memory;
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
		candidate.bat.instruction_bank = true;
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

static InstructionRejectCause endpoint_failure(
	InstructionEndpointStatus status)
{
	switch (status) {
	case InstructionEndpointStatus::Unsupported:
		return InstructionRejectCause::BackingUnsupported;
	case InstructionEndpointStatus::Span:
		return InstructionRejectCause::EndpointSpan;
	case InstructionEndpointStatus::Failure:
		return InstructionRejectCause::BackendFailure;
	case InstructionEndpointStatus::Resolved:
		break;
	}
	return InstructionRejectCause::EvidenceInvalid;
}

} // anonymous namespace

InstructionTransactionResult guest_instruction_mmu_execute_untrusted(
	const InstructionFetchRequest &request,
	const paged_mmu_arch_state_t &state,
	const GuestInstructionMmuBackend &backend)
{
	const InstructionRejectCause validation = validate_request(request);
	if (validation != InstructionRejectCause::None)
		return failure_result(request, validation);

	paged_mmu_instruction_walk_t first;
	const paged_mmu_instruction_walk_status_t first_status =
		paged_mmu_walk_instruction(&state, request.source.bits(),
		                           backend.read_phys_be32, backend.opaque, &first);
	const InstructionFaultCause first_fault = walk_fault_cause(first_status);
	if (first_fault != InstructionFaultCause::None) {
		paged_mmu_instruction_walk_t second;
		const InstructionRejectCause current = revalidate_state(
			request, state, backend, first, &second);
		if (current != InstructionRejectCause::None)
			return failure_result(request, current);

		/* MPC7400UM Table 5-8: a selected PTE sets R before either a
		 * protection ISI or the later WIMG[Guarded] instruction-storage
		 * rejection. A combined denied+Guarded PTE is status-owned by
		 * PROTECTION. N, T, miss, and BAT-owned faults have no PTE to update. */
		if ((first_status == PAGED_MMU_INSTRUCTION_PROTECTION ||
		     first_status == PAGED_MMU_INSTRUCTION_GUARDED) &&
		    second.pte_slot != 0xffu) {
			uint32_t pte1 = second.pte1;
			uint32_t delta = 0;
			bool mutated = false;
			const InstructionRejectCause rc = ensure_pte_referenced(
				backend, second, &pte1, &delta, &mutated);
			if (rc != InstructionRejectCause::None)
				return failure_result(request, rc);
		}
		return architectural_fault(request, first_fault);
	}
	if (!resolved_status(first_status))
		return classify_walk_failure(request, first_status);

	if (!backend.classify_endpoint || !backend.arch_state_still_current ||
	    !backend.endpoint_still_current || !backend.read_endpoint_be32)
		return failure_result(request, InstructionRejectCause::BackendFailure);

	InstructionEndpointToken endpoint;
	const InstructionEndpointStatus endpoint_status =
		backend.classify_endpoint(backend.opaque, first.pa, request.width,
		                          &endpoint);
	if (endpoint_status != InstructionEndpointStatus::Resolved)
		return failure_result(request, endpoint_failure(endpoint_status));
	if ((endpoint.kind != InstructionEndpointKind::Ram &&
	     endpoint.kind != InstructionEndpointKind::Rom &&
	     endpoint.kind != InstructionEndpointKind::Mmio) ||
	    endpoint.pa != first.pa || endpoint.width != request.width)
		return failure_result(request, InstructionRejectCause::EvidenceInvalid);
	/* Instruction fetch never invokes an MMIO read, even when a synthetic or
	 * future live backend can resolve a strict MMIO span. */
	if (endpoint.kind == InstructionEndpointKind::Mmio)
		return failure_result(request,
		                      InstructionRejectCause::BackingUnsupported);

	paged_mmu_instruction_walk_t second;
	InstructionRejectCause current = revalidate_state(
		request, state, backend, first, &second);
	if (current != InstructionRejectCause::None)
		return failure_result(request, current);
	const InstructionEndpointRevalidation endpoint_current =
		backend.endpoint_still_current(backend.opaque, &endpoint);
	if (endpoint_current == InstructionEndpointRevalidation::Failure)
		return failure_result(request, InstructionRejectCause::BackendFailure);
	if (endpoint_current != InstructionEndpointRevalidation::Same)
		return failure_result(request, InstructionRejectCause::RouteChanged);

	uint32_t pte1 = second.pte1;
	uint32_t rc_delta = second.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE
		? (kPteReferenced & ~pte1) : 0u;
	TranslationEvidenceCandidate candidate = make_candidate(
		request, state, second, pte1, rc_delta);
	/* Validate all non-live evidence before the only possible mutation. A bad
	 * candidate can therefore never leave R behind while reporting Rejected. */
	if (validate_translation_evidence_candidate(candidate) !=
	    WitnessValidation::StructurallyComplete)
		return failure_result(request, InstructionRejectCause::EvidenceInvalid);

	bool pte_mutated = false;
	if (second.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE) {
		current = ensure_pte_referenced(
			backend, second, &pte1, &rc_delta, &pte_mutated);
		if (current != InstructionRejectCause::None)
			return failure_result(request, current);
		candidate = make_candidate(
			request, state, second, pte1, rc_delta);
		if (validate_translation_evidence_candidate(candidate) !=
		    WitnessValidation::StructurallyComplete)
			return failure_result(
				request, InstructionRejectCause::EvidenceInvalid,
				pte_mutated ? InstructionTransactionStatus::Fatal
				            : InstructionTransactionStatus::Rejected);
	}

	uint32_t opcode = 0;
	if (!backend.read_endpoint_be32(backend.opaque, &endpoint, &opcode))
		return failure_result(request, InstructionRejectCause::BackendFailure,
		                      InstructionTransactionStatus::Fatal);

	InstructionTransactionResult result;
	result.status = InstructionTransactionStatus::Completed;
	result.fault_ea = request.source.bits();
	result.opcode = opcode;
	result.candidate_present = true;
	result.candidate = candidate;
	result.witness = TranslationWitness::unresolved(candidate);
	return result;
}

} // namespace nkdr
} // namespace newsheep
