/* Focused authority tests for the private staged live-DSI transaction. */
#include "../../kpx_cpu/guest_dsi_live.h"
#include "../../kpx_cpu/core99_native_execution_live.hpp"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "exc_core.h"
#include "nk_kdp_identity.h"

#include <assert.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <type_traits>
#include <unistd.h>

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

static const uint32_t kSdr1 = 0x1fe0001fu;
static const uint32_t kKdp = 0x1fdfe000u;
static const uint32_t kSystemHandler = 0x00f132c0u;
static const uint32_t kMemRetryHandler = 0x00f135a0u;
/* Independent v02.28 row PAs, measured in decoded "Mac OS ROM 9.2.2 Universal"
 * (#2871).  Spelled out separately from v02.27 so the test encodes an
 * independent measurement rather than assuming v02.28 rides v02.27. */
static const uint32_t kSystemHandlerV0228 = 0x00f132c0u;
static const uint32_t kMemRetryHandlerV0228 = 0x00f135a0u;
/* The v02.24 row's own PAs, measured in the decoded "Mac OS ROM 8.4" image.
 * Deliberately spelled out here rather than derived from the v02.27 pair: the
 * deltas have opposite signs (-0x20 / +0x20), so an arithmetic relationship
 * would encode a false premise into the test. */
static const uint32_t kSystemHandlerV0224 = 0x00f132a0u;
static const uint32_t kMemRetryHandlerV0224 = 0x00f135c0u;

/* Which handler pair select_table() wires into the fixture's guest memory.
 * The family bits below say who the ROM claims to be; these say what the guest
 * actually contains, so a test can present one family's identity with the
 * other family's vectors and prove the rows do not cross-authorize. */
static uint32_t g_fixture_system_handler = kSystemHandler;
static uint32_t g_fixture_mem_retry_handler = kMemRetryHandler;
static const uint32_t kSystemPrefix[4] = {
	0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u
};
static const uint32_t kMemRetryPrefix[4] = {
	0x7c3042a6u, 0x7ff202a6u, 0x7f7302a6u, 0x77fcc030u
};

enum class CpuDrift {
	None,
	Sdr1,
	Msr,
	Sprg0,
	Sprg3,
	Gpr1,
	Link,
	Pc,
	Owner,
	Scope
};

enum class TransactionMutation {
	None,
	Runtime,
	RuntimeV28,
	FlipFamilyV27ToV28,
	Geometry,
	Vector,
	Prefix0,
	Prefix1,
	Prefix2,
	Prefix3,
	CpuUnavailable,
	CpuSdr1,
	CpuMsr,
	CpuSprg0,
	CpuSprg3,
	CpuGpr1,
	CpuLink,
	CpuPc,
	CpuOwner,
	CpuScope
};

static bool g_exact_runtime;
static bool g_exact_runtime_v28;
static bool g_harness_scope;
static unsigned g_identity_calls;
static unsigned g_identity_fail_call;
static GuestDataMmuCpuSnapshot g_cpu;
static bool g_cpu_available;
static unsigned g_cpu_capture_calls;
static unsigned g_cpu_fail_call;
static unsigned g_cpu_drift_call;
static CpuDrift g_cpu_drift;
static uint64_t g_geometry_generation;
static bool g_span_capture_ok;
static bool g_truncated_kdp;
static unsigned g_span_capture_calls;
static unsigned g_span_current_calls;
static unsigned g_span_current_fail_call;
static unsigned g_word_capture_calls;
static unsigned g_word_capture_fail_call;
static unsigned g_word_current_calls;
static unsigned g_word_current_fail_call;
static std::map<uint32_t, uint32_t> g_words;
static DataTransactionResult g_transaction_result;
static unsigned g_transaction_calls;
static DataAccessRequest g_last_request;
static TransactionMutation g_transaction_mutation;
static bool g_preflight_complete_at_transaction;
static bool g_pte_r_mutated;

static bool g_exact_runtime_v24;

static void drift_cpu(GuestDataMmuCpuSnapshot *snapshot, CpuDrift drift)
{
	switch (drift) {
	case CpuDrift::None: break;
	case CpuDrift::Sdr1: snapshot->state.sdr1 ^= 0x00010000u; break;
	case CpuDrift::Msr: snapshot->state.msr ^= 0x10u; break;
	case CpuDrift::Sprg0: snapshot->sprg0 += 4u; break;
	case CpuDrift::Sprg3: snapshot->sprg3 += 4u; break;
	case CpuDrift::Gpr1: snapshot->gpr1 += 4u; break;
	case CpuDrift::Link: snapshot->link_register += 4u; break;
	case CpuDrift::Pc: snapshot->pc += 4u; break;
	case CpuDrift::Owner: snapshot->owner_cookie += 1u; break;
	case CpuDrift::Scope: snapshot->scope_serial += 1u; break;
	}
}

