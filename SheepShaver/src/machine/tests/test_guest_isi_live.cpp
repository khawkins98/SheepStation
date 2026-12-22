/* Focused authority tests for the private staged live-ISI transaction. */
#include "../../kpx_cpu/guest_isi_live.h"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "exc_core.h"
#include "nk_kdp_identity.h"

#include <assert.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>
#include <unistd.h>

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

static const uint32_t kSdr1 = 0x1fe0001fu;
static const uint32_t kKdp = 0x1fdfe000u;
static const uint32_t kIsiHandler = 0x00f13940u;
static const uint32_t kStaticIsiAlias = 0x50313940u;
/* Independent v02.28 row PA and static alias, measured in decoded "Mac OS ROM
 * 9.2.2 Universal" (#2871).  Spelled out separately from v02.27. */
static const uint32_t kIsiHandlerV0228 = 0x00f13940u;
static const uint32_t kStaticIsiAliasV0228 = 0x50313940u;
/* The v02.24 row's own PA and static alias, measured in the decoded "Mac OS
 * ROM 8.4" image.  Spelled out, not derived: the ISI handler moves +0x20 while
 * the DSI system handler moves -0x20 between the same two images, so there is
 * no image-wide delta a test may lean on. */
static const uint32_t kIsiHandlerV0224 = 0x00f13960u;
static const uint32_t kStaticIsiAliasV0224 = 0x50313960u;
/* What select_table() writes into the fixture's guest memory, independent of
 * which family the identity bits claim -- so a test can present one family's
 * identity with the other family's vector and prove they do not cross. */
static uint32_t g_fixture_isi_handler = kIsiHandler;
static const uint32_t kPrefix[4] = {
	0x48000401u, 0x75684020u, 0x418200a8u, 0x7d1042a6u
};

enum class CpuDrift {
	None,
	Sr,
	Bat,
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
	CpuSr,
	CpuBat,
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
static bool g_v0213_runtime;
static bool g_lexical_runtime;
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
static InstructionTransactionResult g_transaction_result;
static unsigned g_transaction_calls;
static InstructionFetchRequest g_last_request;
static TransactionMutation g_transaction_mutation;
static bool g_preflight_complete_at_transaction;
static bool g_pte_r_mutated;
static bool g_authenticate_completed;
static bool g_witness_candidate_mismatch;

static void drift_cpu(GuestDataMmuCpuSnapshot *snapshot, CpuDrift drift)
{
	switch (drift) {
	case CpuDrift::None: break;
	case CpuDrift::Sr: snapshot->state.sr[3] ^= 1u; break;
	case CpuDrift::Bat: snapshot->state.bat[5] ^= 1u; break;
	case CpuDrift::Sdr1: snapshot->state.sdr1 ^= 0x00010000u; break;
	case CpuDrift::Msr: snapshot->state.msr ^= 0x20u; break;
	case CpuDrift::Sprg0: snapshot->sprg0 += 4u; break;
	case CpuDrift::Sprg3: snapshot->sprg3 += 4u; break;
	case CpuDrift::Gpr1: snapshot->gpr1 += 4u; break;
	case CpuDrift::Link: snapshot->link_register += 4u; break;
	case CpuDrift::Pc: snapshot->pc += 4u; break;
	case CpuDrift::Owner: snapshot->owner_cookie += 1u; break;
	case CpuDrift::Scope: snapshot->scope_serial += 1u; break;
	}
}

static bool g_v0228_runtime;
static bool g_v0224_runtime;
static unsigned g_identity_flip_v28_call;

bool RomCompatIsV0227(void)
{
	++g_identity_calls;
	if (g_identity_flip_v28_call != 0 &&
	    g_identity_calls == g_identity_flip_v28_call) {
		g_exact_runtime = false;
		g_v0228_runtime = true;
	}
	return g_exact_runtime &&
	       (g_identity_fail_call == 0 ||
	        g_identity_calls != g_identity_fail_call);
}

bool RomCompatIsV0228(void)
{
	return g_v0228_runtime;
}

bool RomCompatIsV0213(void)
{
	return g_v0213_runtime;
}

bool RomCompatIsV0224(void)
{
	return g_v0224_runtime;
}

extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
extern "C" uint64_t ns_m18_natmem_logical_base = 0;
extern "C" volatile uint32_t ns_m18_packed_translation_active = 0;

/* Standalone tests retain the production identity matrix above.  Provide the
 * private opcode-harness query only to close the link; this suite does not
 * borrow lexical authority from that separate process-isolated lane. */
extern "C" bool ns_opcode_test_v0227_instruction_mmu_scope_active(void)
{
	return g_lexical_runtime;
}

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
		g_v0228_runtime = false;
		break;
	case TransactionMutation::FlipFamilyV27ToV28:
		g_exact_runtime = false;
		g_v0228_runtime = true;
		break;
	case TransactionMutation::Geometry:
		++g_geometry_generation;
		break;
	case TransactionMutation::Vector:
		g_words[g_cpu.sprg3 + 0x10u] ^= 4u;
		break;
	case TransactionMutation::Prefix0:
	case TransactionMutation::Prefix1:
	case TransactionMutation::Prefix2:
	case TransactionMutation::Prefix3: {
		const unsigned index =
			static_cast<unsigned>(g_transaction_mutation) -
			static_cast<unsigned>(TransactionMutation::Prefix0);
		g_words[g_fixture_isi_handler + index * 4u] ^= 1u;
		break;
	}
	case TransactionMutation::CpuUnavailable:
		g_cpu_available = false;
		break;
	case TransactionMutation::CpuSr:
		drift_cpu(&g_cpu, CpuDrift::Sr); break;
	case TransactionMutation::CpuBat:
		drift_cpu(&g_cpu, CpuDrift::Bat); break;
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

InstructionTransactionResult guest_instruction_mmu_execute_live(
	const InstructionFetchRequest &request)
{
	++g_transaction_calls;
	g_last_request = request;
	/* Preflight must be fully current before a protection fetch can set PTE R. */
	g_preflight_complete_at_transaction =
		g_identity_calls >= 2 && g_cpu_capture_calls >= 2 &&
		g_span_current_calls >= 1 && g_word_current_calls >= 5;
	if (g_transaction_result.status ==
	        InstructionTransactionStatus::ArchitecturalFault &&
	    (g_transaction_result.fault == InstructionFaultCause::Protection ||
	     g_transaction_result.fault == InstructionFaultCause::Guarded))
		g_pte_r_mutated = true;
	InstructionTransactionResult result = g_transaction_result;
	if (g_authenticate_completed && result.candidate_present) {
		TranslationEvidenceCandidate witness_candidate = result.candidate;
		if (g_witness_candidate_mismatch)
			++witness_candidate.common.mapping_generation;
		result.witness = TranslationWitness(
			witness_candidate, WitnessState::Resolved);
	}
	internal::apply_transaction_mutation();
	return result;
}

} // namespace nkdr
} // namespace newsheep

