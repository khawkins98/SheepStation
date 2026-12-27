/*
 * test_guest_instruction_mmu.cpp - Pure instruction transaction tests.
 *
 * The fake backend makes transaction ordering and stop points observable. It
 * is intentionally injectable, so every successful witness must stay
 * unresolved and no architectural fault may imply live ISI authority.
 */
#include "guest_instruction_mmu_backend.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace newsheep::nkdr;

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); ++n_pass; } while (0)

static const uint32_t kPmemBytes = 0x100000u;
static const uint32_t kSdr1 = 0x00080000u;
static const uint32_t kEa = 0x10012120u;
static const uint32_t kVsid = 0x00123456u;
static const uint32_t kRpn = 0x00050u;
static const uint32_t kR = 0x00000100u;
static const uint32_t kC = 0x00000080u;
static const uint32_t kG = 0x00000008u;

struct FakeBackend {
	uint32_t pmem[kPmemBytes / 4];
	char events[256];
	unsigned event_count;
	bool fail_phys_read;
	uint32_t fail_phys_address;
	InstructionArchStateRevalidation state_status;
	InstructionEndpointStatus classify_status;
	InstructionEndpointRevalidation endpoint_status;
	InstructionEndpointKind endpoint_kind;
	bool mismatch_token;
	bool fail_endpoint;
	uint32_t endpoint_word;
	uint32_t pte1_address;
	bool mutate_on_state;
	uint32_t mutate_on_state_mask;
	uint32_t mutate_on_state_value;
	bool install_pte_on_state;
	bool mutate_arch_sr;
	uint8_t mutate_arch_sr_index;
	uint32_t mutate_arch_sr_mask;
	uint32_t mutate_arch_sr_value;
	bool mutate_arch_bat;
	uint8_t mutate_arch_bat_index;
	uint32_t mutate_arch_bat_mask;
	uint32_t mutate_arch_bat_value;
	InstructionPteCasStatus cas_script[8];
	uint32_t cas_observed[8];
	unsigned cas_script_count;
	unsigned cas_script_pos;
	uint32_t last_cas_expected;
	uint32_t last_cas_desired;
};

static void record(FakeBackend *fake, char event)
{
	if (fake->event_count + 1u < sizeof(fake->events)) {
		fake->events[fake->event_count++] = event;
		fake->events[fake->event_count] = '\0';
	}
}

static uint32_t pteg_base(uint32_t vsid, uint32_t page_index,
	                      uint32_t sdr1, bool secondary)
{
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = (~hash) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

static void install_pte(FakeBackend *fake,
	                    const paged_mmu_arch_state_t &state, uint32_t ea,
	                    uint32_t rpn, uint32_t pp, uint32_t attributes = 0)
{
	const uint32_t vsid = state.sr[ea >> 28] & 0x00ffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t api = (page_index >> 10) & 0x3fu;
	const uint32_t base = pteg_base(vsid, page_index, state.sdr1, false);
	fake->pmem[base / 4] = 0x80000000u | (vsid << 7) | api;
	fake->pmem[(base + 4u) / 4] =
		(rpn << 12) | (pp & 3u) | attributes;
	fake->pte1_address = base + 4u;
}

static bool fake_read_phys(void *opaque, uint32_t pa, uint32_t *out)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'P');
	if (!out || pa > kPmemBytes - 4u ||
	    (fake->fail_phys_read && pa == fake->fail_phys_address))
		return false;
	*out = fake->pmem[pa / 4];
	return true;
}

static InstructionArchStateRevalidation fake_state_current(
	void *opaque, const paged_mmu_arch_state_t *expected)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'S');
	if (fake->install_pte_on_state && expected)
		install_pte(fake, *expected, kEa, kRpn, 2u);
	if (fake->mutate_on_state) {
		uint32_t &pte1 = fake->pmem[fake->pte1_address / 4];
		pte1 = (pte1 & ~fake->mutate_on_state_mask) |
		       (fake->mutate_on_state_value & fake->mutate_on_state_mask);
	}
	/* Adversarial only: a real backend must return Changed. Exact rewalk must
	 * still reject a backend that mutates this test fixture and lies with Same. */
	if (expected && fake->mutate_arch_sr) {
		paged_mmu_arch_state_t *state =
			const_cast<paged_mmu_arch_state_t *>(expected);
		uint32_t &sr = state->sr[fake->mutate_arch_sr_index & 0xfu];
		sr = (sr & ~fake->mutate_arch_sr_mask) |
		     (fake->mutate_arch_sr_value & fake->mutate_arch_sr_mask);
	}
	if (expected && fake->mutate_arch_bat) {
		paged_mmu_arch_state_t *state =
			const_cast<paged_mmu_arch_state_t *>(expected);
		uint32_t &bat = state->bat[fake->mutate_arch_bat_index & 0xfu];
		bat = (bat & ~fake->mutate_arch_bat_mask) |
		      (fake->mutate_arch_bat_value & fake->mutate_arch_bat_mask);
	}
	return fake->state_status;
}