bool RomCompatIsV0227(void)
{
	++g_identity_calls;
	return g_exact_runtime &&
	       (g_identity_fail_call == 0 ||
	        g_identity_calls != g_identity_fail_call);
}

bool RomCompatIsV0228(void)
{
	return g_exact_runtime_v28;
}

bool RomCompatIsV0224(void)
{
	return g_exact_runtime_v24;
}

extern "C" bool ns_opcode_test_v0227_data_mmu_scope_active(void)
{
	return g_harness_scope;
}

/* This test replaces the canonical transaction and physical backing. No
 * durable/native owner is bound here; real owner composition is exercised by
 * test_ofci_cpu_memory and the actual CPU matrix, not these DSI recipe mocks. */
namespace newsheep { namespace core99 { namespace internal {
bool native_execution_bound() { return false; }
bool native_execution_before_live(const nkdr::DataAccessRequest &) { abort(); }
bool native_execution_after_live() { return true; } // production unbound behavior
} } }

namespace newsheep {
namespace nkdr {
namespace internal {

static uint64_t fake_span_seal(uint32_t pa, uint32_t length,
	                           uint64_t generation)
{
	return UINT64_C(0xa51d000000000000) ^
	       (static_cast<uint64_t>(pa) << 17) ^
	       (static_cast<uint64_t>(length) << 3) ^ generation;
}

static uint64_t fake_word_seal(uint32_t pa, uint32_t value,
	                           uint64_t span_seal)
{
	return UINT64_C(0xbe32000000000000) ^
	       (static_cast<uint64_t>(pa) << 11) ^ value ^ span_seal;
}

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out_snapshot)
{
	++g_cpu_capture_calls;
	if (!out_snapshot || !g_cpu_available ||
	    (g_cpu_fail_call != 0 && g_cpu_capture_calls == g_cpu_fail_call))
		return false;
	*out_snapshot = g_cpu;
	if (g_cpu_drift_call != 0 && g_cpu_capture_calls == g_cpu_drift_call)
		drift_cpu(out_snapshot, g_cpu_drift);
	return true;
}

bool guest_data_mmu_live_capture_writable_ram_span(
	uint32_t pa, uint32_t length,
	GuestDataMmuWritableRamSpanReceipt *out_receipt)
{
	++g_span_capture_calls;
	if (!out_receipt)
		return false;
	*out_receipt = GuestDataMmuWritableRamSpanReceipt();
	if ((g_truncated_kdp && pa == kKdp && length == 0x1000u) ||
	    !g_span_capture_ok || length == 0 ||
	    static_cast<uint64_t>(pa) + length > UINT64_C(0x100000000))
		return false;
	*out_receipt = GuestDataMmuWritableRamSpanReceipt(
		pa, length, 1, g_geometry_generation,
		fake_span_seal(pa, length, g_geometry_generation));
	return true;
}

bool guest_data_mmu_live_writable_ram_span_current(
	const GuestDataMmuWritableRamSpanReceipt *receipt)
{
	++g_span_current_calls;
	return receipt &&
	       (g_span_current_fail_call == 0 ||
	        g_span_current_calls != g_span_current_fail_call) &&
	       receipt->length_ != 0 && receipt->extent_identity_ == 1 &&
	       receipt->geometry_generation_ == g_geometry_generation &&
	       receipt->seal_ == fake_span_seal(
	           receipt->pa_, receipt->length_,
	           receipt->geometry_generation_);
}

bool guest_data_mmu_live_capture_be32_ram_word(
	uint32_t pa, GuestDataMmuBe32RamWordReceipt *out_receipt)
{
	++g_word_capture_calls;
	if (!out_receipt)
		return false;
	*out_receipt = GuestDataMmuBe32RamWordReceipt();
	const std::map<uint32_t, uint32_t>::const_iterator it = g_words.find(pa);
	if ((pa & 3u) != 0 || it == g_words.end() ||
	    (g_word_capture_fail_call != 0 &&
	     g_word_capture_calls == g_word_capture_fail_call))
		return false;
	const GuestDataMmuWritableRamSpanReceipt span(
		pa, 4, 1, g_geometry_generation,
		fake_span_seal(pa, 4, g_geometry_generation));
	*out_receipt = GuestDataMmuBe32RamWordReceipt(
		pa, it->second, span, fake_word_seal(pa, it->second, span.seal_));
	return true;
}

bool guest_data_mmu_live_be32_ram_word_current(
	const GuestDataMmuBe32RamWordReceipt *receipt)
{
	++g_word_current_calls;
	if (!receipt ||
	    (g_word_current_fail_call != 0 &&
	     g_word_current_calls == g_word_current_fail_call))
		return false;
	const std::map<uint32_t, uint32_t>::const_iterator it =
		g_words.find(receipt->pa_);
	return it != g_words.end() && it->second == receipt->value_ &&
	       receipt->span_.pa_ == receipt->pa_ &&
	       receipt->span_.length_ == 4 &&
	       receipt->span_.extent_identity_ == 1 &&
	       receipt->span_.geometry_generation_ == g_geometry_generation &&
	       receipt->span_.seal_ == fake_span_seal(
	           receipt->pa_, 4, g_geometry_generation) &&
	       receipt->seal_ == fake_word_seal(
	           receipt->pa_, receipt->value_, receipt->span_.seal_);
}

static void apply_transaction_mutation()
{
	switch (g_transaction_mutation) {
	case TransactionMutation::None:
		break;
	case TransactionMutation::Runtime:
		g_exact_runtime = false;
		break;
	case TransactionMutation::RuntimeV28:
		g_exact_runtime_v28 = false;
		break;
	case TransactionMutation::FlipFamilyV27ToV28:
		g_exact_runtime = false;
		g_exact_runtime_v28 = true;
		break;
	case TransactionMutation::Geometry:
		++g_geometry_generation;
		break;
	case TransactionMutation::Vector:
		g_words[g_cpu.sprg3 + 0x0cu] ^= 4u;
		break;
	case TransactionMutation::Prefix0:
	case TransactionMutation::Prefix1:
	case TransactionMutation::Prefix2:
	case TransactionMutation::Prefix3: {
		const unsigned index =
			static_cast<unsigned>(g_transaction_mutation) -
			static_cast<unsigned>(TransactionMutation::Prefix0);
		const uint32_t handler = g_cpu.sprg3 == kKdp + 0x4e0u
			? g_fixture_mem_retry_handler : g_fixture_system_handler;
		g_words[handler + index * 4u] ^= 1u;
		break;
	}
	case TransactionMutation::CpuUnavailable:
		g_cpu_available = false;
		break;
	case TransactionMutation::CpuSdr1:
		drift_cpu(&g_cpu, CpuDrift::Sdr1); break;
	case TransactionMutation::CpuMsr:
		drift_cpu(&g_cpu, CpuDrift::Msr); break;
	case TransactionMutation::CpuSprg0:
		drift_cpu(&g_cpu, CpuDrift::Sprg0); break;
	case TransactionMutation::CpuSprg3:
		drift_cpu(&g_cpu, CpuDrift::Sprg3); break;
	case TransactionMutation::CpuGpr1:
		drift_cpu(&g_cpu, CpuDrift::Gpr1); break;
	case TransactionMutation::CpuLink:
		drift_cpu(&g_cpu, CpuDrift::Link); break;
	case TransactionMutation::CpuPc:
		drift_cpu(&g_cpu, CpuDrift::Pc); break;
	case TransactionMutation::CpuOwner:
		drift_cpu(&g_cpu, CpuDrift::Owner); break;
	case TransactionMutation::CpuScope:
		drift_cpu(&g_cpu, CpuDrift::Scope); break;
	}
}

} // namespace internal

DataTransactionResult guest_data_mmu_execute_live(
	const DataAccessRequest &request)
{
	++g_transaction_calls;
	g_last_request = request;
	/* Models the protection path's PTE-R side effect. The ordering receipt is
	 * captured before that mutation so the test fails if the wrapper ever calls
	 * the MMU before completing identity/CPU/geometry/vector/code preflight. */
	g_preflight_complete_at_transaction =
		g_identity_calls >= 2 && g_cpu_capture_calls >= 2 &&
		g_span_current_calls >= 1 && g_word_current_calls >= 5;
	if (g_transaction_result.status == DataTransactionStatus::ArchitecturalFault &&
	    g_transaction_result.fault == DataFaultCause::Protection)
		g_pte_r_mutated = true;
	internal::apply_transaction_mutation();
	return g_transaction_result;
}

} // namespace nkdr
} // namespace newsheep

