/*
 * Private live DSI authority and staging contract.
 *
 * This is deliberately outside src/include: an instruction route may submit a
 * typed Effective data request, but it cannot supply an exception vector,
 * physical reader, CPU snapshot, or already-built MMU result.  The single
 * entry point below performs the read-only DSI preflight before it invokes the
 * canonical live data transaction and never mutates CPU state itself.
 */
#ifndef GUEST_DSI_LIVE_H
#define GUEST_DSI_LIVE_H

#include "guest_data_mmu.hpp"

#include <stdint.h>

namespace newsheep {
namespace nkdr {
namespace internal {

enum class GuestDsiLiveOutcomeStatus : uint8_t {
	Invalid = 0,
	PreflightRejected,
	Completed,
	FaultPrepared,
	TransactionRejected,
	TransactionFatal,
	PostTransactionFatal
};

enum class GuestDsiLiveRejectCause : uint8_t {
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
	/* Foreign realm (guest_vec_route.h): the physical 0x300 stub or the foreign
	 * table slot did not check out.  Fatal: never handed to the NanoKernel route. */
	GuestVectorRefused
};

/* The scalar route is admitted only when both the default-off feature switch
 * and one exact authority source are live.  Production authority is the
 * post-PatchROM exact-v02.27/v02.28 commit; the second source is a lexical, process-isolated
 * opcode-test lease that cannot alter ROM compatibility.  Keeping this query
 * here gives the interpreter and JIT one decision instead of two drifting env
 * parsers. */
bool guest_dsi_live_route_authorized(void);
bool guest_dsi_live_route_enabled(void);

class GuestDsiLiveOutcome;

/* CPU-application values only. Construction is private because the later
 * instruction glue must consume a plan staged from the live transaction; it
 * must never accept a caller-authored handler PC or saved-register image. */
class GuestDsiLiveDeliveryPlan {
public:
	GuestDsiLiveDeliveryPlan()
		: staged_(false), guest_vector_(false), dsisr_(0), dar_(0), sprg1_(0),
		  sprg2_(0), srr0_(0), srr1_(0), msr_(0), handler_pc_(0) {}

	bool staged() const { return staged_; }
	/* Foreign realm: handler_pc is the PHYSICAL vector (0x300); the guest's stub
	 * saves r1/LR, so the applier writes DAR/DSISR and the frame only. */
	bool guest_vector() const { return guest_vector_; }
	uint32_t dsisr() const { return dsisr_; }
	uint32_t dar() const { return dar_; }
	uint32_t sprg1() const { return sprg1_; }
	uint32_t sprg2() const { return sprg2_; }
	uint32_t srr0() const { return srr0_; }
	uint32_t srr1() const { return srr1_; }
	uint32_t msr() const { return msr_; }
	uint32_t handler_pc() const { return handler_pc_; }

private:
	GuestDsiLiveDeliveryPlan(uint32_t dsisr, uint32_t dar,
	                         uint32_t sprg1, uint32_t sprg2,
	                         uint32_t srr0, uint32_t srr1,
	                         uint32_t msr, uint32_t handler_pc,
	                         bool guest_vector = false)
		: staged_(true), guest_vector_(guest_vector), dsisr_(dsisr), dar_(dar),
		  sprg1_(sprg1), sprg2_(sprg2), srr0_(srr0), srr1_(srr1), msr_(msr),
		  handler_pc_(handler_pc) {}

	friend class GuestDsiLiveOutcome;
	friend GuestDsiLiveOutcome guest_dsi_live_execute(
		const DataAccessRequest &);
	friend GuestDsiLiveOutcome guest_dsi_live_execute_unbacked_as_miss(
		const DataAccessRequest &, bool *);

	bool staged_;
	bool guest_vector_;
	uint32_t dsisr_;
	uint32_t dar_;
	uint32_t sprg1_;
	uint32_t sprg2_;
	uint32_t srr0_;
	uint32_t srr1_;
	uint32_t msr_;
	uint32_t handler_pc_;
};

/* Sealed result of the combined operation. `transaction_result()` is genuine
 * only when `has_transaction_result()` is true; preflight failures occur before
 * guest_data_mmu_execute_live and therefore intentionally carry no fake MMU
 * result. A post-transaction authority loss is fatal because a protection DSI
 * may already have performed the architecturally required PTE R update. */
class GuestDsiLiveOutcome {
public:
	GuestDsiLiveOutcome()
		: status_(GuestDsiLiveOutcomeStatus::Invalid),
		  reject_(GuestDsiLiveRejectCause::None), has_result_(false),
		  result_(), plan_() {}

	GuestDsiLiveOutcomeStatus status() const { return status_; }
	GuestDsiLiveRejectCause reject_cause() const { return reject_; }
	bool has_transaction_result() const { return has_result_; }
	const DataTransactionResult &transaction_result() const { return result_; }
	bool has_delivery_plan() const { return plan_.staged(); }
	const GuestDsiLiveDeliveryPlan &delivery_plan() const { return plan_; }

private:
	GuestDsiLiveOutcome(GuestDsiLiveOutcomeStatus status,
	                    GuestDsiLiveRejectCause reject,
	                    bool has_result,
	                    const DataTransactionResult &result,
	                    const GuestDsiLiveDeliveryPlan &plan)
		: status_(status), reject_(reject), has_result_(has_result),
		  result_(result), plan_(plan) {}

	friend GuestDsiLiveOutcome guest_dsi_live_execute(
		const DataAccessRequest &);
	friend GuestDsiLiveOutcome guest_dsi_live_execute_unbacked_as_miss(
		const DataAccessRequest &, bool *);

	GuestDsiLiveOutcomeStatus status_;
	GuestDsiLiveRejectCause reject_;
	bool has_result_;
	DataTransactionResult result_;
	GuestDsiLiveDeliveryPlan plan_;
};

/* Performs, in order: exact-v02.27/v02.28 DSI preflight, canonical live data MMU
 * transaction, and (only for a real ArchitecturalFault result) exact
 * revalidation plus non-mutating delivery-plan composition. */
GuestDsiLiveOutcome guest_dsi_live_execute(const DataAccessRequest &request);

/* #1621 Option 1 (NS_MEMRETRY_TOKEN_ROUTE=1 only; the caller in execute_loadstore decides).
 * Identical to guest_dsi_live_execute, except that a transaction Rejected with
 * DataRejectCause::BackingUnsupported (the EA translated, but to a frame with no host backing)
 * is turned into a TranslationMiss ArchitecturalFault at DAR = the request EA, then passes the
 * same exact-ROM revalidation and delivery-plan composition as a real fault.  *converted is set
 * only when that conversion produced a staged plan.  This is a deliberate, gated stand-in for
 * the 68k bus-error path the #1621 design consult requires; it is NOT an architectural fact
 * about what PowerPC hardware raises for such a PTE, and no other caller may use it.
 * converted == NULL disables the conversion (guest_dsi_live_execute is implemented that way). */
GuestDsiLiveOutcome guest_dsi_live_execute_unbacked_as_miss(const DataAccessRequest &request,
                                                            bool *converted);

} // namespace internal
} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_DSI_LIVE_H */