static InstructionEndpointStatus fake_classify(
	void *opaque, uint32_t pa, uint8_t width,
	InstructionEndpointToken *out)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'C');
	if (fake->classify_status != InstructionEndpointStatus::Resolved)
		return fake->classify_status;
	if (!out)
		return InstructionEndpointStatus::Failure;
	out->kind = fake->endpoint_kind;
	out->pa = fake->mismatch_token ? pa + 4u : pa;
	out->width = width;
	out->identity = 0x1122334455667788ull;
	out->generation = 7u;
	return InstructionEndpointStatus::Resolved;
}

static InstructionEndpointRevalidation fake_endpoint_current(
	void *opaque, const InstructionEndpointToken *)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'E');
	return fake->endpoint_status;
}

static InstructionPteCasStatus fake_cas(
	void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'A');
	fake->last_cas_expected = expected;
	fake->last_cas_desired = desired;
	if (pa != fake->pte1_address || !out_observed)
		return InstructionPteCasStatus::Failure;
	if (fake->cas_script_pos < fake->cas_script_count) {
		const unsigned pos = fake->cas_script_pos++;
		const InstructionPteCasStatus scripted = fake->cas_script[pos];
		if (scripted == InstructionPteCasStatus::Mismatch) {
			fake->pmem[pa / 4] = fake->cas_observed[pos];
			*out_observed = fake->cas_observed[pos];
			return scripted;
		}
		if (scripted == InstructionPteCasStatus::Failure)
			return scripted;
	}
	const uint32_t current = fake->pmem[pa / 4];
	if (current != expected) {
		*out_observed = current;
		return InstructionPteCasStatus::Mismatch;
	}
	fake->pmem[pa / 4] = desired;
	*out_observed = expected;
	return InstructionPteCasStatus::Exchanged;
}

static bool fake_read_endpoint(void *opaque,
	                           const InstructionEndpointToken *, uint32_t *out)
{
	FakeBackend *fake = static_cast<FakeBackend *>(opaque);
	record(fake, 'R');
	if (fake->fail_endpoint || !out)
		return false;
	*out = fake->endpoint_word;
	return true;
}

static GuestInstructionMmuBackend make_backend(FakeBackend *fake)
{
	GuestInstructionMmuBackend backend;
	backend.opaque = fake;
	backend.read_phys_be32 = fake_read_phys;
	backend.arch_state_still_current = fake_state_current;
	backend.classify_endpoint = fake_classify;
	backend.endpoint_still_current = fake_endpoint_current;
	backend.compare_exchange_pte1_be32 = fake_cas;
	backend.read_endpoint_be32 = fake_read_endpoint;
	return backend;
}

static void reset_fake(FakeBackend *fake)
{
	memset(fake, 0, sizeof(*fake));
	fake->state_status = InstructionArchStateRevalidation::Same;
	fake->classify_status = InstructionEndpointStatus::Resolved;
	fake->endpoint_status = InstructionEndpointRevalidation::Same;
	fake->endpoint_kind = InstructionEndpointKind::Ram;
	fake->endpoint_word = 0x7c0802a6u; /* mflr r0; deliberately guest BE scalar */
}

static paged_mmu_arch_state_t pte_state(FakeBackend *fake,
	                                   uint32_t attributes = 0,
	                                   uint32_t pp = 2u)
{
	paged_mmu_arch_state_t state;
	memset(&state, 0, sizeof(state));
	state.msr = 0x20u;
	state.sdr1 = kSdr1;
	state.sr[kEa >> 28] = kVsid;
	state.mapping_generation = 9u;
	install_pte(fake, state, kEa, kRpn, pp, attributes);
	return state;
}