static InstructionFetchRequest request(uint32_t ea)
{
	InstructionFetchRequest r;
	r.source = GuestAddress::claim_effective(ea, AccessIntent::PpcFetch);
	r.kind = AccessKind::PpcInstructionFetch;
	r.width = 4;
	r.byte_order = GuestByteOrder::BigEndian;
	return r;
}

static InstructionTransactionResult fault_result(
	const InstructionFetchRequest &r, InstructionFaultCause cause)
{
	InstructionTransactionResult result;
	result.status = InstructionTransactionStatus::ArchitecturalFault;
	result.fault = cause;
	result.reject = InstructionRejectCause::None;
	result.fault_ea = r.source.bits();
	result.witness = TranslationWitness::unresolved(r.source);
	return result;
}

static InstructionTransactionResult real_completed_result(
	const InstructionFetchRequest &r, uint32_t opcode = 0x7d6802a6u)
{
	InstructionTransactionResult result;
	result.status = InstructionTransactionStatus::Completed;
	result.fault_ea = r.source.bits();
	result.opcode = opcode;
	result.candidate_present = true;
	result.candidate.common.source = r.source;
	result.candidate.common.logical_ea = r.source.bits();
	result.candidate.common.resolved_pa = r.source.bits();
	result.candidate.common.kind = r.kind;
	result.candidate.common.width = r.width;
	result.candidate.common.byte_order = r.byte_order;
	result.candidate.common.storage = GuestStorage::Memory;
	result.candidate.common.permission_claim =
		TranslationPermission::Allowed;
	result.candidate.common.page_crossing = false;
	result.candidate.common.snapshot_present = true;
	result.candidate.common.msr = g_cpu.state.msr;
	result.candidate.common.relevant_sr = 0;
	result.candidate.common.sdr1 = g_cpu.state.sdr1;
	result.candidate.common.mapping_generation = 3;
	result.candidate.route = TranslationRoute::RealModeIdentity;
	return result;
}

static void select_table(uint32_t offset)
{
	g_cpu.sprg3 = kKdp + offset;
	g_words.clear();
	g_words[g_cpu.sprg3 + 0x10u] = g_fixture_isi_handler;
	for (unsigned i = 0; i < 4; ++i)
		g_words[g_fixture_isi_handler + i * 4u] = kPrefix[i];
}

static void reset_fixture(uint32_t table_offset = 0x360u)
{
	g_exact_runtime = true;
	g_v0228_runtime = false;
	g_v0224_runtime = false;
	g_lexical_runtime = false;
	g_identity_calls = 0;
	g_identity_fail_call = 0;
	g_identity_flip_v28_call = 0;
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
	g_authenticate_completed = false;
	g_witness_candidate_mismatch = false;
	select_table(table_offset);
	const InstructionFetchRequest r = request(g_cpu.pc);
	g_transaction_result = fault_result(
		r, InstructionFaultCause::TranslationMiss);
}

static void expect_preflight_reject(GuestIsiLiveRejectCause cause)
{
	const GuestIsiLiveOutcome result =
		guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PreflightRejected ||
	      result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == cause);
	CHECK(!result.has_delivery_plan());
	if (result.status() == GuestIsiLiveOutcomeStatus::PreflightRejected) {
		CHECK(!result.has_transaction_result());
		CHECK(g_transaction_calls == 0);
	} else {
		CHECK(result.has_transaction_result());
		CHECK(g_transaction_calls == 1);
	}
}

static uint32_t handler_msr(uint32_t interrupted_msr)
{
	uint32_t value = interrupted_msr & ~EXC_MSR_CLEAR_MASK;
	if (interrupted_msr & 0x00010000u)
		value |= 0x00000001u;
	else
		value &= ~0x00000001u;
	return value;
}

static uint32_t cause_bit(InstructionFaultCause cause)
{
	return cause == InstructionFaultCause::TranslationMiss ? 0x40000000u
	     : cause == InstructionFaultCause::Protection ? 0x08000000u
	                                                    : 0x10000000u;
}

