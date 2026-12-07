#include "namespace_admission.h"
#include "ns_nk_copy_access.h"
#include "ppc_memory_realm.h"

namespace newsheep {
namespace admission {
namespace {

bool valid_span(uint32_t ea, uint32_t width, VmDataAccessKind access)
{
	return width != 0 && width <= 32 &&
		uint64_t(ea) + width <= UINT64_C(0x100000000) &&
		(access == VM_DATA_READ || access == VM_DATA_WRITE);
}

AdmissionResult refused(AdmissionStatus status)
{
	return {status, {VM_DATA_FATAL, 0}};
}

// Separate from the public span API so the fixed guard can be exercised with
// 65 direct wrapper requests in a same-TU component fixture. The real walker
// makes at most 17 requests/page, hence 34 here; do not lower a public budget
// to manufacture coverage of an otherwise unreachable exhaustion outcome.
struct BudgetReader {
	paged_mmu_read_be32_fn reader;
	void *opaque;
	uint32_t attempted_reads;
	bool exhausted;
};

bool budget_read_be32(void *opaque, uint32_t pa, uint32_t *out_value)
{
	BudgetReader &budget = *static_cast<BudgetReader *>(opaque);
	if (budget.attempted_reads >= 64) {
		budget.exhausted = true;
		return false;
	}
	if (!budget.reader)
		return false;
	// Charge failed physical reader calls too. A refused 65th wrapper request
	// performs no physical reader call and cannot smuggle out a success value.
	++budget.attempted_reads;
	return budget.reader(budget.opaque, pa, out_value);
}

} // namespace

AdmissionResult classify(const AdmissionRequest &request)
{
	const VmDataRealmRequest &r = request.realm;
	if (!valid_span(r.ea, r.width, r.access) ||
	    (r.mmio != MMIO_SPAN_ABSENT && r.mmio != MMIO_SPAN_RESOLVED &&
	     r.mmio != MMIO_SPAN_INVALID))
		return refused(AdmissionStatus::UnsupportedSpan);
	if (!request.representations_available)
		return refused(AdmissionStatus::UnavailableContext);
	const bool arena = NsPpcIsArenaInstruction(r.instruction_pc,
	                                         request.emulator_ready);
	if (arena != r.arena_context)
		return refused(AdmissionStatus::UnavailableContext);
	if (!arena) {
		// The existing table authenticates bytes/family; the explicit two-site
		// narrowing prevents its other 55 entries from widening this unit.
		if (r.instruction_pc != 0x500f50f4u && r.instruction_pc != 0x500f5108u)
			return refused(AdmissionStatus::UnsupportedExecution);
		const NsNkCopyAccessAdmission site = NsNkCopyAccessClassify(
			r.instruction_pc, request.opcode, request.family_v0227);
		if (site.status != NsNkCopyAccessStatus::Authenticated ||
		    site.width != 16 || site.update ||
		    site.write != (r.access == VM_DATA_WRITE))
			return refused(AdmissionStatus::UnsupportedExecution);
		if (r.width != 16 || (r.ea & 15u) != 0 || !r.atomic)
			return refused(AdmissionStatus::UnsupportedSpan);
	}

	// Preserve the real classifier and all its precedence, including the
	// intent-independent identity hint used by arena treatment branches.
	// Only the final ordinary native DR1 branch changes. In particular a
	// non-arena subpage shadow CANONICAL result is preserved, not relabelled.
	const VmDataRealmResult existing = VmDataRealmClassify(r);
	const bool ordinary_tail = !arena && r.mmio == MMIO_SPAN_ABSENT &&
		!NsVmForgeDataContains(r.ea, r.width) &&
		!NsVmEmuLowmemContains(r.ea, r.width) &&
		(r.msr & 0x10u) != 0 &&
		!(r.shadow_active && NsVmShadowUseEmu(r.shadow, r.msr, r.ea, r.width));
	if (ordinary_tail)
		return refused(AdmissionStatus::ArchitecturalEvaluationRequired);
	return {AdmissionStatus::PreservedDisposition, existing};
}

SpanEvaluation evaluate_span(const paged_mmu_arch_state_t *state,
	uint32_t ea, uint32_t width, VmDataAccessKind access,
	paged_mmu_read_be32_fn reader, void *reader_opaque)
{
	SpanEvaluation result = {};
	result.status = EvaluationStatus::InvalidInput;
	result.first_failure = 0xff;
	if (!state || !valid_span(ea, width, access))
		return result;
	// Freeze the supplied architectural input, not a live CPU. This provides
	// no cache/lifetime certificate for a later access or for mutable PTE bytes.
	const paged_mmu_arch_state_t snapshot = *state;
	BudgetReader budget = {reader, reader_opaque, 0, false};
	uint32_t remaining = width;
	bool all_identity = true;
	while (remaining != 0 && result.range_count < 2) {
		const uint8_t index = result.range_count++;
		SpanRange &range = result.ranges[index];
		range.ea = ea;
		const uint32_t page_remaining = 0x1000u - (ea & 0xfffu);
		range.width = remaining < page_remaining ? remaining : page_remaining;
		const paged_mmu_data_walk_status_t status = paged_mmu_walk_data(
			&snapshot, ea, access == VM_DATA_WRITE,
			reader ? budget_read_be32 : nullptr, &budget, &range.walk);
		result.attempted_reads = budget.attempted_reads;
		if (status != PAGED_MMU_DATA_RESOLVED_REAL &&
		    status != PAGED_MMU_DATA_RESOLVED_BAT &&
		    status != PAGED_MMU_DATA_RESOLVED_PTE) {
			result.first_failure = index;
			if (budget.exhausted)
				result.status = EvaluationStatus::ReaderBudgetFailure;
			else if (status == PAGED_MMU_DATA_BACKEND_FAILURE)
				result.status = EvaluationStatus::ReaderFailure;
			else if (status == PAGED_MMU_DATA_INVALID_ARGUMENT)
				result.status = EvaluationStatus::InvalidInput;
			else
				result.status = EvaluationStatus::ArchitecturalFault;
			return result;
		}
		all_identity = all_identity && range.walk.pa == ea;
		remaining -= range.width;
		// A final byte at ffffffff is valid; do not wrap to start another walk.
		if (remaining)
			ea += range.width;
	}
	if (remaining != 0)
		return result; // defensive: validated <=32-byte spans need <=2 pages
	result.status = all_identity ? EvaluationStatus::PermittedIdentity
	                             : EvaluationStatus::PermittedTranslation;
	return result;
}

} // namespace admission
} // namespace newsheep
