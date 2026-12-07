/*
 * test_guest_data_mmu.cpp - Pure canonical-data mechanism tests.
 *
 * The fake backend records every callback. These tests assert the transaction
 * order and all stop points without providing a live authority surface; every
 * successful result must retain an unresolved witness.
 */
#include "guest_data_mmu_backend.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace newsheep::nkdr;

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static const uint32_t kPmemBytes = 0x100000u;
static const uint32_t kSdr1 = 0x00080000u;
static const uint32_t kEa = 0x10012120u;
static const uint32_t kVsid = 0x00123456u;
static const uint32_t kRpn = 0x00050u;
static const uint32_t kR = 0x00000100u;
static const uint32_t kC = 0x00000080u;

struct FakeBackend {
	uint32_t pmem[kPmemBytes / 4];
	char events[256];
	unsigned event_count;
	bool fail_phys_read;
	uint32_t fail_phys_address;
	DataArchStateRevalidation state_status;
	DataEndpointStatus classify_status;
	DataEndpointRevalidation endpoint_status;
	DataEndpointKind endpoint_kind;
	bool mismatch_token;
	bool fail_endpoint;
	uint64_t endpoint_value;
	uint64_t written_value;
	GuestByteOrder observed_order;
	uint32_t pte1_address;
	uint32_t mutate_on_state_mask;
	uint32_t mutate_on_state_value;
	bool mutate_on_state;
	bool install_pte_on_state;
	bool mutate_arch_sr;
	uint8_t mutate_arch_sr_index;
	uint32_t mutate_arch_sr_mask;
	uint32_t mutate_arch_sr_value;
	bool mutate_arch_bat;
	uint8_t mutate_arch_bat_index;
	uint32_t mutate_arch_bat_mask;
	uint32_t mutate_arch_bat_value;
	DataPteCasStatus cas_script[8];
	uint32_t cas_observed[8];
	unsigned cas_script_count;
	unsigned cas_script_pos;
	uint32_t last_cas_expected;
	uint32_t last_cas_desired;
};

static void record(FakeBackend *f, char event)
{
	if (f->event_count + 1u < sizeof(f->events)) {
		f->events[f->event_count++] = event;
		f->events[f->event_count] = '\0';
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

static void install_pte(FakeBackend *f, const paged_mmu_arch_state_t &state,
	                    uint32_t ea, uint32_t rpn, uint32_t pp,
	                    uint32_t rc = 0)
{
	const uint32_t vsid = state.sr[ea >> 28] & 0x00ffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t api = (page_index >> 10) & 0x3fu;
	const uint32_t base = pteg_base(vsid, page_index, state.sdr1, false);
	f->pmem[base / 4] = 0x80000000u | (vsid << 7) | api;
	f->pmem[(base + 4u) / 4] = (rpn << 12) | (pp & 3u) | rc;
	f->pte1_address = base + 4u;
}

static bool fake_read_phys(void *opaque, uint32_t pa, uint32_t *out)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'P');
	if (!out || pa > kPmemBytes - 4u ||
	    (f->fail_phys_read && pa == f->fail_phys_address))
		return false;
	*out = f->pmem[pa / 4];
	return true;
}