static void test_sealed_defaults()
{
	CHECK((!std::is_constructible<
	       GuestIsiLiveDeliveryPlan, uint32_t, uint32_t, uint32_t,
	       uint32_t, uint32_t, uint32_t>::value));
	CHECK((!std::is_constructible<
	       GuestIsiLiveOutcome, GuestIsiLiveOutcomeStatus,
	       GuestIsiLiveRejectCause, bool,
	       const InstructionTransactionResult &,
	       const GuestIsiLiveDeliveryPlan &>::value));
	GuestIsiLiveDeliveryPlan plan;
	CHECK(!plan.staged());
	GuestIsiLiveOutcome result;
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::Invalid);
	CHECK(!result.has_transaction_result());
	CHECK(!result.has_delivery_plan());
}

static void test_system_alternate_cause_and_msr_matrix()
{
	static const uint32_t tables[] = { 0x360u, 0x420u };
	static const InstructionFaultCause causes[] = {
		InstructionFaultCause::TranslationMiss,
		InstructionFaultCause::NoExecute,
		InstructionFaultCause::DirectStore,
		InstructionFaultCause::Guarded,
		InstructionFaultCause::Protection
	};
	static const uint32_t msrs[] = {
		0u, 0x02000004u, 0x00010001u, 0x00010000u,
		0x00000001u, 0xffffffffu
	};
	for (unsigned t = 0; t < sizeof(tables) / sizeof(tables[0]); ++t) {
		for (unsigned c = 0; c < sizeof(causes) / sizeof(causes[0]); ++c) {
			for (unsigned m = 0; m < sizeof(msrs) / sizeof(msrs[0]); ++m) {
				reset_fixture(tables[t]);
				/* This matrix exercises translated fault delivery. IR-off is a
				 * separate success-only bootstrap contract below. */
				const uint32_t interrupted_msr = msrs[m] | 0x20u;
				g_cpu.state.msr = interrupted_msr;
				/* G4 LE swaps word lanes for the fetch. Keep the saved PC
				 * architectural for the SRR0 and rfi checks below. */
				const uint32_t ea = g_cpu.pc ^ ((interrupted_msr & 1u) ? 4u : 0u);
				const InstructionFetchRequest r = request(ea);
				g_transaction_result = fault_result(r, causes[c]);
				const GuestDataMmuCpuSnapshot before = g_cpu;
				const GuestIsiLiveOutcome result = guest_isi_live_execute(r);
				CHECK(result.status() == GuestIsiLiveOutcomeStatus::FaultPrepared);
				CHECK(result.reject_cause() == GuestIsiLiveRejectCause::None);
				CHECK(result.has_transaction_result());
				CHECK(result.transaction_result().fault == causes[c]);
				CHECK(result.has_delivery_plan());
				const GuestIsiLiveDeliveryPlan &plan = result.delivery_plan();
				CHECK(plan.sprg1() == before.gpr1);
				CHECK(plan.sprg2() == before.link_register);
				CHECK(plan.srr0() == before.pc);
				CHECK(plan.srr1() ==
				      ((interrupted_msr & EXC_SRR1_KEEP_MASK) |
				       cause_bit(causes[c])));
				CHECK((plan.srr1() & 0x58000000u) == cause_bit(causes[c]));
				CHECK((plan.srr1() & 0x00200000u) == 0u);
				CHECK(plan.msr() == handler_msr(interrupted_msr));
				CHECK(plan.handler_pc() == kIsiHandler);
				CHECK(g_transaction_calls == 1u);
				CHECK(!g_preflight_complete_at_transaction);
				CHECK(g_pte_r_mutated ==
				      (causes[c] == InstructionFaultCause::Protection ||
				       causes[c] == InstructionFaultCause::Guarded));
				CHECK(g_cpu.same_exception_delivery_state(before));
				CHECK(g_cpu_capture_calls == 3u);
				uint32_t resumed_pc = 0;
				uint32_t resumed_msr = 0;
				ExcRfi(plan.srr0(), plan.srr1(), plan.msr(),
				       &resumed_pc, &resumed_msr);
				CHECK(resumed_pc == before.pc);
				CHECK(resumed_msr ==
				      ((plan.srr1() & EXC_RFI_MSR_MASK) |
				       (plan.msr() & ~EXC_RFI_MSR_MASK)));
			}
		}
	}
}