static InstructionFetchRequest request(uint32_t ea)
{
	InstructionFetchRequest req;
	req.source = GuestAddress::claim_effective(ea, AccessIntent::PpcFetch);
	req.kind = AccessKind::PpcInstructionFetch;
	req.width = 4;
	req.byte_order = GuestByteOrder::BigEndian;
	return req;
}

static void check_completed_untrusted(
	const InstructionTransactionResult &result)
{
	CHECK(result.status == InstructionTransactionStatus::Completed);
	CHECK(result.fault == InstructionFaultCause::None);
	CHECK(result.reject == InstructionRejectCause::None);
	CHECK(result.candidate_present);
	CHECK(validate_translation_evidence_candidate(result.candidate) ==
	      WitnessValidation::StructurallyComplete);
	CHECK(result.witness.state() == WitnessState::Unresolved);
	CHECK(!result.witness.authenticated());
	CHECK(result.witness.untrusted_candidate_present());
}

static void check_fault(const InstructionTransactionResult &result,
	                    InstructionFaultCause cause, uint32_t ea)
{
	CHECK(result.status == InstructionTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == cause);
	CHECK(result.reject == InstructionRejectCause::None);
	CHECK(result.fault_ea == ea);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
}

static void check_no_event(const FakeBackend &fake, char event)
{
	CHECK(strchr(fake.events, event) == 0);
}