static DataArchStateRevalidation fake_state_current(
	void *opaque, const paged_mmu_arch_state_t *expected)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'S');
	if (f->install_pte_on_state && expected)
		install_pte(f, *expected, kEa, kRpn, 2u);
	if (f->mutate_on_state) {
		uint32_t &pte1 = f->pmem[f->pte1_address / 4];
		pte1 = (pte1 & ~f->mutate_on_state_mask) |
		       (f->mutate_on_state_value & f->mutate_on_state_mask);
	}
	/* Deliberately adversarial test hook: a truthful live backend reports Changed
	 * instead. Mutating the caller-owned non-const fixture while returning Same
	 * proves the core's second walk independently rejects a changed fault cause. */
	if (expected && f->mutate_arch_sr) {
		paged_mmu_arch_state_t *state =
			const_cast<paged_mmu_arch_state_t *>(expected);
		uint32_t &sr = state->sr[f->mutate_arch_sr_index & 0xfu];
		sr = (sr & ~f->mutate_arch_sr_mask) |
		     (f->mutate_arch_sr_value & f->mutate_arch_sr_mask);
	}
	if (expected && f->mutate_arch_bat) {
		paged_mmu_arch_state_t *state =
			const_cast<paged_mmu_arch_state_t *>(expected);
		uint32_t &bat = state->bat[f->mutate_arch_bat_index & 0xfu];
		bat = (bat & ~f->mutate_arch_bat_mask) |
		      (f->mutate_arch_bat_value & f->mutate_arch_bat_mask);
	}
	return f->state_status;
}

static DataEndpointStatus fake_classify(void *opaque, uint32_t pa,
	                                    uint8_t width, bool,
	                                    DataEndpointToken *out)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'C');
	if (f->classify_status != DataEndpointStatus::Resolved)
		return f->classify_status;
	if (!out)
		return DataEndpointStatus::Failure;
	out->kind = f->endpoint_kind;
	out->pa = f->mismatch_token ? pa + 4u : pa;
	out->width = width;
	out->identity = 0x1122334455667788ull;
	out->generation = 7u;
	return DataEndpointStatus::Resolved;
}

static DataEndpointRevalidation fake_endpoint_current(
	void *opaque, const DataEndpointToken *)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'E');
	return f->endpoint_status;
}

static DataPteCasStatus fake_cas(void *opaque, uint32_t pa,
	                            uint32_t expected, uint32_t desired,
	                            uint32_t *out_observed)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'A');
	f->last_cas_expected = expected;
	f->last_cas_desired = desired;
	if (pa != f->pte1_address || !out_observed)
		return DataPteCasStatus::Failure;
	if (f->cas_script_pos < f->cas_script_count) {
		const unsigned pos = f->cas_script_pos++;
		const DataPteCasStatus scripted = f->cas_script[pos];
		if (scripted == DataPteCasStatus::Mismatch) {
			f->pmem[pa / 4] = f->cas_observed[pos];
			*out_observed = f->cas_observed[pos];
			return scripted;
		}
		if (scripted == DataPteCasStatus::Failure)
			return scripted;
	}
	const uint32_t current = f->pmem[pa / 4];
	if (current != expected) {
		*out_observed = current;
		return DataPteCasStatus::Mismatch;
	}
	f->pmem[pa / 4] = desired;
	*out_observed = expected;
	return DataPteCasStatus::Exchanged;
}

static bool fake_read_endpoint(void *opaque, const DataEndpointToken *,
	                           GuestByteOrder order, uint64_t *out)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'R');
	f->observed_order = order;
	if (f->fail_endpoint || !out)
		return false;
	*out = f->endpoint_value;
	return true;
}

static bool fake_write_endpoint(void *opaque, const DataEndpointToken *,
	                            GuestByteOrder order, uint64_t value)
{
	FakeBackend *f = (FakeBackend *)opaque;
	record(f, 'W');
	f->observed_order = order;
	f->written_value = value;
	return !f->fail_endpoint;
}

static GuestDataMmuBackend make_backend(FakeBackend *fake)
{
	GuestDataMmuBackend backend;
	backend.opaque = fake;
	backend.read_phys_be32 = fake_read_phys;
	backend.arch_state_still_current = fake_state_current;
	backend.classify_endpoint = fake_classify;
	backend.endpoint_still_current = fake_endpoint_current;
	backend.compare_exchange_pte1_be32 = fake_cas;
	backend.read_endpoint = fake_read_endpoint;
	backend.write_endpoint = fake_write_endpoint;
	return backend;
}