static void test_preflight_negatives()
{
	reset_fixture();
	g_exact_runtime = false;
	expect_preflight_reject(GuestIsiLiveRejectCause::UnsupportedRuntime);

	reset_fixture();
	g_cpu_available = false;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);
	reset_fixture();
	g_cpu.owner_cookie = 0;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);
	reset_fixture();
	g_cpu.scope_serial = 0;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);

	reset_fixture();
	g_cpu.state.sdr1 = 0x0000001fu;
	expect_preflight_reject(GuestIsiLiveRejectCause::RouteInvalid);
	reset_fixture();
	g_cpu.sprg0 += 0x1000u;
	expect_preflight_reject(GuestIsiLiveRejectCause::RouteInvalid);
	static const uint32_t bad_offsets[] = {
		0u, 0x35cu, 0x364u, 0x41cu, 0x424u, 0x4e0u, 0xffffffffu
	};
	for (unsigned i = 0; i < sizeof(bad_offsets) / sizeof(bad_offsets[0]); ++i) {
		reset_fixture();
		g_cpu.sprg3 = kKdp + bad_offsets[i];
		expect_preflight_reject(GuestIsiLiveRejectCause::RouteInvalid);
	}

	/* SPRG0 caught up with SDR1, but only the exception workspace fits.
	 * A failed relocation must leave the published host map unchanged. */
	reset_fixture();
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	const uint32_t old_kdp = kKdp - 0x10000u;
	ns_nk_identity_seed(id, old_kdp, kSdr1, old_kdp, NS_NK_ID_SRC_FIXTURE);
	g_truncated_kdp = true;
	expect_preflight_reject(GuestIsiLiveRejectCause::GeometryInvalid);
	CHECK(id.kdp == old_kdp && ns_nk_read_kernel(id).kdp == old_kdp && !id.late_pending);
	g_truncated_kdp = false;
	ns_nk_identity_reset_boot(id);

	reset_fixture();
	g_span_capture_ok = false;
	expect_preflight_reject(GuestIsiLiveRejectCause::GeometryInvalid);
	reset_fixture();
	g_words[g_cpu.sprg3 + 0x10u] = kStaticIsiAlias;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);
	reset_fixture();
	g_words[g_cpu.sprg3 + 0x10u] = kIsiHandler + 4u;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);
	reset_fixture();
	g_word_capture_fail_call = 1;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);
	for (unsigned i = 0; i < 4; ++i) {
		reset_fixture();
		g_words[kIsiHandler + i * 4u] ^= 1u;
		expect_preflight_reject(GuestIsiLiveRejectCause::HandlerInvalid);
		reset_fixture();
		g_word_capture_fail_call = i + 2u;
		expect_preflight_reject(GuestIsiLiveRejectCause::HandlerInvalid);
	}

	reset_fixture();
	g_span_current_fail_call = 1;
	expect_preflight_reject(GuestIsiLiveRejectCause::GeometryInvalid);
	for (unsigned i = 1; i <= 5; ++i) {
		reset_fixture();
		g_word_current_fail_call = i;
		expect_preflight_reject(
			i == 1 ? GuestIsiLiveRejectCause::VectorInvalid
			       : GuestIsiLiveRejectCause::HandlerInvalid);
	}

	reset_fixture();
	g_identity_fail_call = 2;
	expect_preflight_reject(GuestIsiLiveRejectCause::UnsupportedRuntime);
	reset_fixture();
	g_cpu_fail_call = 2;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);

	static const CpuDrift drifts[] = {
		CpuDrift::Sr, CpuDrift::Bat, CpuDrift::Sdr1, CpuDrift::Msr,
		CpuDrift::Sprg0, CpuDrift::Sprg3,
		CpuDrift::Gpr1, CpuDrift::Link, CpuDrift::Pc, CpuDrift::Owner,
		CpuDrift::Scope
	};
	for (unsigned i = 0; i < sizeof(drifts) / sizeof(drifts[0]); ++i) {
		reset_fixture();
		g_cpu_drift_call = 2;
		g_cpu_drift = drifts[i];
		expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotChanged);
	}
}

static void test_request_mismatch()
{
	reset_fixture();
	InstructionFetchRequest invalid[8];
	for (unsigned i = 0; i < 8; ++i)
		invalid[i] = request(g_cpu.pc);
	invalid[0] = request(g_cpu.pc + 4u);
	invalid[1].source = GuestAddress::claim_machine_physical(
		g_cpu.pc, AccessIntent::PpcFetch);
	invalid[2].source = GuestAddress::claim_effective(
		g_cpu.pc, AccessIntent::Dr68kFetch);
	invalid[3].kind = AccessKind::DataRead;
	invalid[4].width = 8;
	invalid[5].byte_order = GuestByteOrder::LittleEndian;
	invalid[6] = request(g_cpu.pc + 2u);
	for (unsigned i = 0; i < 8; ++i) {
		reset_fixture();
		/* The unmodified PC in the last request must fail before PTE R. */
		if (i == 7) g_cpu.state.msr |= 1u;
		const GuestIsiLiveOutcome result = guest_isi_live_execute(invalid[i]);
		CHECK(result.status() == GuestIsiLiveOutcomeStatus::PreflightRejected);
		CHECK(result.reject_cause() == GuestIsiLiveRejectCause::RequestMismatch);
		CHECK(!result.has_transaction_result());
		CHECK(!result.has_delivery_plan());
		CHECK(g_transaction_calls == 0u);
	}
}

