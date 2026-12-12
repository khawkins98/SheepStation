/*
 * Private live ISI authority and non-mutating delivery-plan contract.
 *
 * A caller supplies only one typed instruction-fetch request.  Runtime
 * identity, CPU state, NanoKernel table/vector/code, physical geometry, and
 * the canonical fetch result are obtained internally.  No caller-created
 * fault or handler address can enter this interface.
 */
#ifndef GUEST_ISI_LIVE_H
#define GUEST_ISI_LIVE_H

#include "guest_instruction_mmu.hpp"

#include <stdint.h>

namespace newsheep {
namespace nkdr {
namespace internal {

enum class GuestIsiLiveOutcomeStatus : uint8_t {
	Invalid = 0,
	PreflightRejected,
	Completed,
	FaultPrepared,
	TransactionRejected,
	TransactionFatal,
	PostTransactionFatal
};

enum class GuestIsiLiveRejectCause : uint8_t {
	None = 0,
	UnsupportedRuntime,
	SnapshotUnavailable,
	SnapshotChanged,
	RouteInvalid,
	GeometryInvalid,
	VectorInvalid,
	HandlerInvalid,
	RequestMismatch,
	FaultInvalid,
	ResultInvalid,
	/* Foreign realm (guest_vec_route.h): the physical vector stub or the foreign
	 * table slot did not check out.  Fatal: never handed to the NanoKernel route. */
	GuestVectorRefused
};

/* Cache only the explicit process intent.  CPU initialization needs this
 * before PatchROM publishes the sealed family contract so it can provision
 * the corroborating PML shadow without treating that early intent as route
 * authority.  The execution query always re-reads the current authority. */
bool guest_isi_live_route_requested(void);
bool guest_isi_live_route_authorized(void);
bool guest_isi_live_route_enabled(void);
/* Read-only witness data, with the XLATE latch and ROM seal reported separately. */
struct GuestIsiLiveAdmissionSnapshot {
	bool xlate_admitted;
	bool rom_authorized;
};
GuestIsiLiveAdmissionSnapshot guest_isi_live_admission_snapshot(void);
/* #1621 S3 PR1 (NS_M18_XLATE): admit the interpreter's ITLB misses to this route on a
 * run where it is otherwise off (VM off, NS_GUEST_INSTRUCTION_MMU unset).  True iff the
 * ROM family's ISI recipe exists; then sets the XLATE-only authority.  CPU thread. */
bool guest_isi_live_xlate_admit(void);
/* Withdraw the XLATE-only grant at machine restart, without changing the ROM seal. */
void guest_isi_live_xlate_reset_boot(void);

class GuestIsiLiveOutcome;

/* Values for a later atomic CPU application. Construction is private: this
 * checkpoint stages but never writes SPRG1/2, SRR0/1, MSR, or PC. */
class GuestIsiLiveDeliveryPlan {
public:
	GuestIsiLiveDeliveryPlan()
		: staged_(false), guest_vector_(false), sprg1_(0), sprg2_(0), srr0_(0),
		  srr1_(0), msr_(0), handler_pc_(0) {}

	bool staged() const { return staged_; }
	/* Foreign realm: handler_pc is the PHYSICAL vector (0x400) and the guest's own
	 * stub saves r1/LR, so the applier must NOT write SPRG1/SPRG2 (sprg1/2 are 0). */
	bool guest_vector() const { return guest_vector_; }
	uint32_t sprg1() const { return sprg1_; }
	uint32_t sprg2() const { return sprg2_; }
	uint32_t srr0() const { return srr0_; }
	uint32_t srr1() const { return srr1_; }
	uint32_t msr() const { return msr_; }
	uint32_t handler_pc() const { return handler_pc_; }

private:
	GuestIsiLiveDeliveryPlan(uint32_t sprg1, uint32_t sprg2,
	                         uint32_t srr0, uint32_t srr1,
	                         uint32_t msr, uint32_t handler_pc,
	                         bool guest_vector = false)
		: staged_(true), guest_vector_(guest_vector), sprg1_(sprg1),
		  sprg2_(sprg2), srr0_(srr0), srr1_(srr1), msr_(msr),
		  handler_pc_(handler_pc) {}

	friend class GuestIsiLiveOutcome;
	friend GuestIsiLiveOutcome guest_isi_live_execute(
		const InstructionFetchRequest &);

	bool staged_;
	bool guest_vector_;
	uint32_t sprg1_;
	uint32_t sprg2_;
	uint32_t srr0_;
	uint32_t srr1_;
	uint32_t msr_;
	uint32_t handler_pc_;
};

/* The transaction result is present only after the internal canonical fetch
 * was actually called.  Preflight rejection therefore carries no fabricated
 * result, and every non-FaultPrepared outcome carries no delivery plan. */
class GuestIsiLiveOutcome {
public:
	GuestIsiLiveOutcome()
		: status_(GuestIsiLiveOutcomeStatus::Invalid),
		  reject_(GuestIsiLiveRejectCause::None), has_result_(false),
		  result_(), plan_() {}

	GuestIsiLiveOutcomeStatus status() const { return status_; }
	GuestIsiLiveRejectCause reject_cause() const { return reject_; }
	bool has_transaction_result() const { return has_result_; }
	const InstructionTransactionResult &transaction_result() const {
		return result_;
	}
	bool has_delivery_plan() const { return plan_.staged(); }
	const GuestIsiLiveDeliveryPlan &delivery_plan() const { return plan_; }

private:
	GuestIsiLiveOutcome(GuestIsiLiveOutcomeStatus status,
	                    GuestIsiLiveRejectCause reject, bool has_result,
	                    const InstructionTransactionResult &result,
	                    const GuestIsiLiveDeliveryPlan &plan)
		: status_(status), reject_(reject), has_result_(has_result),
		  result_(result), plan_(plan) {}

	friend GuestIsiLiveOutcome guest_isi_live_execute(
		const InstructionFetchRequest &);

	GuestIsiLiveOutcomeStatus status_;
	GuestIsiLiveRejectCause reject_;
	bool has_result_;
	InstructionTransactionResult result_;
	GuestIsiLiveDeliveryPlan plan_;
};

/* Performs the canonical live fetch and exact post-transaction revalidation.
 * An exact production v02.27 IR-off fetch may complete through the separately
 * authenticated real-mode identity path before NanoKernel exception tables
 * exist. Every IR-on fetch still performs full ISI preflight first, and only
 * an internally obtained architectural fault can produce a staged plan. */
GuestIsiLiveOutcome guest_isi_live_execute(
	const InstructionFetchRequest &request);

} // namespace internal
} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_ISI_LIVE_H */