static void reset_fake(FakeBackend *fake)
{
	memset(fake, 0, sizeof(*fake));
	fake->state_status = DataArchStateRevalidation::Same;
	fake->classify_status = DataEndpointStatus::Resolved;
	fake->endpoint_status = DataEndpointRevalidation::Same;
	fake->endpoint_kind = DataEndpointKind::Ram;
	fake->endpoint_value = 0x1122334455667788ull;
	fake->observed_order = GuestByteOrder::Unknown;
}

static paged_mmu_arch_state_t pte_state(FakeBackend *fake, uint32_t rc = 0,
	                                   uint32_t pp = 2)
{
	paged_mmu_arch_state_t state;
	memset(&state, 0, sizeof(state));
	state.msr = 0x10u;
	state.sdr1 = kSdr1;
	state.sr[kEa >> 28] = kVsid;
	state.mapping_generation = 9u;
	install_pte(fake, state, kEa, kRpn, pp, rc);
	return state;
}

static DataAccessRequest request(uint32_t ea, AccessKind kind, uint8_t width,
	                             GuestByteOrder order = GuestByteOrder::BigEndian)
{
	DataAccessRequest req;
	req.source = GuestAddress::claim_effective(
		ea, kind == AccessKind::DataWrite
			? AccessIntent::DataWrite : AccessIntent::DataRead);
	req.kind = kind;
	req.width = width;
	req.byte_order = order;
	req.fault_pc = 0x50001234u;
	req.store_value = 0xaabbccddeeff0011ull;
	return req;
}

static void check_completed_untrusted(const DataTransactionResult &result)
{
	CHECK(result.status == DataTransactionStatus::Completed);
	CHECK(result.candidate_present);
	CHECK(validate_translation_evidence_candidate(result.candidate) ==
	      WitnessValidation::StructurallyComplete);
	CHECK(result.witness.state() == WitnessState::Unresolved);
	CHECK(!result.witness.authenticated());
	CHECK(result.witness.untrusted_candidate_present());
}

static void check_stopped(const FakeBackend &fake, char forbidden)
{
	CHECK(strchr(fake.events, forbidden) == 0);
}