static void test_result_classes_and_fault_validation()
{
	reset_fixture();
	g_transaction_result = InstructionTransactionResult();
	g_transaction_result.status = InstructionTransactionStatus::Completed;
	g_transaction_result.opcode = 0x60000000u;
	GuestIsiLiveOutcome result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::ResultInvalid);
	CHECK(result.has_transaction_result());
	CHECK(result.transaction_result().opcode == 0x60000000u);
	CHECK(!result.has_delivery_plan());
	CHECK(g_cpu_capture_calls == 1u);

	reset_fixture();
	g_transaction_result = InstructionTransactionResult();
	g_transaction_result.status = InstructionTransactionStatus::Rejected;
	g_transaction_result.reject = InstructionRejectCause::BackendFailure;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::TransactionRejected);
	CHECK(result.has_transaction_result());
	CHECK(!result.has_delivery_plan());

	reset_fixture();
	g_transaction_result = InstructionTransactionResult();
	g_transaction_result.status = InstructionTransactionStatus::Fatal;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::TransactionFatal);
	CHECK(result.has_transaction_result());
	CHECK(!result.has_delivery_plan());

	reset_fixture();
	g_transaction_result = InstructionTransactionResult();
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::TransactionFatal);
	CHECK(result.has_transaction_result());
	CHECK(!result.has_delivery_plan());

	for (unsigned malformed = 0; malformed < 9; ++malformed) {
		reset_fixture();
		const InstructionFetchRequest r = request(g_cpu.pc);
		g_transaction_result = fault_result(
			r, InstructionFaultCause::TranslationMiss);
		switch (malformed) {
		case 0: g_transaction_result.fault = InstructionFaultCause::None; break;
		case 1:
			g_transaction_result.fault =
				static_cast<InstructionFaultCause>(99); break;
		case 2:
			g_transaction_result.reject =
				InstructionRejectCause::BackendFailure; break;
		case 3: g_transaction_result.fault_ea += 4u; break;
		case 4: g_transaction_result.opcode = 0x60000000u; break;
		case 5: g_transaction_result.candidate_present = true; break;
		case 6: g_transaction_result.witness = TranslationWitness(); break;
		case 7:
			g_transaction_result.witness = TranslationWitness::unresolved(
				GuestAddress::claim_effective(
					g_cpu.pc + 4u, AccessIntent::PpcFetch));
			break;
		case 8: {
			TranslationEvidenceCandidate candidate;
			candidate.common.source = r.source;
			g_transaction_result.witness =
				TranslationWitness::unresolved(candidate);
			break;
		}
		}
		result = guest_isi_live_execute(r);
		CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(result.reject_cause() == GuestIsiLiveRejectCause::FaultInvalid);
		CHECK(result.has_transaction_result());
		CHECK(!result.has_delivery_plan());
	}
}

static void test_post_transaction_revalidation()
{
	static const TransactionMutation physical[] = {
		TransactionMutation::Runtime, TransactionMutation::Geometry,
		TransactionMutation::Vector, TransactionMutation::Prefix0,
		TransactionMutation::Prefix1, TransactionMutation::Prefix2,
		TransactionMutation::Prefix3
	};
	static const GuestIsiLiveRejectCause physical_causes[] = {
		GuestIsiLiveRejectCause::UnsupportedRuntime,
		GuestIsiLiveRejectCause::GeometryInvalid,
		GuestIsiLiveRejectCause::VectorInvalid,
		GuestIsiLiveRejectCause::HandlerInvalid,
		GuestIsiLiveRejectCause::HandlerInvalid,
		GuestIsiLiveRejectCause::HandlerInvalid,
		GuestIsiLiveRejectCause::HandlerInvalid
	};
	for (unsigned i = 0; i < sizeof(physical) / sizeof(physical[0]); ++i) {
		reset_fixture();
		g_transaction_mutation = physical[i];
		const GuestIsiLiveOutcome result =
			guest_isi_live_execute(request(g_cpu.pc));
		CHECK(result.status() == (i == 1
		      ? GuestIsiLiveOutcomeStatus::FaultPrepared
		      : GuestIsiLiveOutcomeStatus::PostTransactionFatal));
		CHECK(result.reject_cause() == (i == 1
		      ? GuestIsiLiveRejectCause::None : physical_causes[i]));
		CHECK(result.has_transaction_result());
		CHECK(result.has_delivery_plan() == (i == 1));
	}

	static const TransactionMutation cpu[] = {
		TransactionMutation::CpuSr, TransactionMutation::CpuBat,
		TransactionMutation::CpuSdr1, TransactionMutation::CpuMsr,
		TransactionMutation::CpuSprg0, TransactionMutation::CpuSprg3,
		TransactionMutation::CpuGpr1, TransactionMutation::CpuLink,
		TransactionMutation::CpuPc, TransactionMutation::CpuOwner,
		TransactionMutation::CpuScope
	};
	for (unsigned i = 0; i < sizeof(cpu) / sizeof(cpu[0]); ++i) {
		reset_fixture();
		g_transaction_mutation = cpu[i];
		const GuestIsiLiveOutcome result =
			guest_isi_live_execute(request(g_cpu.pc));
		CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(result.reject_cause() == GuestIsiLiveRejectCause::SnapshotChanged);
		CHECK(!result.has_delivery_plan());
	}

	reset_fixture();
	g_transaction_mutation = TransactionMutation::CpuUnavailable;
	GuestIsiLiveOutcome result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::SnapshotUnavailable);
	CHECK(!result.has_delivery_plan());

	/* A protection fault proves preflight-before-R and fatal/no-plan closure if
	 * the exact live slot changes after the canonical transaction. */
	reset_fixture();
	g_transaction_result = fault_result(
		request(g_cpu.pc), InstructionFaultCause::Protection);
	g_transaction_mutation = TransactionMutation::Vector;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(!g_preflight_complete_at_transaction);
	CHECK(g_pte_r_mutated);
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::VectorInvalid);
	CHECK(!result.has_delivery_plan());

	/* A PTE-owned Guarded fault also sets R before reporting the ISI. */
	reset_fixture();
	g_transaction_result = fault_result(
		request(g_cpu.pc), InstructionFaultCause::Guarded);
	g_transaction_mutation = TransactionMutation::Prefix0;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(!g_preflight_complete_at_transaction);
	CHECK(g_pte_r_mutated);
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::HandlerInvalid);
	CHECK(!result.has_delivery_plan());

	/* Completed fetches are also revalidated because a successful PTE fetch may
	 * have set R even though it returned an opcode. */
	reset_fixture();
	g_transaction_result = InstructionTransactionResult();
	g_transaction_result.status = InstructionTransactionStatus::Completed;
	g_transaction_result.opcode = 0x60000000u;
	g_transaction_mutation = TransactionMutation::CpuScope;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::ResultInvalid);
	CHECK(!result.has_delivery_plan());
}