static DataAccessRequest request(bool store = false)
{
	DataAccessRequest r;
	r.source = GuestAddress::claim_effective(
		0x000d5a58u, store ? AccessIntent::DataWrite
		                    : AccessIntent::DataRead);
	r.kind = store ? AccessKind::DataWrite : AccessKind::DataRead;
	r.width = 4;
	r.byte_order = GuestByteOrder::BigEndian;
	r.fault_pc = g_cpu.pc;
	r.store_value = store ? 0x11223344u : 0;
	return r;
}

static DataTransactionResult fault_result(
	const DataAccessRequest &r, DataFaultCause cause)
{
	DataTransactionResult result;
	result.status = DataTransactionStatus::ArchitecturalFault;
	result.fault = cause;
	result.reject = DataRejectCause::None;
	result.dar = r.source.bits();
	result.store_fault = r.kind == AccessKind::DataWrite;
	return result;
}

static void select_table(uint32_t offset)
{
	g_cpu.sprg3 = kKdp + offset;
	g_words.clear();
	const bool retry = offset == 0x4e0u;
	const uint32_t handler = retry ? g_fixture_mem_retry_handler
	                               : g_fixture_system_handler;
	const uint32_t *prefix = retry ? kMemRetryPrefix : kSystemPrefix;
	g_words[g_cpu.sprg3 + 0x0cu] = handler;
	for (unsigned i = 0; i < 4; ++i)
		g_words[handler + i * 4u] = prefix[i];
}