int main()
{
	FakeBackend fake;
	GuestDataMmuBackend backend;
	DataTransactionResult result;

	printf("Battery 1: successful two-walk PTE transactions stay untrusted\n");
	reset_fake(&fake);
	paged_mmu_arch_state_t state = pte_state(&fake);
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPEAR") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] == ((kRpn << 12) | 2u | kR));
	CHECK(result.candidate.route == TranslationRoute::Pte);
	CHECK(result.candidate.pte.pte1 == ((kRpn << 12) | 2u));
	CHECK(result.candidate.pte.requested_rc_delta == kR);
	CHECK(result.load_value == 0x55667788u);
	CHECK(fake.last_cas_expected == ((kRpn << 12) | 2u));
	CHECK(fake.last_cas_desired == ((kRpn << 12) | 2u | kR));

	reset_fake(&fake);
	state = pte_state(&fake);
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 2, GuestByteOrder::LittleEndian),
		state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPEAW") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR | kC));
	CHECK(result.candidate.pte.requested_rc_delta == (kR | kC));
	CHECK(fake.written_value == 0x11u);
	CHECK(fake.observed_order == GuestByteOrder::LittleEndian);

	// Already-present R needs no CAS, but still performs both walks and endpoint
	// revalidation before the read.
	reset_fake(&fake);
	state = pte_state(&fake, kR);
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 1), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPER") == 0);
	CHECK(result.candidate.pte.requested_rc_delta == 0u);

	printf("Battery 2: real/BAT, endpoint kinds, widths, and byte orders\n");
	static const uint8_t widths[] = {1, 2, 4, 8};
	static const GuestByteOrder orders[] = {
		GuestByteOrder::BigEndian, GuestByteOrder::LittleEndian
	};
	for (unsigned k = 0; k < 2; ++k) {
		for (unsigned w = 0; w < sizeof(widths); ++w) {
			for (unsigned o = 0; o < sizeof(orders) / sizeof(orders[0]); ++o) {
				reset_fake(&fake);
				memset(&state, 0, sizeof(state)); // DR=0, realm-native identity
				backend = make_backend(&fake);
				const AccessKind kind = k ? AccessKind::DataWrite : AccessKind::DataRead;
				DataAccessRequest req = request(0x2000u, kind, widths[w], orders[o]);
				result = guest_data_mmu_execute_untrusted(req, state, backend);
				check_completed_untrusted(result);
				CHECK(strcmp(fake.events, k ? "CSEW" : "CSER") == 0);
				CHECK(result.candidate.route == TranslationRoute::RealModeIdentity);
				CHECK(result.candidate.common.storage == GuestStorage::Memory);
				CHECK(fake.observed_order == orders[o]);
				if (k) {
					const uint64_t mask = widths[w] == 8 ? UINT64_MAX :
						((1ull << (widths[w] * 8u)) - 1u);
					CHECK(fake.written_value == (req.store_value & mask));
				}
			}
		}
	}

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	state.msr = 0x10u;
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x2u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x80001000u, AccessKind::DataRead, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "CSER") == 0);
	CHECK(result.candidate.route == TranslationRoute::Bat);
	CHECK(result.candidate.bat.present && result.candidate.bat.pair == 0u);

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.endpoint_kind = DataEndpointKind::Mmio;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x3000u, AccessKind::DataRead, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(result.candidate.common.storage == GuestStorage::Mmio);

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.endpoint_kind = DataEndpointKind::Rom;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x4000u, AccessKind::DataRead, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(result.candidate.common.storage == GuestStorage::Memory);
	reset_fake(&fake);
	fake.endpoint_kind = DataEndpointKind::Rom;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x4000u, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::ReadOnly);
	CHECK(strcmp(fake.events, "C") == 0);
	check_stopped(fake, 'W');

	printf("Battery 3: request validation stops before every backend callback\n");
	DataAccessRequest invalids[9];
	for (unsigned i = 0; i < 9; ++i)
		invalids[i] = request(0x2000u, AccessKind::DataRead, 4);
	invalids[0].source = GuestAddress::claim_machine_physical(
		0x2000u, AccessIntent::DataRead);
	invalids[1].source = GuestAddress::claim_effective_machine_pointer(
		0x2000u, AccessIntent::DataRead);
	invalids[2].source = GuestAddress::claim_dr_private(
		0x2000u, AccessIntent::DataRead);
	invalids[3].kind = AccessKind::PpcInstructionFetch;
	invalids[4].kind = AccessKind::DataWrite; // intent mismatch
	invalids[5].width = 3;
	invalids[6].byte_order = GuestByteOrder::Unknown;
	invalids[7] = request(0xfffffffcu, AccessKind::DataRead, 8); // overflow
	invalids[8] = request(0x00000fffu, AccessKind::DataRead, 2); // cross-page
	const DataRejectCause invalid_causes[9] = {
		DataRejectCause::InvalidClaim, DataRejectCause::InvalidClaim,
		DataRejectCause::InvalidClaim, DataRejectCause::UnsupportedKind,
		DataRejectCause::UnsupportedKind, DataRejectCause::UnsupportedWidth,
		DataRejectCause::UnsupportedByteOrder, DataRejectCause::AddressOverflow,
		DataRejectCause::CrossPage
	};
	for (unsigned i = 0; i < 9; ++i) {
		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		backend = make_backend(&fake);
		result = guest_data_mmu_execute_untrusted(invalids[i], state, backend);
		CHECK(result.status == DataTransactionStatus::Rejected);
		CHECK(result.reject == invalid_causes[i]);
		CHECK(fake.event_count == 0u);
		CHECK(!result.witness.authenticated());
	}

	printf("Battery 4: architectural faults never classify or fall back\n");
	reset_fake(&fake);
	state = pte_state(&fake);
	memset(fake.pmem, 0, sizeof(fake.pmem));
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::TranslationMiss);
	CHECK(result.dar == kEa && !result.store_fault);
	CHECK(strcmp(fake.events,
	             "PPPPPPPP" "PPPPPPPP" "S" "PPPPPPPP" "PPPPPPPP") == 0);
	check_stopped(fake, 'C');
	check_stopped(fake, 'R');

	// A page installed between the two walks invalidates the earlier miss. It
	// must be rejected before endpoint classification, not delivered as DSI.
	reset_fake(&fake);
	state = pte_state(&fake);
	memset(fake.pmem, 0, sizeof(fake.pmem));
	fake.install_pte_on_state = true;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(strcmp(fake.events,
	             "PPPPPPPP" "PPPPPPPP" "S" "PP") == 0);
	check_stopped(fake, 'C');
	check_stopped(fake, 'R');

	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u; // supervisor key=1, PP0 denied
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(result.dar == kEa && result.store_fault);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.last_cas_expected == ((kRpn << 12) | 0u));
	CHECK(fake.last_cas_desired == ((kRpn << 12) | kR));
	CHECK(fake.pmem[fake.pte1_address / 4] == ((kRpn << 12) | kR));
	CHECK((fake.pmem[fake.pte1_address / 4] & kC) == 0u);
	check_stopped(fake, 'C');
	check_stopped(fake, 'W');

	// The same rule applies to a denied load: report a load-side fault only
	// after the R-only update, with no guest-data read.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(result.dar == kEa && !result.store_fault);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.last_cas_desired == ((kRpn << 12) | kR));
	CHECK(fake.pmem[fake.pte1_address / 4] == ((kRpn << 12) | kR));
	check_stopped(fake, 'R');

	// MPC7400UM Table 5-8: an already-referenced matched PTE still faults,
	// without a CAS and without setting C for the denied store.
	reset_fake(&fake);
	state = pte_state(&fake, kR, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(strcmp(fake.events, "PPSPP") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] == ((kRpn << 12) | kR));
	CHECK((fake.pmem[fake.pte1_address / 4] & kC) == 0u);
	check_stopped(fake, 'A');
	check_stopped(fake, 'W');

	// An R/C-only race is mergeable, but the denied transaction's desired
	// value requests R only. An independently observed C must be preserved.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Mismatch;
	fake.cas_observed[0] = (kRpn << 12) | kR | kC;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	CHECK(fake.last_cas_desired == ((kRpn << 12) | kR));
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | kR | kC));
	check_stopped(fake, 'W');

	// A non-R/C remap at CAS is a protocol rejection, never a forged DSI.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Mismatch;
	fake.cas_observed[0] = ((kRpn + 1u) << 12);
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	check_stopped(fake, 'W');

	// Repeated R/C-only interference remains bounded. No fifth CAS and no DSI
	// are invented when the required R update cannot be committed.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 4;
	for (unsigned i = 0; i < 4; ++i) {
		fake.cas_script[i] = DataPteCasStatus::Mismatch;
		fake.cas_observed[i] = (kRpn << 12) | ((i & 1u) ? 0u : kC);
	}
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::RcRetryLimit);
	CHECK(strcmp(fake.events, "PPSPPAAAA") == 0);
	check_stopped(fake, 'W');

	// Backend CAS failure also cannot be reported as the guest's protection DSI.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Failure;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPSPPA") == 0);
	check_stopped(fake, 'W');

	// A changed protected mapping between walks is likewise not the original
	// architectural fault and must stop before CAS or endpoint access.
	reset_fake(&fake);
	state = pte_state(&fake, 0, 0);
	state.sr[kEa >> 28] |= 0x40000000u;
	fake.mutate_on_state = true;
	fake.mutate_on_state_mask = 0xfffff000u;
	fake.mutate_on_state_value = (kRpn + 1u) << 12;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPSPP") == 0);
	check_stopped(fake, 'A');
	check_stopped(fake, 'W');

	// BAT protection owns no PTE: it reports the fault without reading or
	// updating the HTAB and without consulting an endpoint.
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	state.msr = 0x10u;
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x0u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x80001000u, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(result.dar == 0x80001000u && result.store_fault);
	CHECK(strcmp(fake.events, "S") == 0);
	CHECK(fake.last_cas_desired == 0u);

	// A formerly denying BAT that now permits the store is not a protection DSI.
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	state.msr = 0x10u;
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x0u;
	fake.mutate_arch_bat = true;
	fake.mutate_arch_bat_index = 9u;
	fake.mutate_arch_bat_mask = 0x3u;
	fake.mutate_arch_bat_value = 0x2u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x80001000u, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "S") == 0);
	CHECK(fake.last_cas_desired == 0u);

	// A still-denying BAT with a different physical owner is also a route change.
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	state.msr = 0x10u;
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x0u;
	fake.mutate_arch_bat = true;
	fake.mutate_arch_bat_index = 9u;
	fake.mutate_arch_bat_mask = 0xfffe0000u;
	fake.mutate_arch_bat_value = 0x30000000u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x80001000u, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "S") == 0);
	CHECK(fake.last_cas_desired == 0u);

	reset_fake(&fake);
	state = pte_state(&fake);
	state.sr[kEa >> 28] |= 0x80000000u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::DirectStore);
	CHECK(strcmp(fake.events, "S") == 0);

	// Clearing T between walks and exposing the existing normal PTE must reject
	// the stale direct-store cause. The second walk is independently observable.
	reset_fake(&fake);
	state = pte_state(&fake);
	state.sr[kEa >> 28] |= 0x80000000u;
	fake.mutate_arch_sr = true;
	fake.mutate_arch_sr_index = static_cast<uint8_t>(kEa >> 28);
	fake.mutate_arch_sr_mask = 0x80000000u;
	fake.mutate_arch_sr_value = 0u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.fault == DataFaultCause::None);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "SPP") == 0);
	check_stopped(fake, 'C');
	check_stopped(fake, 'R');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.fail_phys_read = true;
	fake.fail_phys_address = pteg_base(kVsid, (kEa >> 12) & 0xffffu,
	                                     kSdr1, false);
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "P") == 0);
	check_stopped(fake, 'C');

	printf("Battery 5: classification/snapshot/route stop points\n");
	static const DataEndpointStatus endpoint_failures[] = {
		DataEndpointStatus::Unsupported, DataEndpointStatus::Span,
		DataEndpointStatus::ReadOnly, DataEndpointStatus::Failure
	};
	static const DataRejectCause endpoint_rejects[] = {
		DataRejectCause::BackingUnsupported, DataRejectCause::EndpointSpan,
		DataRejectCause::ReadOnly, DataRejectCause::BackendFailure
	};
	for (unsigned i = 0; i < 4; ++i) {
		reset_fake(&fake);
		memset(&state, 0, sizeof(state));
		fake.classify_status = endpoint_failures[i];
		backend = make_backend(&fake);
		result = guest_data_mmu_execute_untrusted(
			request(0x2000u, AccessKind::DataRead, 4), state, backend);
		CHECK(result.status == DataTransactionStatus::Rejected);
		CHECK(result.reject == endpoint_rejects[i]);
		CHECK(strcmp(fake.events, "C") == 0);
		check_stopped(fake, 'S');
	}

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.mismatch_token = true;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x2000u, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::EvidenceInvalid);
	CHECK(strcmp(fake.events, "C") == 0);
	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	fake.endpoint_kind = DataEndpointKind::Invalid;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(0x2000u, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::EvidenceInvalid);
	CHECK(strcmp(fake.events, "C") == 0);

	reset_fake(&fake);
	memset(&state, 0, sizeof(state));
	backend = make_backend(&fake);
	backend.classify_endpoint = 0;
	result = guest_data_mmu_execute_untrusted(
		request(0x2000u, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(fake.event_count == 0u);

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.state_status = DataArchStateRevalidation::Changed;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::SnapshotChanged);
	CHECK(strcmp(fake.events, "PPCS") == 0);
	check_stopped(fake, 'E');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.state_status = DataArchStateRevalidation::Failure;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCS") == 0);
	check_stopped(fake, 'E');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.mutate_on_state = true;
	fake.mutate_on_state_mask = 0xfffff000u;
	fake.mutate_on_state_value = (kRpn + 1u) << 12;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPCSPP") == 0);
	check_stopped(fake, 'E');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.endpoint_status = DataEndpointRevalidation::Changed;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(strcmp(fake.events, "PPCSPPE") == 0);
	check_stopped(fake, 'A');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.endpoint_status = DataEndpointRevalidation::Failure;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPE") == 0);
	check_stopped(fake, 'A');

	printf("Battery 6: R/C-only races and mutation failures\n");
	// R arrived between walks: accept the identical mapping, skip CAS, read once.
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.mutate_on_state = true;
	fake.mutate_on_state_mask = kR;
	fake.mutate_on_state_value = kR;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPER") == 0);
	CHECK(result.candidate.pte.pte1 & kR);
	CHECK(result.candidate.pte.requested_rc_delta == 0u);

	// CAS observes an R-only race during a store, then retries exactly the
	// missing C bit and performs one data write.
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Mismatch;
	fake.cas_observed[0] = (kRpn << 12) | 2u | kR;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	check_completed_untrusted(result);
	CHECK(strcmp(fake.events, "PPCSPPEAAW") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR | kC));
	CHECK(result.candidate.pte.pte1 == ((kRpn << 12) | 2u | kR));
	CHECK(result.candidate.pte.requested_rc_delta == kC);

	// A non-R/C change at CAS is never merged and no endpoint access follows.
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Mismatch;
	fake.cas_observed[0] = ((kRpn + 1u) << 12) | 2u;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::PteChanged);
	CHECK(strcmp(fake.events, "PPCSPPEA") == 0);
	check_stopped(fake, 'W');

	// Four R/C-only mismatches exhaust the bounded retry without a fifth CAS.
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 4;
	for (unsigned i = 0; i < 4; ++i) {
		fake.cas_script[i] = DataPteCasStatus::Mismatch;
		fake.cas_observed[i] = (kRpn << 12) | 2u | ((i & 1u) ? 0u : kR);
	}
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::RcRetryLimit);
	CHECK(strcmp(fake.events, "PPCSPPEAAAA") == 0);
	check_stopped(fake, 'W');

	reset_fake(&fake);
	state = pte_state(&fake);
	fake.cas_script_count = 1;
	fake.cas_script[0] = DataPteCasStatus::Failure;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataRead, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(strcmp(fake.events, "PPCSPPEA") == 0);
	check_stopped(fake, 'R');

	// Endpoint failure occurs in the commit phase after R/C and is fatal: no
	// witness claims the partial transaction and no rollback is invented.
	reset_fake(&fake);
	state = pte_state(&fake);
	fake.fail_endpoint = true;
	backend = make_backend(&fake);
	result = guest_data_mmu_execute_untrusted(
		request(kEa, AccessKind::DataWrite, 4), state, backend);
	CHECK(result.status == DataTransactionStatus::Fatal);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(!result.candidate_present && !result.witness.authenticated());
	CHECK(strcmp(fake.events, "PPCSPPEAW") == 0);
	CHECK(fake.pmem[fake.pte1_address / 4] ==
	      ((kRpn << 12) | 2u | kR | kC));

	printf("\ntest_guest_data_mmu: ALL %d CHECKS PASSED\n", n_pass);
	return 0;
}