static void prepare_real_mode_completed()
{
	g_cpu.state.msr &= ~0x20u;
	const InstructionFetchRequest r = request(g_cpu.pc);
	g_transaction_result = real_completed_result(r);
	g_authenticate_completed = true;
}

static void test_real_mode_bootstrap()
{
	/* Exact production v02.27 begins in real mode before SDR1/KDP/SPRG3 and
	 * the ISI table exist. A canonical authenticated EA==PA fetch must not
	 * consult that absent exception-delivery geometry. */
	reset_fixture();
	prepare_real_mode_completed();
	g_cpu.state.sdr1 = 0;
	g_transaction_result.candidate.common.sdr1 = 0;
	g_cpu.sprg0 = 0;
	g_cpu.sprg3 = 0;
	g_span_capture_ok = false;
	g_words.clear();
	GuestIsiLiveOutcome result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::Completed);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::None);
	CHECK(result.has_transaction_result());
	CHECK(result.transaction_result().opcode == 0x7d6802a6u);
	CHECK(result.transaction_result().candidate.route ==
	      TranslationRoute::RealModeIdentity);
	CHECK(result.transaction_result().witness.authenticated());
	CHECK(!result.has_delivery_plan());
	CHECK(g_transaction_calls == 1u);
	CHECK(g_span_capture_calls == 0u);
	CHECK(g_span_current_calls == 0u);
	CHECK(g_word_capture_calls == 0u);
	CHECK(g_word_current_calls == 0u);

	/* The lexical opcode-test lease is not production bootstrap authority. It
	 * stays on the exact synthetic-vector path even with IR clear. */
	reset_fixture();
	g_exact_runtime = false;
	g_lexical_runtime = true;
	g_cpu.state.msr &= ~0x20u;
	g_span_capture_ok = false;
	expect_preflight_reject(GuestIsiLiveRejectCause::GeometryInvalid);

	/* IR-on can set PTE R before returning a fault, so missing delivery
	 * authority must still stop before the canonical transaction. */
	reset_fixture();
	g_span_capture_ok = false;
	expect_preflight_reject(GuestIsiLiveRejectCause::GeometryInvalid);

	reset_fixture();
	prepare_real_mode_completed();
	InstructionFetchRequest wrong = request(g_cpu.pc + 4u);
	result = guest_isi_live_execute(wrong);
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PreflightRejected);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::RequestMismatch);
	CHECK(g_transaction_calls == 0u);
	CHECK(g_span_capture_calls == 0u);

	reset_fixture();
	prepare_real_mode_completed();
	g_cpu.owner_cookie = 0;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);
	reset_fixture();
	prepare_real_mode_completed();
	g_cpu.scope_serial = 0;
	expect_preflight_reject(GuestIsiLiveRejectCause::SnapshotUnavailable);

	/* A caller-mutable candidate is never enough. The wrapper requires the
	 * sealed live witness and exact RealModeIdentity evidence. */
	for (unsigned malformed = 0; malformed < 8; ++malformed) {
		reset_fixture();
		prepare_real_mode_completed();
		switch (malformed) {
		case 0: g_authenticate_completed = false; break;
		case 1:
			g_transaction_result.candidate.route = TranslationRoute::Bat;
			g_transaction_result.candidate.bat.present = true;
			g_transaction_result.candidate.bat.instruction_bank = true;
			break;
		case 2:
			g_transaction_result.candidate.common.resolved_pa += 4u;
			break;
		case 3:
			g_transaction_result.candidate.common.msr |= 0x20u;
			break;
		case 4:
			g_transaction_result.candidate.common.storage = GuestStorage::Mmio;
			break;
		case 5:
			g_transaction_result.candidate.common.permission_claim =
				TranslationPermission::Denied;
			break;
		case 6:
			g_transaction_result.candidate.common.relevant_sr = 1;
			break;
		case 7:
			g_witness_candidate_mismatch = true;
			break;
		}
		result = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(result.status() ==
		      GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(result.reject_cause() == GuestIsiLiveRejectCause::ResultInvalid);
		CHECK(result.has_transaction_result());
		CHECK(!result.has_delivery_plan());
	}

	reset_fixture();
	g_cpu.state.msr &= ~0x20u;
	g_transaction_result = fault_result(
		request(g_cpu.pc), InstructionFaultCause::TranslationMiss);
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() == GuestIsiLiveRejectCause::ResultInvalid);
	CHECK(result.has_transaction_result());
	CHECK(!result.has_delivery_plan());

	static const TransactionMutation drifts[] = {
		TransactionMutation::CpuSr, TransactionMutation::CpuBat,
		TransactionMutation::CpuSdr1, TransactionMutation::CpuMsr,
		TransactionMutation::CpuSprg0, TransactionMutation::CpuSprg3,
		TransactionMutation::CpuGpr1, TransactionMutation::CpuLink,
		TransactionMutation::CpuPc, TransactionMutation::CpuOwner,
		TransactionMutation::CpuScope
	};
	for (unsigned i = 0; i < sizeof(drifts) / sizeof(drifts[0]); ++i) {
		reset_fixture();
		prepare_real_mode_completed();
		g_transaction_mutation = drifts[i];
		result = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(result.status() ==
		      GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(result.reject_cause() ==
		      GuestIsiLiveRejectCause::SnapshotChanged);
		CHECK(!result.has_delivery_plan());
	}

	reset_fixture();
	prepare_real_mode_completed();
	g_transaction_mutation = TransactionMutation::Runtime;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
	CHECK(result.reject_cause() ==
	      GuestIsiLiveRejectCause::UnsupportedRuntime);
	CHECK(!result.has_delivery_plan());

	/* Canonical endpoint/PML rejection is result-bearing but cannot fall
	 * through to vector preflight or the legacy raw fetch. */
	reset_fixture();
	g_cpu.state.msr &= ~0x20u;
	g_transaction_result = InstructionTransactionResult();
	g_transaction_result.status = InstructionTransactionStatus::Rejected;
	g_transaction_result.reject = InstructionRejectCause::SnapshotChanged;
	result = guest_isi_live_execute(request(g_cpu.pc));
	CHECK(result.status() == GuestIsiLiveOutcomeStatus::TransactionRejected);
	CHECK(result.has_transaction_result());
	CHECK(result.transaction_result().reject ==
	      InstructionRejectCause::SnapshotChanged);
	CHECK(!result.has_delivery_plan());
}