static void reset_fixture(uint32_t table_offset = 0x360u)
{
	g_exact_runtime = true;
	g_exact_runtime_v28 = false;
	g_exact_runtime_v24 = false;
	g_harness_scope = false;
	g_identity_calls = 0;
	g_identity_fail_call = 0;
	g_cpu = GuestDataMmuCpuSnapshot();
	g_cpu.state.sdr1 = kSdr1;
	g_cpu.state.msr = 0x0000d032u;
	g_cpu.sprg0 = kKdp;
	g_cpu.gpr1 = 0x1f71e1c0u;
	g_cpu.link_register = 0x50066594u;
	g_cpu.pc = 0x5004e4f0u;
	g_cpu.owner_cookie = 0x43505531u;
	g_cpu.scope_serial = 7;
	g_cpu_available = true;
	g_cpu_capture_calls = 0;
	g_cpu_fail_call = 0;
	g_cpu_drift_call = 0;
	g_cpu_drift = CpuDrift::None;
	g_geometry_generation = 1;
	g_span_capture_ok = true;
	g_span_capture_calls = 0;
	g_span_current_calls = 0;
	g_span_current_fail_call = 0;
	g_word_capture_calls = 0;
	g_word_capture_fail_call = 0;
	g_word_current_calls = 0;
	g_word_current_fail_call = 0;
	g_transaction_calls = 0;
	g_transaction_mutation = TransactionMutation::None;
	g_preflight_complete_at_transaction = false;
	g_pte_r_mutated = false;
	select_table(table_offset);
	const DataAccessRequest r = request();
	g_transaction_result = fault_result(r, DataFaultCause::TranslationMiss);
}

static void expect_preflight_reject(GuestDsiLiveRejectCause cause)
{
	const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PreflightRejected);
	CHECK(outcome.reject_cause() == cause);
	CHECK(!outcome.has_transaction_result());
	CHECK(!outcome.has_delivery_plan());
	CHECK(g_transaction_calls == 0);
}

static void test_sealed_defaults()
{
	const bool parameterized_plan_is_public =
		std::is_constructible<GuestDsiLiveDeliveryPlan,
		                      uint32_t, uint32_t, uint32_t, uint32_t,
		                      uint32_t, uint32_t, uint32_t, uint32_t>::value;
	CHECK(!parameterized_plan_is_public);
	const bool parameterized_outcome_is_public =
		std::is_constructible<GuestDsiLiveOutcome,
		                      GuestDsiLiveOutcomeStatus,
		                      GuestDsiLiveRejectCause, bool,
		                      const DataTransactionResult &,
		                      const GuestDsiLiveDeliveryPlan &>::value;
	CHECK(!parameterized_outcome_is_public);
	GuestDsiLiveDeliveryPlan plan;
	CHECK(!plan.staged());
	GuestDsiLiveOutcome outcome;
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::Invalid);
	CHECK(!outcome.has_transaction_result());
	CHECK(!outcome.has_delivery_plan());
}

static void test_all_tables_and_syndromes()
{
	const uint32_t offsets[] = { 0x360u, 0x420u, 0x4e0u };
	for (unsigned table = 0; table < 3; ++table) {
		for (unsigned cause = 0; cause < 3; ++cause) {
			for (unsigned store = 0; store < 2; ++store) {
				reset_fixture(offsets[table]);
				const DataAccessRequest r = request(store != 0);
				const DataFaultCause fault = cause == 0
					? DataFaultCause::TranslationMiss
					: cause == 1 ? DataFaultCause::Protection
					             : DataFaultCause::DirectStore;
				g_transaction_result = fault_result(r, fault);
				const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(r);
				CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared);
				CHECK(outcome.has_transaction_result());
				CHECK(outcome.transaction_result().status ==
				      DataTransactionStatus::ArchitecturalFault);
				CHECK(outcome.has_delivery_plan());
				const GuestDsiLiveDeliveryPlan &plan = outcome.delivery_plan();
				const uint32_t base = cause == 0 ? 0x40000000u
				                    : cause == 1 ? 0x08000000u
				                                 : 0x04000000u;
				CHECK(plan.dsisr() == (base | (store ? 0x02000000u : 0u)));
				CHECK(plan.dar() == 0x000d5a58u);
				CHECK(plan.sprg1() == 0x1f71e1c0u);
				CHECK(plan.sprg2() == 0x50066594u);
				CHECK(plan.srr0() == 0x5004e4f0u);
				CHECK(plan.srr1() == 0x0000d032u);
				CHECK(plan.msr() == 0x00001000u);
				CHECK(plan.handler_pc() ==
				      (offsets[table] == 0x4e0u
				          ? g_fixture_mem_retry_handler
				          : g_fixture_system_handler));
				CHECK(g_transaction_calls == 1);
				CHECK(g_preflight_complete_at_transaction);
				CHECK(g_pte_r_mutated == (cause == 1));
				CHECK(g_last_request.source == r.source);
				CHECK(g_cpu_capture_calls == 3);
			}
		}
	}
}

