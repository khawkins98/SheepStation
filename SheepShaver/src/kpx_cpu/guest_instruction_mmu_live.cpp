/*
 * guest_instruction_mmu_live.cpp - Non-injectable live instruction fetch.
 *
 * CPU execution state is authoritative; PML is parity corroboration.  The
 * adapter admits only sealed registered RAM/ROM backing, uses RAM-only guest-BE
 * CAS for a PTE R update, and authenticates evidence only after a final exact
 * route and endpoint closure.  This file installs no CPU or JIT consumer.
 */
#include "guest_instruction_mmu_live.hpp"
#include "guest_data_mmu_live_platform.h"
#include "../machine/guest_instruction_mmu_backend.h"
#include "paged_mmu_live.h"

namespace newsheep {
namespace nkdr {
namespace {

static const uint32_t kPteReferenced = 0x00000100u;
static const uint32_t kPteChanged = 0x00000080u;
static const uint32_t kPteRcMask = kPteReferenced | kPteChanged;
static const uint64_t kRamEndpointIdentity = UINT64_C(0x52414d);
static const uint64_t kRomEndpointIdentity = UINT64_C(0x524f4d);

struct LiveInstructionContext {
	LiveInstructionContext()
		: cpu_snapshot(), pml_snapshot(), endpoint(), endpoint_receipt(),
		  endpoint_present(false), pte_mutated(false),
		  mutated_pte1_address(0), mutated_pte1_value(0),
		  fault_preflight(), fault_preflight_present(false) {}
	internal::GuestDataMmuCpuSnapshot cpu_snapshot;
	paged_mmu_arch_state_t pml_snapshot;
	InstructionEndpointToken endpoint;
	internal::GuestDataMmuReadableMemorySpanReceipt endpoint_receipt;
	bool endpoint_present;
	bool pte_mutated;
	uint32_t mutated_pte1_address;
	uint32_t mutated_pte1_value;
	paged_mmu_instruction_walk_t fault_preflight;
	bool fault_preflight_present;
};

static bool arch_state_equal(const paged_mmu_arch_state_t &a,
	                         const paged_mmu_arch_state_t &b)
{
	if (a.sdr1 != b.sdr1 || a.msr != b.msr ||
	    a.mapping_generation != b.mapping_generation)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (a.sr[i] != b.sr[i] || a.bat[i] != b.bat[i])
			return false;
	return true;
}

static bool cpu_pml_register_parity(const paged_mmu_arch_state_t &cpu,
	                                const paged_mmu_arch_state_t &pml)
{
	if (cpu.sdr1 != pml.sdr1 || cpu.msr != pml.msr)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (cpu.sr[i] != pml.sr[i] || cpu.bat[i] != pml.bat[i])
			return false;
	return true;
}

enum class LivePairStatus {
	Same,
	Changed,
	Failure
};

static LivePairStatus capture_live_pair(
	internal::GuestDataMmuCpuSnapshot *out_cpu,
	paged_mmu_arch_state_t *out_pml)
{
	if (!out_cpu || !out_pml ||
	    !internal::guest_data_mmu_live_capture_cpu_snapshot(out_cpu) ||
	    !pml_live_try_arch_state(out_pml))
		return LivePairStatus::Failure;
	if (!cpu_pml_register_parity(out_cpu->state, *out_pml))
		return LivePairStatus::Changed;
	/* CPU registers are the authority. PML contributes only its corroborating
	 * generation after exact architectural register parity has held. */
	out_cpu->state.mapping_generation = out_pml->mapping_generation;
	return LivePairStatus::Same;
}

static LivePairStatus live_pair_current(const LiveInstructionContext &context)
{
	internal::GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	const LivePairStatus status = capture_live_pair(&cpu, &pml);
	if (status != LivePairStatus::Same)
		return status;
	if (cpu.owner_cookie != context.cpu_snapshot.owner_cookie ||
	    cpu.scope_serial != context.cpu_snapshot.scope_serial ||
	    !arch_state_equal(cpu.state, context.cpu_snapshot.state) ||
	    !arch_state_equal(pml, context.pml_snapshot))
		return LivePairStatus::Changed;
	return LivePairStatus::Same;
}

static bool live_read_phys_be32(void *, uint32_t pa, uint32_t *out_value)
{
	internal::GuestDataMmuBe32RamWordReceipt receipt;
	if (!out_value ||
	    !internal::guest_data_mmu_live_capture_be32_ram_word(pa, &receipt) ||
	    !internal::guest_data_mmu_live_be32_ram_word_current(&receipt))
		return false;
	*out_value = receipt.value();
	return true;
}

static InstructionArchStateRevalidation live_arch_state_current(
	void *opaque, const paged_mmu_arch_state_t *expected)
{
	LiveInstructionContext *context =
		static_cast<LiveInstructionContext *>(opaque);
	if (!context || !expected ||
	    !arch_state_equal(*expected, context->cpu_snapshot.state))
		return InstructionArchStateRevalidation::Failure;
	const LivePairStatus status = live_pair_current(*context);
	if (status == LivePairStatus::Same)
		return InstructionArchStateRevalidation::Same;
	return status == LivePairStatus::Changed
		? InstructionArchStateRevalidation::Changed
		: InstructionArchStateRevalidation::Failure;
}

static InstructionEndpointStatus live_classify_endpoint(
	void *opaque, uint32_t pa, uint8_t width,
	InstructionEndpointToken *out_token)
{
	LiveInstructionContext *context =
		static_cast<LiveInstructionContext *>(opaque);
	if (!context || !out_token)
		return InstructionEndpointStatus::Failure;
	internal::GuestDataMmuReadableMemorySpanReceipt receipt;
	const internal::GuestDataMmuMemorySpanStatus status =
		internal::guest_data_mmu_live_capture_readable_memory_span(
			pa, width, &receipt);
	if (status == internal::GuestDataMmuMemorySpanStatus::Failure)
		return InstructionEndpointStatus::Failure;
	if (status != internal::GuestDataMmuMemorySpanStatus::Resolved)
		return InstructionEndpointStatus::Unsupported;

	InstructionEndpointToken token;
	if (receipt.kind() == internal::GuestDataMmuMemoryKind::Ram) {
		token.kind = InstructionEndpointKind::Ram;
		token.identity = kRamEndpointIdentity;
	} else if (receipt.kind() == internal::GuestDataMmuMemoryKind::Rom) {
		token.kind = InstructionEndpointKind::Rom;
		token.identity = kRomEndpointIdentity;
	} else {
		return InstructionEndpointStatus::Failure;
	}
	token.pa = pa;
	token.width = width;
	/* The sealed receipt, not this descriptive token field, owns geometry
	 * freshness. A nonzero value keeps malformed synthetic tokens distinct. */
	token.generation = 1;
	context->endpoint = token;
	context->endpoint_receipt = receipt;
	context->endpoint_present = true;
	*out_token = token;
	return InstructionEndpointStatus::Resolved;
}

static bool same_endpoint_token(const InstructionEndpointToken &a,
	                            const InstructionEndpointToken &b)
{
	return a.kind == b.kind && a.pa == b.pa && a.width == b.width &&
	       a.identity == b.identity && a.generation == b.generation;
}

static InstructionEndpointRevalidation live_endpoint_current(
	void *opaque, const InstructionEndpointToken *token)
{
	LiveInstructionContext *context =
		static_cast<LiveInstructionContext *>(opaque);
	if (!context || !token || !context->endpoint_present ||
	    !same_endpoint_token(*token, context->endpoint))
		return InstructionEndpointRevalidation::Failure;
	return internal::guest_data_mmu_live_readable_memory_span_current(
		       &context->endpoint_receipt)
		? InstructionEndpointRevalidation::Same
		: InstructionEndpointRevalidation::Changed;
}

static InstructionPteCasStatus live_compare_exchange_pte1_be32(
	void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed)
{
	LiveInstructionContext *context =
		static_cast<LiveInstructionContext *>(opaque);
	if (!context)
		return InstructionPteCasStatus::Failure;
	const internal::GuestDataMmuBe32RamCasStatus status =
		internal::guest_data_mmu_live_compare_exchange_be32_ram_word(
			pa, expected, desired, out_observed);
	if (status == internal::GuestDataMmuBe32RamCasStatus::Failure)
		return InstructionPteCasStatus::Failure;
	if (status == internal::GuestDataMmuBe32RamCasStatus::Mismatch)
		return InstructionPteCasStatus::Mismatch;
	context->pte_mutated = true;
	context->mutated_pte1_address = pa;
	context->mutated_pte1_value = desired;
	return InstructionPteCasStatus::Exchanged;
}

static bool live_read_endpoint_be32(
	void *opaque, const InstructionEndpointToken *token,
	uint32_t *out_value)
{
	LiveInstructionContext *context =
		static_cast<LiveInstructionContext *>(opaque);
	return context && out_value &&
	       live_endpoint_current(opaque, token) ==
	           InstructionEndpointRevalidation::Same &&
	       internal::guest_data_mmu_live_read_be32_memory_span(
	           &context->endpoint_receipt, out_value);
}

static InstructionTransactionResult failure_result(
	const InstructionFetchRequest &request, InstructionRejectCause cause,
	InstructionTransactionStatus status)
{
	InstructionTransactionResult result;
	result.status = status;
	result.reject = cause;
	result.fault_ea = request.source.bits();
	if (request.source.well_formed_claim())
		result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static InstructionTransactionResult rejected_result(
	const InstructionFetchRequest &request, InstructionRejectCause cause)
{
	return failure_result(request, cause, InstructionTransactionStatus::Rejected);
}

static InstructionTransactionResult fatal_result(
	const InstructionFetchRequest &request, InstructionRejectCause cause)
{
	return failure_result(request, cause, InstructionTransactionStatus::Fatal);
}

static InstructionTransactionResult closure_failure(
	const InstructionFetchRequest &request, InstructionRejectCause cause,
	const LiveInstructionContext &context)
{
	/* A successful PTE CAS is an architectural side effect. Once it occurred,
	 * loss of closure is fatal rather than a retryable reject. */
	return context.pte_mutated ? fatal_result(request, cause)
	                           : rejected_result(request, cause);
}

static uint32_t candidate_pteg_base(
	const TranslationEvidenceCandidate &candidate, bool secondary)
{
	const uint32_t vsid = candidate.common.relevant_sr & 0x00ffffffu;
	const uint32_t page_index = (candidate.common.logical_ea >> 12) & 0xffffu;
	const uint32_t htaborg = candidate.common.sdr1 & 0xffff0000u;
	const uint32_t htabmask = candidate.common.sdr1 & 0x1ffu;
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = (~hash) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

static bool candidate_pte_location(
	const TranslationEvidenceCandidate &candidate, bool *out_secondary,
	uint8_t *out_slot)
{
	if (!out_secondary || !out_slot)
		return false;
	unsigned matches = 0;
	for (unsigned secondary = 0; secondary < 2; ++secondary) {
		const uint32_t base = candidate_pteg_base(candidate, secondary != 0);
		if (candidate.pte.pte0_address < base)
			continue;
		const uint32_t offset = candidate.pte.pte0_address - base;
		if (offset < 64u && (offset & 7u) == 0) {
			*out_secondary = secondary != 0;
			*out_slot = static_cast<uint8_t>(offset >> 3);
			++matches;
		}
	}
	return matches == 1;
}

static InstructionRejectCause final_walk_problem(
	const TranslationEvidenceCandidate &candidate,
	const paged_mmu_arch_state_t &snapshot)
{
	paged_mmu_instruction_walk_t walk;
	const paged_mmu_instruction_walk_status_t status =
		paged_mmu_walk_instruction(
			&snapshot, candidate.common.logical_ea,
			live_read_phys_be32, 0, &walk);
	if (status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE)
		return InstructionRejectCause::BackendFailure;
	paged_mmu_instruction_walk_status_t expected =
		PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT;
	switch (candidate.route) {
	case TranslationRoute::RealModeIdentity:
		expected = PAGED_MMU_INSTRUCTION_RESOLVED_REAL;
		break;
	case TranslationRoute::Bat:
		expected = PAGED_MMU_INSTRUCTION_RESOLVED_BAT;
		break;
	case TranslationRoute::Pte:
		expected = PAGED_MMU_INSTRUCTION_RESOLVED_PTE;
		break;
	case TranslationRoute::Unresolved:
		return InstructionRejectCause::EvidenceInvalid;
	}
	if (status != expected || walk.ea != candidate.common.logical_ea ||
	    walk.pa != candidate.common.resolved_pa ||
	    walk.relevant_sr != candidate.common.relevant_sr ||
	    walk.protection_denied || walk.guarded)
		return InstructionRejectCause::RouteChanged;
	if (candidate.route == TranslationRoute::RealModeIdentity)
		return walk.pa == walk.ea ? InstructionRejectCause::None
		                          : InstructionRejectCause::RouteChanged;
	if (candidate.route == TranslationRoute::Bat) {
		return candidate.bat.present && candidate.bat.instruction_bank &&
		       walk.bat_pair == candidate.bat.pair &&
		       walk.bat_upper == candidate.bat.upper &&
		       walk.bat_lower == candidate.bat.lower &&
		       walk.pp == static_cast<uint8_t>(candidate.bat.lower & 3u)
			? InstructionRejectCause::None
			: InstructionRejectCause::RouteChanged;
	}

	bool expected_secondary = false;
	uint8_t expected_slot = 0xffu;
	if (!candidate_pte_location(candidate, &expected_secondary, &expected_slot))
		return InstructionRejectCause::EvidenceInvalid;
	if (walk.pte_secondary != expected_secondary ||
	    walk.pte_slot != expected_slot ||
	    walk.pte0_address != candidate.pte.pte0_address ||
	    walk.pte1_address != candidate.pte.pte1_address)
		return InstructionRejectCause::RouteChanged;
	const bool problem_state = (candidate.common.msr & 0x4000u) != 0;
	const uint8_t expected_key = static_cast<uint8_t>(problem_state
		? ((candidate.common.relevant_sr >> 29) & 1u)
		: ((candidate.common.relevant_sr >> 30) & 1u));
	if (walk.selected_key != expected_key ||
	    walk.pp != static_cast<uint8_t>(candidate.pte.pte1 & 3u))
		return InstructionRejectCause::RouteChanged;
	if (walk.pte0 != candidate.pte.pte0)
		return InstructionRejectCause::PteChanged;
	const uint32_t expected_pte1 =
		candidate.pte.pte1 | candidate.pte.requested_rc_delta;
	return walk.pte1 == expected_pte1 &&
	       (walk.pte1 & kPteReferenced) != 0
		? InstructionRejectCause::None
		: InstructionRejectCause::PteChanged;
}

static InstructionRejectCause final_candidate_problem(
	const TranslationEvidenceCandidate &candidate,
	LiveInstructionContext &context)
{
	if (validate_translation_evidence_candidate(candidate) !=
	    WitnessValidation::StructurallyComplete)
		return InstructionRejectCause::EvidenceInvalid;
	const LivePairStatus pair = live_pair_current(context);
	if (pair != LivePairStatus::Same)
		return pair == LivePairStatus::Changed
			? InstructionRejectCause::SnapshotChanged
			: InstructionRejectCause::BackendFailure;
	if (candidate.common.mapping_generation !=
	        context.cpu_snapshot.state.mapping_generation ||
	    candidate.common.msr != context.cpu_snapshot.state.msr ||
	    candidate.common.sdr1 != context.cpu_snapshot.state.sdr1)
		return InstructionRejectCause::SnapshotChanged;
	if (live_endpoint_current(&context, &context.endpoint) !=
	    InstructionEndpointRevalidation::Same)
		return InstructionRejectCause::RouteChanged;
	return final_walk_problem(candidate, context.cpu_snapshot.state);
}

static paged_mmu_instruction_walk_status_t fault_walk_status(
	InstructionFaultCause fault)
{
	switch (fault) {
	case InstructionFaultCause::TranslationMiss:
		return PAGED_MMU_INSTRUCTION_TRANSLATION_MISS;
	case InstructionFaultCause::Protection:
		return PAGED_MMU_INSTRUCTION_PROTECTION;
	case InstructionFaultCause::NoExecute:
		return PAGED_MMU_INSTRUCTION_NO_EXECUTE;
	case InstructionFaultCause::DirectStore:
		return PAGED_MMU_INSTRUCTION_DIRECT_STORE;
	case InstructionFaultCause::Guarded:
		return PAGED_MMU_INSTRUCTION_GUARDED;
	case InstructionFaultCause::None:
		return PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT;
	}
	return PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT;
}

static bool same_fault_walk(const paged_mmu_instruction_walk_t &first,
	                        const paged_mmu_instruction_walk_t &second)
{
	return first.status == second.status && first.ea == second.ea &&
	       first.pa == second.pa &&
	       first.relevant_sr == second.relevant_sr &&
	       first.selected_key == second.selected_key &&
	       first.pp == second.pp && first.bat_pair == second.bat_pair &&
	       first.pte_slot == second.pte_slot &&
	       first.bat_upper == second.bat_upper &&
	       first.bat_lower == second.bat_lower &&
	       first.pte0_address == second.pte0_address &&
	       first.pte1_address == second.pte1_address &&
	       first.pte0 == second.pte0 &&
	       ((first.pte1 ^ second.pte1) & ~kPteRcMask) == 0 &&
	       first.pte_secondary == second.pte_secondary &&
	       first.protection_denied == second.protection_denied &&
	       first.guarded == second.guarded;
}

static InstructionRejectCause final_fault_problem(
	const InstructionTransactionResult &result,
	LiveInstructionContext &context)
{
	const LivePairStatus pair = live_pair_current(context);
	if (pair != LivePairStatus::Same)
		return pair == LivePairStatus::Changed
			? InstructionRejectCause::SnapshotChanged
			: InstructionRejectCause::BackendFailure;
	paged_mmu_instruction_walk_t walk;
	const paged_mmu_instruction_walk_status_t status =
		paged_mmu_walk_instruction(
			&context.cpu_snapshot.state, result.fault_ea,
			live_read_phys_be32, 0, &walk);
	if (status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE)
		return InstructionRejectCause::BackendFailure;
	if (status != fault_walk_status(result.fault))
		return InstructionRejectCause::RouteChanged;
	/* A same-status replacement is not the same fault owner. PTE fault results
	 * deliberately carry no permission-Allowed candidate, so retain the exact
	 * live pre-walk privately and bind its slot/hash/key/RPN/attributes here. */
	if (!context.fault_preflight_present ||
	    !same_fault_walk(context.fault_preflight, walk))
		return context.fault_preflight.pte_slot != 0xffu ||
		       walk.pte_slot != 0xffu
			? InstructionRejectCause::PteChanged
			: InstructionRejectCause::RouteChanged;
	if (context.pte_mutated) {
		if ((result.fault != InstructionFaultCause::Protection &&
		     result.fault != InstructionFaultCause::Guarded) ||
		    walk.pte_slot == 0xffu ||
		    walk.pte1_address != context.mutated_pte1_address ||
		    walk.pte1 != context.mutated_pte1_value)
			return InstructionRejectCause::PteChanged;
		internal::GuestDataMmuBe32RamWordReceipt receipt;
		if (!internal::guest_data_mmu_live_capture_be32_ram_word(
		        context.mutated_pte1_address, &receipt) ||
		    receipt.value() != context.mutated_pte1_value ||
		    !internal::guest_data_mmu_live_be32_ram_word_current(&receipt))
			return InstructionRejectCause::PteChanged;
	}
	if ((result.fault == InstructionFaultCause::Protection ||
	     result.fault == InstructionFaultCause::Guarded) &&
	    walk.pte_slot != 0xffu && (walk.pte1 & kPteReferenced) == 0)
		return InstructionRejectCause::PteChanged;
	return InstructionRejectCause::None;
}

} // anonymous namespace

InstructionTransactionResult guest_instruction_mmu_execute_live(
	const InstructionFetchRequest &request)
{
	LiveInstructionContext context;
	const LivePairStatus pair = capture_live_pair(
		&context.cpu_snapshot, &context.pml_snapshot);
	if (pair == LivePairStatus::Failure)
		return rejected_result(request, InstructionRejectCause::BackendFailure);
	if (pair == LivePairStatus::Changed)
		return rejected_result(request, InstructionRejectCause::SnapshotChanged);

	GuestInstructionMmuBackend backend;
	backend.opaque = &context;
	backend.read_phys_be32 = live_read_phys_be32;
	backend.arch_state_still_current = live_arch_state_current;
	backend.classify_endpoint = live_classify_endpoint;
	backend.endpoint_still_current = live_endpoint_current;
	backend.compare_exchange_pte1_be32 = live_compare_exchange_pte1_be32;
	backend.read_endpoint_be32 = live_read_endpoint_be32;

	/* Preserve the exact selected fault owner without widening the public fault
	 * result into an Allowed candidate. Invalid requests still stop before any
	 * physical read, matching the pure transaction's admission boundary. */
	if (request.source.well_formed_claim() &&
	    request.source.realm() == GuestRealm::Effective &&
	    request.source.encoding() == GuestEncoding::RealmNative &&
	    request.source.intent() == AccessIntent::PpcFetch &&
	    request.kind == AccessKind::PpcInstructionFetch &&
	    request.width == 4u &&
	    request.byte_order == GuestByteOrder::BigEndian &&
	    (request.source.bits() & 3u) == 0) {
		const paged_mmu_instruction_walk_status_t status =
			paged_mmu_walk_instruction(
				&context.cpu_snapshot.state, request.source.bits(),
				live_read_phys_be32, 0, &context.fault_preflight);
		context.fault_preflight_present =
			status != PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT &&
			status != PAGED_MMU_INSTRUCTION_BACKEND_FAILURE;
	}

	InstructionTransactionResult result =
		guest_instruction_mmu_execute_untrusted(
			request, context.cpu_snapshot.state, backend);
	if (result.status == InstructionTransactionStatus::Completed) {
		if (!result.candidate_present)
			return closure_failure(
				request, InstructionRejectCause::EvidenceInvalid, context);
		const InstructionRejectCause problem =
			final_candidate_problem(result.candidate, context);
		if (problem != InstructionRejectCause::None)
			return closure_failure(request, problem, context);
		result.witness = TranslationWitness(
			result.candidate, WitnessState::Resolved);
		if (!result.witness.authenticated())
			return closure_failure(
				request, InstructionRejectCause::EvidenceInvalid, context);
	} else if (result.status ==
	           InstructionTransactionStatus::ArchitecturalFault) {
		const InstructionRejectCause problem =
			final_fault_problem(result, context);
		if (problem != InstructionRejectCause::None)
			return closure_failure(request, problem, context);
	} else if (context.pte_mutated) {
		/* No retry may hide an R update followed by an unexpected late failure. */
		return fatal_result(
			request, result.reject == InstructionRejectCause::None
				? InstructionRejectCause::EvidenceInvalid : result.reject);
	}
	return result;
}

} // namespace nkdr
} // namespace newsheep