static void test_xlate_boot_admission()
{
	reset_fixture();
	g_exact_runtime = true;
	CHECK(guest_isi_live_admission_snapshot().rom_authorized);
	CHECK(!guest_isi_live_admission_snapshot().xlate_admitted);
	CHECK(guest_isi_live_xlate_admit());
	CHECK(guest_isi_live_admission_snapshot().xlate_admitted);

	guest_isi_live_xlate_reset_boot();
	CHECK(!guest_isi_live_admission_snapshot().xlate_admitted);
	CHECK(guest_isi_live_admission_snapshot().rom_authorized);
	g_exact_runtime = false;
	CHECK(!guest_isi_live_xlate_admit());
	CHECK(!guest_isi_live_admission_snapshot().xlate_admitted);
	g_exact_runtime = true;
	CHECK(guest_isi_live_xlate_admit());
	CHECK(guest_isi_live_admission_snapshot().xlate_admitted);
	guest_isi_live_xlate_reset_boot();
}

static void test_v0228_independent_row()
{
	/* 1. v02.28 alone authorizes the ISI route, XLATE admission, and both
	 *    System/Alternate tables using v02.28's independently measured PA. */
	g_fixture_isi_handler = kIsiHandlerV0228;
	const uint32_t admitted[] = { 0x360u, 0x420u };
	for (unsigned i = 0; i < 2; ++i) {
		reset_fixture(admitted[i]);
		g_exact_runtime = false;
		g_v0228_runtime = true;
		CHECK(guest_isi_live_route_authorized());
		const GuestIsiLiveOutcome ok = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(ok.status() == GuestIsiLiveOutcomeStatus::FaultPrepared);
		CHECK(ok.has_delivery_plan());
		CHECK(ok.delivery_plan().handler_pc() == kIsiHandlerV0228);
	}

	/* XLATE admission succeeds on v02.28 alone. */
	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	guest_isi_live_xlate_reset_boot();
	CHECK(guest_isi_live_xlate_admit());
	CHECK(guest_isi_live_admission_snapshot().xlate_admitted);
	guest_isi_live_xlate_reset_boot();

	/* 2. Negative checks: MemRetry table, v02.28 static alias, v02.24 vector,
	 *    and corrupted prefix all fail closed. */
	reset_fixture(0x4e0u);
	g_exact_runtime = false;
	g_v0228_runtime = true;
	expect_preflight_reject(GuestIsiLiveRejectCause::RouteInvalid);

	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	g_words[g_cpu.sprg3 + 0x10u] = kStaticIsiAliasV0228;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);

	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	g_words[g_cpu.sprg3 + 0x10u] = kIsiHandlerV0224;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);

	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	g_words[kIsiHandlerV0228 + 8u] ^= 1u;
	expect_preflight_reject(GuestIsiLiveRejectCause::HandlerInvalid);

	/* 3. Mid-preflight family flip (v02.27 -> v02.28) during IR=1 fault
	 *    MUST fail closed: proves kIsiRecipeV0228 is a distinct row pointer
	 *    from kIsiRecipeV0227 (would have falsely passed when v02.28 rode v02.27). */
	reset_fixture();
	g_identity_flip_v28_call = 4u;
	{
		const GuestIsiLiveOutcome out = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(out.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(out.reject_cause() == GuestIsiLiveRejectCause::UnsupportedRuntime);
		CHECK(!out.has_delivery_plan());
	}

	/* 4. Real-mode IR=0 bootstrap on exact v02.28 completes without vector
	 *    geometry, and rejects both revocation and v02.27 -> v02.28 flip. */
	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	prepare_real_mode_completed();
	g_cpu.state.sdr1 = 0;
	g_transaction_result.candidate.common.sdr1 = 0;
	g_cpu.sprg0 = 0;
	g_cpu.sprg3 = 0;
	g_span_capture_ok = false;
	g_words.clear();
	{
		const GuestIsiLiveOutcome out = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(out.status() == GuestIsiLiveOutcomeStatus::Completed);
		CHECK(out.reject_cause() == GuestIsiLiveRejectCause::None);
		CHECK(!out.has_delivery_plan());
		CHECK(g_span_capture_calls == 0u);
		CHECK(g_word_capture_calls == 0u);
	}

	reset_fixture();
	g_exact_runtime = false;
	g_v0228_runtime = true;
	prepare_real_mode_completed();
	g_transaction_mutation = TransactionMutation::RuntimeV28;
	{
		const GuestIsiLiveOutcome out = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(out.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(out.reject_cause() == GuestIsiLiveRejectCause::UnsupportedRuntime);
		CHECK(!out.has_delivery_plan());
	}

	reset_fixture();
	prepare_real_mode_completed();
	g_transaction_mutation = TransactionMutation::FlipFamilyV27ToV28;
	{
		const GuestIsiLiveOutcome out = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(out.status() == GuestIsiLiveOutcomeStatus::PostTransactionFatal);
		CHECK(out.reject_cause() == GuestIsiLiveRejectCause::UnsupportedRuntime);
		CHECK(!out.has_delivery_plan());
	}

	g_fixture_isi_handler = kIsiHandler;
}

/* #1165.  Same two-phase shape as test_guest_dsi_live.cpp and for the same
 * reason: the operator gate that admits the v02.24 row latches its intent on
 * first use, so a single process can witness only one gate state, and
 * "default-off" is the property that most needs a test. */
static void test_v0224_row_gate_default_off()
{
	/* v02.24 identity, v02.24 vector in guest memory: only the unset gate is
	 * withholding the route. */
	g_fixture_isi_handler = kIsiHandlerV0224;
	reset_fixture();
	g_exact_runtime = false;
	g_v0224_runtime = true;
	CHECK(!guest_isi_live_route_authorized());
	g_fixture_isi_handler = kIsiHandler;
	g_v0224_runtime = false;
}

static void test_v0224_row_armed()
{
	CHECK(setenv("NS_GUEST_INSTRUCTION_MMU", "1", 1) == 0);

	/* 1. Armed + v02.24 identity + v02.24 vector: authorized, and the staged
	 *    plan enters v02.24's handler PA rather than v02.27's. */
	g_fixture_isi_handler = kIsiHandlerV0224;
	reset_fixture();
	g_exact_runtime = false;
	g_v0224_runtime = true;
	CHECK(guest_isi_live_route_authorized());
	const GuestIsiLiveOutcome ok = guest_isi_live_execute(request(g_cpu.pc));
	(void)0;
	CHECK(ok.status() == GuestIsiLiveOutcomeStatus::FaultPrepared);
	CHECK(ok.has_delivery_plan());
	CHECK(ok.delivery_plan().handler_pc() == kIsiHandlerV0224);

	/* 2. The v02.24 row rejects its OWN static alias, exactly as the v02.27
	 *    row does -- a static-alias vector never authorizes a live plan. */
	reset_fixture();
	g_exact_runtime = false;
	g_v0224_runtime = true;
	g_words[g_cpu.sprg3 + 0x10u] = kStaticIsiAliasV0224;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);

	/* 3. Rows do not cross-authorize: v02.24 identity with v02.27's vector. */
	reset_fixture();
	g_exact_runtime = false;
	g_v0224_runtime = true;
	g_words[g_cpu.sprg3 + 0x10u] = kIsiHandler;
	expect_preflight_reject(GuestIsiLiveRejectCause::VectorInvalid);

	/* 4. Arming the gate cannot move an existing family's PAs. */
	g_fixture_isi_handler = kIsiHandler;
	reset_fixture();
	g_exact_runtime = true;
	g_v0224_runtime = true;
	{
		const GuestIsiLiveOutcome out = guest_isi_live_execute(request(g_cpu.pc));
		CHECK(out.status() == GuestIsiLiveOutcomeStatus::FaultPrepared);
		CHECK(out.delivery_plan().handler_pc() == kIsiHandler);
	}

	/* 5. Armed with no family bit at all: still refused. */
	g_exact_runtime = false;
	g_v0224_runtime = false;
	CHECK(!guest_isi_live_route_authorized());
}