static void test_preflight_route_and_physical_negatives()
{
	reset_fixture();
	g_exact_runtime = false;
	expect_preflight_reject(GuestDsiLiveRejectCause::UnsupportedRuntime);

	/* The primary v02.28 row is independently sealed production authority; it
	 * does not borrow the v02.27 identity bit or the lexical harness lease. */
	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v28 = true;
	const GuestDsiLiveOutcome v28_outcome = guest_dsi_live_execute(request());
	CHECK(v28_outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared);
	CHECK(v28_outcome.has_delivery_plan());

	/* The process-isolated harness lease is an alternate authority for this
	 * route only; it never changes RomCompatIsV0227 itself. */
	reset_fixture();
	g_exact_runtime = false;
	g_harness_scope = true;
	const GuestDsiLiveOutcome harness_outcome =
		guest_dsi_live_execute(request());
	CHECK(harness_outcome.status() ==
	      GuestDsiLiveOutcomeStatus::FaultPrepared);
	CHECK(harness_outcome.has_delivery_plan());

	reset_fixture();
	g_cpu_available = false;
	expect_preflight_reject(GuestDsiLiveRejectCause::SnapshotUnavailable);

	reset_fixture();
	g_cpu.owner_cookie = 0;
	expect_preflight_reject(GuestDsiLiveRejectCause::SnapshotUnavailable);
	reset_fixture();
	g_cpu.scope_serial = 0;
	expect_preflight_reject(GuestDsiLiveRejectCause::SnapshotUnavailable);

	reset_fixture();
	g_cpu.state.sdr1 = 0x0000001fu;
	expect_preflight_reject(GuestDsiLiveRejectCause::RouteInvalid);
	reset_fixture();
	g_cpu.sprg0 += 0x1000u;
	expect_preflight_reject(GuestDsiLiveRejectCause::RouteInvalid);
	const uint32_t bad_offsets[] = { 0u, 0x35cu, 0x364u, 0x41cu, 0x424u,
	                                 0x4dcu, 0x4e4u, 0xffffffffu };
	for (unsigned i = 0; i < sizeof(bad_offsets) / sizeof(bad_offsets[0]); ++i) {
		reset_fixture();
		g_cpu.sprg3 = kKdp + bad_offsets[i];
		expect_preflight_reject(GuestDsiLiveRejectCause::RouteInvalid);
	}

	/* SPRG0 caught up with SDR1, but only the exception workspace fits.
	 * A failed relocation must leave the published host map unchanged. */
	reset_fixture();
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	const uint32_t old_kdp = kKdp - 0x10000u;
	ns_nk_identity_seed(id, old_kdp, kSdr1, old_kdp, NS_NK_ID_SRC_FIXTURE);
	g_truncated_kdp = true;
	expect_preflight_reject(GuestDsiLiveRejectCause::GeometryInvalid);
	CHECK(id.kdp == old_kdp && ns_nk_read_kernel(id).kdp == old_kdp && !id.late_pending);
	g_truncated_kdp = false;
	ns_nk_identity_reset_boot(id);

	reset_fixture();
	g_span_capture_ok = false;
	expect_preflight_reject(GuestDsiLiveRejectCause::GeometryInvalid);
	reset_fixture();
	g_words[g_cpu.sprg3 + 0x0cu] = kMemRetryHandler;
	expect_preflight_reject(GuestDsiLiveRejectCause::VectorInvalid);
	reset_fixture();
	g_word_capture_fail_call = 1;
	expect_preflight_reject(GuestDsiLiveRejectCause::VectorInvalid);
	for (unsigned i = 0; i < 4; ++i) {
		reset_fixture();
		g_words[kSystemHandler + i * 4u] ^= 1u;
		expect_preflight_reject(GuestDsiLiveRejectCause::HandlerInvalid);
		reset_fixture();
		g_word_capture_fail_call = i + 2u;
		expect_preflight_reject(GuestDsiLiveRejectCause::HandlerInvalid);
	}

	reset_fixture();
	g_span_current_fail_call = 1;
	expect_preflight_reject(GuestDsiLiveRejectCause::GeometryInvalid);
	for (unsigned i = 1; i <= 5; ++i) {
		reset_fixture();
		g_word_current_fail_call = i;
		expect_preflight_reject(
			i == 1 ? GuestDsiLiveRejectCause::VectorInvalid
			       : GuestDsiLiveRejectCause::HandlerInvalid);
	}

	reset_fixture();
	g_identity_fail_call = 2;
	expect_preflight_reject(GuestDsiLiveRejectCause::UnsupportedRuntime);
	reset_fixture();
	g_cpu_fail_call = 2;
	expect_preflight_reject(GuestDsiLiveRejectCause::SnapshotUnavailable);

	const CpuDrift drifts[] = {
		CpuDrift::Sdr1, CpuDrift::Msr, CpuDrift::Sprg0, CpuDrift::Sprg3,
		CpuDrift::Gpr1, CpuDrift::Link, CpuDrift::Pc, CpuDrift::Owner,
		CpuDrift::Scope
	};
	for (unsigned i = 0; i < sizeof(drifts) / sizeof(drifts[0]); ++i) {
		reset_fixture();
		g_cpu_drift_call = 2;
		g_cpu_drift = drifts[i];
		expect_preflight_reject(GuestDsiLiveRejectCause::SnapshotChanged);
	}

	reset_fixture();
	DataAccessRequest wrong_pc = request();
	wrong_pc.fault_pc += 4u;
	const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(wrong_pc);
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PreflightRejected);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::RequestMismatch);
	CHECK(g_transaction_calls == 0);
}

