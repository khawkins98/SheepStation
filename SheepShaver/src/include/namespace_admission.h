#ifndef NS_NAMESPACE_ADMISSION_H
#define NS_NAMESPACE_ADMISSION_H

#include "paged_mmu.h"
#include "vm_data_realm.h"

namespace newsheep {
namespace admission {

// Pure machine-layer policy. No live state, payload or guest exception
// is consumed here. The caller must supply current representation facts, not
// treat publication history or a cached result as continuing authority.
struct AdmissionRequest {
	VmDataRealmRequest realm;
	uint32_t opcode;
	bool family_v0227;
	bool emulator_ready;
	bool representations_available;
};

enum class AdmissionStatus {
	PreservedDisposition,
	ArchitecturalEvaluationRequired,
	UnsupportedExecution,
	UnsupportedSpan,
	UnavailableContext
};

struct AdmissionResult {
	AdmissionStatus status;
	// Valid only for PreservedDisposition; in particular CANONICAL_SLOW here
	// may be existing semantic shadow planning, not ordinary PPC admission.
	VmDataRealmResult disposition;
};

// Supports current arena context and only the two authenticated v02.27 native
// vector pins. Native requests must carry aligned EA, width 16, matching intent
// and atomic=true (the existing classifier's composite/MMIO exclusion flag).
// Unsupported requests never inherit eligibility from a neighbouring opcode.
AdmissionResult classify(const AdmissionRequest &request);

enum class EvaluationStatus {
	PermittedIdentity,
	PermittedTranslation,
	ArchitecturalFault,
	InvalidInput,
	ReaderFailure,
	ReaderBudgetFailure
};

struct SpanRange {
	uint32_t ea;
	uint32_t width;
	paged_mmu_data_walk_t walk;
};

struct SpanEvaluation {
	EvaluationStatus status;
	SpanRange ranges[2];
	// Includes the failing range, if any; no later range has been evaluated.
	uint8_t range_count;
	uint8_t first_failure; // 0xff when no range failed (also for invalid input)
	uint32_t attempted_reads; // underlying reader calls, including failed calls
};

// Immutable snapshot + explicit translation-word reader only. Width 1..32 can
// touch at most two 4-KiB pages. Each range retains its own PA/typed result;
// PermittedTranslation does not imply physically contiguous subranges.
// A permitted result is NOT a direct-host-access certificate: endpoint checks,
// PTE R/C, revalidation, payload commit and fault delivery remain elsewhere.
// Fixed 64-reader-call ceiling; current walker needs at most 34. Its exhaustion
// path is defensive and cannot presently be reached through this public API.
SpanEvaluation evaluate_span(const paged_mmu_arch_state_t *state,
	uint32_t ea, uint32_t width, VmDataAccessKind access,
	paged_mmu_read_be32_fn reader, void *reader_opaque);

} // namespace admission
} // namespace newsheep

#endif