int main(int argc, char **argv)
{
	(void)argc;
	if (getenv("NS_TEST_ISI_V0224_ARMED") != NULL) {
		test_v0224_row_armed();
		printf("test_guest_isi_live: %u checks passed (gate armed)\n", n_pass);
		return 0;
	}
	unsetenv("NS_M18_V0224_MMU_AUTH");
	/* Published logical geometry is required in addition to the exact v02.13
	 * family seal; neither fact alone admits the architectural fetch route. */
	g_exact_runtime = false;
	g_v0213_runtime = true;
	ns_m18_natmem_logical_base = 0;
	CHECK(!guest_isi_live_route_authorized());
	ns_m18_natmem_logical_base = 0x400100000000ull;
	CHECK(!guest_isi_live_route_authorized());
	ns_m18_packed_translation_active = 1;
	CHECK(guest_isi_live_route_authorized());
	g_v0213_runtime = false;
	ns_m18_natmem_logical_base = 0;
	ns_m18_packed_translation_active = 0;
	/* The production facade now requires the explicit exact route intent as
	 * well as one authority source.  Set it before the process-cached query is
	 * first evaluated; individual cases continue to vary sealed identity. */
	CHECK(setenv("NS_GUEST_INSTRUCTION_MMU", "1", 1) == 0);
	test_sealed_defaults();
	test_system_alternate_cause_and_msr_matrix();
	test_preflight_negatives();
	test_request_mismatch();
	test_result_classes_and_fault_validation();
	test_post_transaction_revalidation();
	test_real_mode_bootstrap();
	test_v0228_independent_row();
	test_v0224_row_gate_default_off();
	test_xlate_boot_admission();
	printf("test_guest_isi_live: %u checks passed (gate default-off)\n", n_pass);
	setenv("NS_TEST_ISI_V0224_ARMED", "1", 1);
	setenv("NS_M18_V0224_MMU_AUTH", "1", 1);
	execv(argv[0], argv);
	fprintf(stderr, "test_guest_isi_live: FAILED to re-exec for the armed "
	                "phase -- the v02.24 row was NOT tested\n");
	return 1;
}