static void test_nonfault_results_and_completed_closure()
{
	reset_fixture();
	g_transaction_result = DataTransactionResult();
	g_transaction_result.status = DataTransactionStatus::Completed;
	g_transaction_result.load_value = 0x11223344u;
	GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::Completed);
	CHECK(outcome.has_transaction_result());
	CHECK(outcome.transaction_result().load_value == 0x11223344u);
	CHECK(!outcome.has_delivery_plan());
	CHECK(g_cpu_capture_calls == 3);

	reset_fixture();
	g_transaction_result = DataTransactionResult();
	g_transaction_result.status = DataTransactionStatus::Rejected;
	g_transaction_result.reject = DataRejectCause::BackendFailure;
	outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::TransactionRejected);
	CHECK(outcome.has_transaction_result());
	CHECK(!outcome.has_delivery_plan());

	reset_fixture();
	g_transaction_result = DataTransactionResult();
	g_transaction_result.status = DataTransactionStatus::Fatal;
	outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::TransactionFatal);
	CHECK(outcome.has_transaction_result());
	CHECK(!outcome.has_delivery_plan());

	reset_fixture();
	g_transaction_result = DataTransactionResult();
	outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::TransactionFatal);
	CHECK(outcome.has_transaction_result());

	/* A re-entrant callback may restore all register values yet increments the
	 * CPU scope serial. Completed endpoint authority must not allow the caller to
	 * commit RD/PC+4 into that changed execution scope. */
	reset_fixture();
	g_transaction_result = DataTransactionResult();
	g_transaction_result.status = DataTransactionStatus::Completed;
	g_transaction_mutation = TransactionMutation::CpuScope;
	outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::SnapshotChanged);
	CHECK(outcome.has_transaction_result());
	CHECK(outcome.transaction_result().status == DataTransactionStatus::Completed);
	CHECK(!outcome.has_delivery_plan());

	/* Receipt drift after a successful endpoint access is equally fatal: the
	 * caller must not commit architectural instruction state from an outcome
	 * whose exact NanoKernel route ceased to be current. */
	reset_fixture();
	g_transaction_result = DataTransactionResult();
	g_transaction_result.status = DataTransactionStatus::Completed;
	g_transaction_mutation = TransactionMutation::Vector;
	outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::VectorInvalid);
	CHECK(outcome.has_transaction_result());
	CHECK(!outcome.has_delivery_plan());
}

static void test_fault_result_validation()
{
	reset_fixture();
	DataAccessRequest r = request();
	g_transaction_result = fault_result(r, DataFaultCause::None);
	GuestDsiLiveOutcome outcome = guest_dsi_live_execute(r);
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::FaultInvalid);

	reset_fixture();
	r = request();
	g_transaction_result = fault_result(r, DataFaultCause::TranslationMiss);
	g_transaction_result.fault = static_cast<DataFaultCause>(99);
	outcome = guest_dsi_live_execute(r);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::FaultInvalid);

	reset_fixture();
	r = request();
	g_transaction_result = fault_result(r, DataFaultCause::TranslationMiss);
	g_transaction_result.reject = DataRejectCause::BackendFailure;
	outcome = guest_dsi_live_execute(r);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::FaultInvalid);

	reset_fixture();
	r = request();
	g_transaction_result = fault_result(r, DataFaultCause::TranslationMiss);
	g_transaction_result.dar += 4u;
	outcome = guest_dsi_live_execute(r);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::FaultInvalid);

	reset_fixture();
	r = request();
	g_transaction_result = fault_result(r, DataFaultCause::TranslationMiss);
	g_transaction_result.store_fault = true;
	outcome = guest_dsi_live_execute(r);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::FaultInvalid);
}