int main()
{
	FakeBackend fake;
	GuestInstructionMmuBackend backend;
	InstructionTransactionResult result;
	paged_mmu_arch_state_t state;

	printf("Battery 1: PTE success performs two walks, R-only CAS, and BE32 fetch\n");
	reset_fake(&fake);
	state = pte_state(&fake);
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPEAR") == 0);
	CHECK(result.fault_ea == kEa);
	CHECK(result.opcode == 0x7c0802a6u);
	CHECK(result.candidate.route == TranslationRoute::Pte);
	CHECK(result.candidate.common.kind == AccessKind::PpcInstructionFetch);
	CHECK(result.candidate.common.width == 4u);
	CHECK(result.candidate.common.byte_order == GuestByteOrder::BigEndian);
	CHECK(result.candidate.pte.pte1 == ((kRpn << 12) | 2u));
	CHECK(result.candidate.pte.requested_rc_delta == kR);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR));
	CHECK((fake.pmem[fake.pte1_address / 4] & kC) == 0u);
	CHECK(fake.last_cas_expected == ((kRpn << 12) | 2u));
	CHECK(fake.last_cas_desired == ((kRpn << 12) | 2u | kR));

	/* Existing R needs no CAS; existing C is preserved and never required. */
	reset_fake(&fake);
	state = pte_state(&fake, kR | kC);
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPER") == 0);
	CHECK(result.candidate.pte.requested_rc_delta == 0u);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR | kC));

	/* A C-only race is mergeable; the transaction then requests only missing R. */
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = InstructionPteCasStatus::Mismatch;
	fake.cas_observed[0] = (kRpn << 12) | 2u | kC;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPEAAR") == 0);
	CHECK(result.candidate.pte.pte1 == ((kRpn << 12) | 2u | kC));
	CHECK(result.candidate.pte.requested_rc_delta == kR);
	CHECK(fake.last_cas_desired == ((kRpn << 12) | 2u | kR | kC));
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR | kC));

	printf("Battery 2: identity, IBAT, RAM/ROM, and endpoint policy\n");
	for (unsigned rom = 0; rom < 2; ++rom) {
		reset_fake(&fake);
		memset(&state, 0, sizeof(state)); /* IR=0, EA=PA */
		fake.endpoint_kind = rom ? InstructionEndpointKind::Rom
		                         : InstructionEndpointKind::Ram;
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			request(0x00002000u), state, backend);
		check_completed_untrusted(result);
		CHECK(strcmp(fake.events, "CSER") == 0);
		CHECK(result.candidate.route == TranslationRoute::RealModeIdentity);
		CHECK(result.candidate.common.resolved_pa == 0x00002000u);
		CHECK(result.candidate.common.storage == GuestStorage::Memory);
		CHECK(result.candidate.pte.requested_rc_delta == 0u);
	}

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	state.msr = 0x20u;
	state.bat[0] = 0x80000000u | 0x2u;
	state.bat[1] = 0x20000000u | 0x2u;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(
		request(0x80001000u), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "CSER") == 0);
	CHECK(result.candidate.route == TranslationRoute::Bat);
	CHECK(result.candidate.bat.present);
	CHECK(result.candidate.bat.instruction_bank);
	CHECK(result.candidate.bat.pair == 0u);
	CHECK(result.candidate.common.resolved_pa == 0x20001000u);

	/* A resolved MMIO span is still never an instruction endpoint. */
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.endpoint_kind = InstructionEndpointKind::Mmio;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(
		request(0x00003000u), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackingUnsupported);
	CHECK(strcmp(fake.events, "C") == 0);
	check_no_event(fake, 'R');

	printf("Battery 3: malformed requests stop before translation and callbacks\n");
	InstructionFetchRequest invalid[10];
	for (unsigned i = 0; i < 10; ++i)
		invalid[i] = request(0x2000u);
	invalid[0].source = GuestAddress::claim_machine_physical(
		0x2000u, AccessIntent::PpcFetch);
	invalid[1].source = GuestAddress::claim_effective_machine_pointer(
		0x2000u, AccessIntent::PpcFetch);
	invalid[2].source = GuestAddress::claim_dr_private(
		0x2000u, AccessIntent::PpcFetch);
	invalid[3].source = GuestAddress::claim_effective(
		0x2000u, AccessIntent::Dr68kFetch);
	invalid[4].kind = AccessKind::DataRead;
	invalid[5].width = 8u;
	invalid[6].byte_order = GuestByteOrder::LittleEndian;
	invalid[7] = request(0xffffffffu);
	invalid[8] = request(0x00001fffu);
	invalid[9] = request(0x00002002u);
	const InstructionRejectCause invalid_cause[10] = {
		InstructionRejectCause::InvalidClaim,
		InstructionRejectCause::InvalidClaim,
		InstructionRejectCause::InvalidClaim,
		InstructionRejectCause::InvalidClaim,
		InstructionRejectCause::UnsupportedKind,
		InstructionRejectCause::UnsupportedWidth,
		InstructionRejectCause::UnsupportedByteOrder,
		InstructionRejectCause::AddressOverflow,
		InstructionRejectCause::CrossPage,
		InstructionRejectCause::Unaligned
	};
	for (unsigned i = 0; i < 10; ++i) {
		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			invalid[i], state, backend);
		CHECK(result.status == InstructionTransactionStatus::Rejected);
		CHECK(result.reject == invalid_cause[i]);
		CHECK(fake.event_count == 0u);
		CHECK(!result.witness.authenticated());
	}

	printf("Battery 4: fault classes rewalk exactly and never read endpoints\n");
	struct FaultRow {
		InstructionFaultCause cause;
		uint32_t sr_bits;
	};
	static const FaultRow segment_faults[] = {
		{ InstructionFaultCause::DirectStore, 0x80000000u },
		{ InstructionFaultCause::NoExecute, 0x10000000u }
	};
	for (unsigned i = 0; i < sizeof(segment_faults) / sizeof(segment_faults[0]); ++i) {
		reset_fake(&fake);
		state = pte_state(&fake);
		state.sr[kEa >> 28] |= segment_faults[i].sr_bits;
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			request(kEa), state, backend);
		check_fault(result, segment_faults[i].cause, kEa);
		CHECK(strcmp(fake.events, "S") == 0);
		check_no_event(fake, 'C');
		check_no_event(fake, 'A');
		check_no_event(fake, 'R');
	}

	/* A genuine miss scans both PTEGs twice and never falls back to same PA. */
	reset_fake(&fake);
	state = pte_state(&fake);
	memset(fake.pmem, 0, sizeof(fake.pmem));
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_fault(result, InstructionFaultCause::TranslationMiss, kEa);
	CHECK(fake.event_count == 33u); /* 16 PTE0 reads, S, then 16 reads */
	CHECK(fake.events[16] == 'S');
	check_no_event(fake, 'C');
	check_no_event(fake, 'A');
	check_no_event(fake, 'R');

	/* PTE protection owns R-before-fault, but never C or backing access. */
	reset_fake(&fake);
	state = pte_state(&fake, 0u, 0u);
	state.sr[kEa >> 28] |= 0x40000000u; /* supervisor Ks=1, PP0 denied */
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_fault(result, InstructionFaultCause::Protection, kEa);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] == ((kRpn << 12) | kR));
	CHECK((fake.pmem[fake.pte1_address / 4] & kC) == 0u);
	check_no_event(fake, 'C');
	check_no_event(fake, 'R');

	/* A PTE-backed Guarded fetch sets R before the Guarded ISI. Guarded is
	 * evaluated after the in-order page-table reference in MPC7400 Table 5-8. */
	reset_fake(&fake);
	state = pte_state(&fake, kG, 2u);
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_fault(result, InstructionFaultCause::Guarded, kEa);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kG | kR));
	check_no_event(fake, 'C');

	/* Walker priority is non-vacuous: denied+G is Protection and therefore
	 * performs the matched-PTE protection R update, while retaining G. */
	reset_fake(&fake);
	state = pte_state(&fake, kG, 0u);
	state.sr[kEa >> 28] |= 0x40000000u;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_fault(result, InstructionFaultCause::Protection, kEa);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | kG | kR));

	/* Protection takes the same bounded R/C race contract: preserve a
	 * concurrently observed C, request R only, then return the original fault. */
	reset_fake(&fake);
	state = pte_state(&fake, 0u, 0u);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 1;
	fake.cas_script[0] = InstructionPteCasStatus::Mismatch;
	fake.cas_observed[0] = (kRpn << 12) | kC;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	check_fault(result, InstructionFaultCause::Protection, kEa);
	CHECK(strcmp(fake.events, "PPSPPAA") == 0);
	CHECK(fake.last_cas_desired == ((kRpn << 12) | kR | kC));
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | kR | kC));
	check_no_event(fake, 'C');
	check_no_event(fake, 'R');

	/* Any non-R/C change at the protected owner invalidates the fault instead
	 * of setting R in a replacement mapping. */
	reset_fake(&fake);
	state = pte_state(&fake, 0u, 0u);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 1;
	fake.cas_script[0] = InstructionPteCasStatus::Mismatch;
	fake.cas_observed[0] = (kRpn + 1u) << 12;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK((fake.pmem[fake.pte1_address / 4] & kR) == 0u);
	check_no_event(fake, 'C');
	check_no_event(fake, 'R');

	/* IBAT denial owns no PTE and requires no physical read. PEM Table 7-10:
	 * IBATxL has no G bit, so setting bit 28 (kG) on a permitted IBAT does
	 * not fault Guarded and resolves normally through TranslationRoute::Bat. */
	{
		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		state.msr = 0x20u;
		state.bat[0] = 0x80000000u | 0x2u;
		state.bat[1] = 0x20000000u; /* PP=00 -> Protection */
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			request(0x80001000u), state, backend);
		check_fault(result, InstructionFaultCause::Protection, 0x80001000u);
		CHECK(strcmp(fake.events, "S") == 0);
		check_no_event(fake, 'P');
		check_no_event(fake, 'A');
		check_no_event(fake, 'C');

		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		state.msr = 0x20u;
		state.bat[0] = 0x80000000u | 0x2u;
		state.bat[1] = 0x20000000u | 0x2u | kG; /* bit 28 ignored on IBAT */
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			request(0x80001000u), state, backend);
		check_completed_untrusted(result);
		CHECK(strcmp(fake.events, "CSER") == 0);
		CHECK(result.candidate.route == TranslationRoute::Bat);
		CHECK(result.candidate.common.resolved_pa == 0x20001000u);
	}

	printf("Battery 5: stale fault/route/endpoint observations fail closed\n");
	/* A page installed between miss walks invalidates the earlier miss. */
	reset_fake(&fake);
	state = pte_state(&fake);
	memset(fake.pmem, 0, sizeof(fake.pmem));
	fake.install_pte_on_state = true;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::RouteChanged);
	check_no_event(fake, 'C');
	check_no_event(fake, 'R');

	/* Clearing N while lying Same must not deliver the stale no-execute fault. */
	reset_fake(&fake);
	state = pte_state(&fake);
	state.sr[kEa >> 28] |= 0x10000000u;
	fake.mutate_arch_sr = true;
	fake.mutate_arch_sr_index = static_cast<uint8_t>(kEa >> 28);
	fake.mutate_arch_sr_mask = 0x10000000u;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "SPP") == 0);

	/* A PTE remap between successful walks stops before endpoint-current/CAS/read. */
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.mutate_on_state = true;
	fake.mutate_on_state_mask = 0xfffff000u;
	fake.mutate_on_state_value = (kRpn + 1u) << 12;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPCSPP") == 0);
	check_no_event(fake, 'E');
	check_no_event(fake, 'A');
	check_no_event(fake, 'R');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.state_status = InstructionArchStateRevalidation::Changed;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::SnapshotChanged);
	CHECK(strcmp(fake.events, "PPCS") == 0);

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.endpoint_status = InstructionEndpointRevalidation::Changed;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "PPCSPPE") == 0);
	check_no_event(fake, 'A');
	check_no_event(fake, 'R');

	printf("Battery 6: CAS/backend failures cannot become fetches or faults\n");
	/* A non-R/C mismatch is a remap, not a race the transaction may merge. */
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = InstructionPteCasStatus::Mismatch;
	fake.cas_observed[0] = ((kRpn + 1u) << 12) | 2u;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPCSPPEA") == 0);
	check_no_event(fake, 'R');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 4;
	for (unsigned i = 0; i < 4; ++i) {
		fake.cas_script[i] = InstructionPteCasStatus::Mismatch;
		fake.cas_observed[i] = (kRpn << 12) | 2u |
		                       ((i & 1u) ? 0u : kC);
	}
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::RcRetryLimit);
	CHECK(strcmp(fake.events, "PPCSPPEAAAA") == 0);
	check_no_event(fake, 'R');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = InstructionPteCasStatus::Failure;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPEA") == 0);

	/* Missing R-CAS authority stops after endpoint and route validation. */
	reset_fake(&fake);
	state = pte_state(&fake);
	backend = make_backend(&fake);
	backend.compare_exchange_pte1_be32 = 0;
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPE") == 0);
	check_no_event(fake, 'R');

	/* The same missing authority cannot deliver a matching-PTE protection ISI. */
	reset_fake(&fake);
	state = pte_state(&fake, 0u, 0u);
	state.sr[kEa >> 28] |= 0x40000000u;
	backend = make_backend(&fake);
	backend.compare_exchange_pte1_be32 = 0;
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPSPP") == 0);
	check_no_event(fake, 'C');
	check_no_event(fake, 'R');

	/* Endpoint read is last. Failure is fatal because R may already be committed. */
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.fail_endpoint = true;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Fatal);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPEAR") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR));
	CHECK(!result.witness.authenticated());

	static const InstructionEndpointStatus endpoint_failures[] = {
		InstructionEndpointStatus::Unsupported,
		InstructionEndpointStatus::Span,
		InstructionEndpointStatus::Failure
	};
	static const InstructionRejectCause endpoint_rejects[] = {
		InstructionRejectCause::BackingUnsupported,
		InstructionRejectCause::EndpointSpan,
		InstructionRejectCause::BackendFailure
	};
	for (unsigned i = 0; i < 3; ++i) {
		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		fake.classify_status = endpoint_failures[i];
		backend = make_backend(&fake);
		result = guest_instruction_mmu_execute_untrusted(
			request(0x2000u), state, backend);
		CHECK(result.status == InstructionTransactionStatus::Rejected);
		CHECK(result.reject == endpoint_rejects[i]);
		CHECK(strcmp(fake.events, "C") == 0);
		check_no_event(fake, 'S');
		check_no_event(fake, 'R');
	}

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.mismatch_token = true;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(
		request(0x2000u), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::EvidenceInvalid);
	CHECK(strcmp(fake.events, "C") == 0);

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.endpoint_status = InstructionEndpointRevalidation::Failure;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPE") == 0);
	check_no_event(fake, 'A');
	check_no_event(fake, 'R');

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.endpoint_kind = InstructionEndpointKind::Invalid;
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(
		request(0x2000u), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::EvidenceInvalid);

	/* PTE walker backend failure cannot be recast as an architectural miss. */
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.fail_phys_read = true;
	fake.fail_phys_address = pteg_base(
		kVsid, (kEa >> 12) & 0xffffu, kSdr1, false);
	backend = make_backend(&fake);
	result = guest_instruction_mmu_execute_untrusted(request(kEa), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "P") == 0);
	check_no_event(fake, 'C');

	/* Missing callbacks fail at their first required seam. */
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	backend = make_backend(&fake);
	backend.classify_endpoint = 0;
	result = guest_instruction_mmu_execute_untrusted(
		request(0x2000u), state, backend);
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(fake.event_count == 0u);

	printf("test_guest_instruction_mmu: %d checks PASS\n", n_pass);
	return 0;
}