static void test_post_transaction_revalidation()
{
	const TransactionMutation physical[] = {
		TransactionMutation::Runtime, TransactionMutation::Geometry,
		TransactionMutation::Vector, TransactionMutation::Prefix0,
		TransactionMutation::Prefix1, TransactionMutation::Prefix2,
		TransactionMutation::Prefix3
	};
	const GuestDsiLiveRejectCause physical_causes[] = {
		GuestDsiLiveRejectCause::UnsupportedRuntime,
		GuestDsiLiveRejectCause::GeometryInvalid,
		GuestDsiLiveRejectCause::VectorInvalid,
		GuestDsiLiveRejectCause::HandlerInvalid,
		GuestDsiLiveRejectCause::HandlerInvalid,
		GuestDsiLiveRejectCause::HandlerInvalid,
		GuestDsiLiveRejectCause::HandlerInvalid
	};
	for (unsigned i = 0; i < sizeof(physical) / sizeof(physical[0]); ++i) {
		reset_fixture();
		g_transaction_mutation = physical[i];
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(outcome.reject_cause() == physical_causes[i]);
		CHECK(outcome.has_transaction_result());
		CHECK(!outcome.has_delivery_plan());
	}

	const TransactionMutation cpu[] = {
		TransactionMutation::CpuSdr1, TransactionMutation::CpuMsr,
		TransactionMutation::CpuSprg0, TransactionMutation::CpuSprg3,
		TransactionMutation::CpuGpr1, TransactionMutation::CpuLink,
		TransactionMutation::CpuPc, TransactionMutation::CpuOwner,
		TransactionMutation::CpuScope
	};
	for (unsigned i = 0; i < sizeof(cpu) / sizeof(cpu[0]); ++i) {
		reset_fixture();
		g_transaction_mutation = cpu[i];
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::SnapshotChanged);
		CHECK(!outcome.has_delivery_plan());
	}

	reset_fixture();
	g_transaction_mutation = TransactionMutation::CpuUnavailable;
	const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
	CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::SnapshotUnavailable);
	CHECK(!outcome.has_delivery_plan());
}

/* #1165.  The v02.24 family row exists, but the operator gate that admits it
 * is DEFAULT-OFF, and "default-off" is exactly the property a v02.27 fixture
 * cannot observe.  So this file runs in TWO PHASES, re-exec'ing itself between
 * them: the gate's intent is latched on first use (it is process configuration
 * and must not change under a running guest), so one process can only witness
 * one gate state.  Phase 1 runs with the variable UNSET; phase 2 re-runs the
 * v02.24 cases with it armed.  Without the re-exec the default-off assertion
 * would be untestable, and an untested default-off gate is how a "reverted"
 * flip comes back. */
static void test_v0228_independent_row()
{
	/* 1. v02.28 alone (with v02.27 and v02.24 false) authorizes all three tables
	 *    and stages v02.28's independently measured handler PAs. */
	g_fixture_system_handler = kSystemHandlerV0228;
	g_fixture_mem_retry_handler = kMemRetryHandlerV0228;
	const uint32_t offsets[] = { 0x360u, 0x420u, 0x4e0u };
	for (unsigned i = 0; i < 3; ++i) {
		reset_fixture(offsets[i]);
		g_exact_runtime = false;
		g_exact_runtime_v28 = true;
		CHECK(guest_dsi_live_route_authorized());
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared);
		CHECK(outcome.has_delivery_plan());
		CHECK(outcome.delivery_plan().handler_pc() ==
		      (offsets[i] == 0x4e0u ? kMemRetryHandlerV0228
		                            : kSystemHandlerV0228));
	}

	/* 2. v02.28 rejects v02.24 vectors and corrupted handler prefix words. */
	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v28 = true;
	g_words[g_cpu.sprg3 + 0x0cu] = kSystemHandlerV0224;
	expect_preflight_reject(GuestDsiLiveRejectCause::VectorInvalid);

	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v28 = true;
	g_words[kSystemHandlerV0228 + 4u] ^= 1u;
	expect_preflight_reject(GuestDsiLiveRejectCause::HandlerInvalid);

	/* 3. Mid-transaction family flip (v02.27 -> v02.28) MUST fail closed:
	 *    proves kDsiRecipeV0228 is a distinct row pointer from kDsiRecipeV0227
	 *    (would have falsely passed when v02.28 rode v02.27's row). */
	reset_fixture();
	g_transaction_mutation = TransactionMutation::FlipFamilyV27ToV28;
	{
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::UnsupportedRuntime);
		CHECK(!outcome.has_delivery_plan());
	}

	/* 4. Mid-transaction revocation of v02.28 identity fails closed. */
	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v28 = true;
	g_transaction_mutation = TransactionMutation::RuntimeV28;
	{
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(outcome.reject_cause() == GuestDsiLiveRejectCause::UnsupportedRuntime);
		CHECK(!outcome.has_delivery_plan());
	}

	g_fixture_system_handler = kSystemHandler;
	g_fixture_mem_retry_handler = kMemRetryHandler;
}

static void test_v0224_row_gate_default_off()
{
	/* Identity says v02.24 and the guest carries v02.24's own vectors -- the
	 * ONLY thing withholding the route is the unset gate. */
	g_fixture_system_handler = kSystemHandlerV0224;
	g_fixture_mem_retry_handler = kMemRetryHandlerV0224;
	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v24 = true;
	expect_preflight_reject(GuestDsiLiveRejectCause::UnsupportedRuntime);
	g_fixture_system_handler = kSystemHandler;
	g_fixture_mem_retry_handler = kMemRetryHandler;
}

static void test_v0224_row_armed()
{
	/* 1. Armed + v02.24 identity + v02.24 vectors: the route runs and the plan
	 *    lands on the v02.24 handler PA, not v02.27's. */
	g_fixture_system_handler = kSystemHandlerV0224;
	g_fixture_mem_retry_handler = kMemRetryHandlerV0224;
	const uint32_t offsets[] = { 0x360u, 0x420u, 0x4e0u };
	for (unsigned i = 0; i < 3; ++i) {
		reset_fixture(offsets[i]);
		g_exact_runtime = false;
		g_exact_runtime_v24 = true;
		const GuestDsiLiveOutcome outcome = guest_dsi_live_execute(request());
		CHECK(outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared);
		CHECK(outcome.has_delivery_plan());
		CHECK(outcome.delivery_plan().handler_pc() ==
		      (offsets[i] == 0x4e0u ? kMemRetryHandlerV0224
		                            : kSystemHandlerV0224));
	}

	/* 2. Armed + v02.24 identity, but the guest carries v02.27's vectors: the
	 *    rows must not cross-authorize.  This is the check that would have
	 *    caught an assumed uniform image shift. */
	reset_fixture();
	g_exact_runtime = false;
	g_exact_runtime_v24 = true;
	g_words[g_cpu.sprg3 + 0x0cu] = kSystemHandler;
	expect_preflight_reject(GuestDsiLiveRejectCause::VectorInvalid);

	/* 3. Armed, but the sealed identity is v02.27: the v02.27 row still wins,
	 *    so arming the gate cannot silently move an existing family's PAs. */
	g_fixture_system_handler = kSystemHandler;
	g_fixture_mem_retry_handler = kMemRetryHandler;
	reset_fixture();
	g_exact_runtime = true;
	g_exact_runtime_v24 = true;
	const GuestDsiLiveOutcome v27 = guest_dsi_live_execute(request());
	CHECK(v27.status() == GuestDsiLiveOutcomeStatus::FaultPrepared);
	CHECK(v27.delivery_plan().handler_pc() == kSystemHandler);

	/* 4. Armed, but no family bit is set at all: still refused. */
	reset_fixture();
	g_exact_runtime = false;
	expect_preflight_reject(GuestDsiLiveRejectCause::UnsupportedRuntime);
}

int main(int argc, char **argv)
{
	(void)argc;
	if (getenv("NS_TEST_DSI_V0224_ARMED") == NULL) {
		unsetenv("NS_M18_V0224_MMU_AUTH");
		test_sealed_defaults();
		test_all_tables_and_syndromes();
		test_preflight_route_and_physical_negatives();
		test_nonfault_results_and_completed_closure();
		test_fault_result_validation();
		test_post_transaction_revalidation();
		test_v0228_independent_row();
		test_v0224_row_gate_default_off();
		printf("test_guest_dsi_live: %u checks passed (gate default-off)\n",
		       n_pass);
		setenv("NS_TEST_DSI_V0224_ARMED", "1", 1);
		setenv("NS_M18_V0224_MMU_AUTH", "1", 1);
		execv(argv[0], argv);
		/* Only reached if the re-exec failed; a skipped phase must never look
		 * like a pass. */
		fprintf(stderr, "test_guest_dsi_live: FAILED to re-exec for the armed "
		                "phase -- the v02.24 row was NOT tested\n");
		return 1;
	}
	test_v0224_row_armed();
	printf("test_guest_dsi_live: %u checks passed (gate armed)\n", n_pass);
	return 0;
}
