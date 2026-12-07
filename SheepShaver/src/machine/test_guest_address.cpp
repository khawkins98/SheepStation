/*
 * Pure contract tests for the typed NanoKernel/DR guest-address boundary.
 * No production CPU, MMU, VM, JIT, or host-memory implementation is linked.
 */
#include "guest_address.hpp"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

using namespace newsheep::nkdr;

static unsigned checks = 0;
#define CHECK(condition) do { assert(condition); ++checks; } while (0)

static_assert(!std::is_constructible<GuestAddress, uint32_t>::value,
	"raw integers must not construct guest-address claims");
static_assert(!std::is_constructible<GuestAddress, uint32_t, GuestRealm,
	GuestEncoding, AccessIntent>::value,
	"generic realm/encoding construction must remain private");
static_assert(!std::is_constructible<GuestAddress, uintptr_t>::value,
	"host-sized integers must not construct guest-address claims");
static_assert(!std::is_constructible<GuestAddress, void *>::value,
	"host pointers must not construct guest-address claims");
static_assert(!std::is_constructible<GuestAddress, uint8_t *>::value,
	"byte pointers must not construct guest-address claims");
static_assert(!std::is_convertible<uint32_t, GuestAddress>::value,
	"raw integers must not implicitly convert to guest-address claims");
static_assert(!std::is_convertible<GuestAddress, uint32_t>::value,
	"guest-address claims must not implicitly become raw addresses");
static_assert(!std::is_convertible<GuestAddress, uintptr_t>::value,
	"guest-address claims must not implicitly become host addresses");
static_assert(!std::is_convertible<GuestAddress, void *>::value,
	"guest-address claims must not implicitly become host pointers");
static_assert(!std::is_constructible<TranslationWitness,
	TranslationEvidenceCandidate>::value,
	"untrusted evidence must not construct an authenticated witness");
static_assert(!std::is_convertible<TranslationWitness, bool>::value,
	"witnesses must not be usable as an authority boolean");
static_assert(!std::is_convertible<TranslationWitness, uint32_t>::value,
	"witnesses must not expose a naked physical address");
static_assert(!std::is_convertible<TranslationWitness, void *>::value,
	"witnesses must not expose a host pointer");
static_assert(static_cast<unsigned>(WitnessValidation::StructurallyComplete) != 0,
	"zero-initialized validation state must never mean structural success");
static_assert(std::is_standard_layout<GuestAddress>::value,
	"claim type must remain layout-simple");
static_assert(std::is_trivially_copyable<GuestAddress>::value,
	"claim type must remain inert data");

static TranslationEvidenceCandidate native_candidate(AccessIntent intent,
	AccessKind kind, TranslationRoute route)
{
	TranslationEvidenceCandidate c;
	c.common.source = GuestAddress::claim_effective(0x00123100u, intent);
	c.common.logical_ea = 0x00123100u;
	c.common.resolved_pa = route == TranslationRoute::RealModeIdentity
		? 0x00123100u : 0x00456100u;
	c.common.kind = kind;
	c.common.width = 4;
	c.common.byte_order = GuestByteOrder::BigEndian;
	c.common.storage = GuestStorage::Memory;
	c.common.permission_claim = TranslationPermission::Allowed;
	c.common.page_crossing = false;
	c.common.snapshot_present = true;
	c.common.msr = kind == AccessKind::PpcInstructionFetch ? 0x20u : 0x10u;
	c.common.relevant_sr = 0x20000000u;
	c.common.sdr1 = 0x1fe0001fu;
	c.common.mapping_generation = 17;
	c.route = route;
	if (route == TranslationRoute::RealModeIdentity)
		c.common.msr = 0;
	if (route == TranslationRoute::Bat) {
		c.bat.present = true;
		c.bat.instruction_bank = kind == AccessKind::PpcInstructionFetch;
		c.bat.pair = 2;
		c.bat.upper = 0x00120003u;
		c.bat.lower = 0x00440002u;
	}
	if (route == TranslationRoute::Pte) {
		c.pte.present = true;
		c.pte.pte0_address = 0x1fe02040u;
		c.pte.pte1_address = 0x1fe02044u;
		c.pte.pte0 = 0x80000000u;
		c.pte.pte1 = 0x00456112u; // R=1, C=0, PP=2
		c.pte.requested_rc_delta = kind == AccessKind::DataWrite ? 0x80u : 0;
	}
	return c;
}

static TranslationEvidenceCandidate machine_pointer_candidate()
{
	TranslationEvidenceCandidate c =
		native_candidate(AccessIntent::Dr68kFetch, AccessKind::DataRead,
		                 TranslationRoute::Pte);
	c.common.source = GuestAddress::claim_effective_machine_pointer(
		0x100c3f08u, AccessIntent::Dr68kFetch);
	c.common.logical_ea = 0x000bff08u;
	c.common.resolved_pa = 0x100c3f08u;
	c.inverse.present = true;
	c.inverse.current = true;
	c.inverse.scan_complete = true;
	c.inverse.evidence_complete = true;
	c.inverse.owner_matches = 1;
	c.inverse.page_array_address = 0x1f000000u;
	c.inverse.page_array_count = 0x0003ff00u;
	c.inverse.descriptor_address = 0x1f0002fcu;
	c.inverse.descriptor_value = 0x005f8821u;
	c.inverse.descriptor_in_htab = true;
	c.pte.pte0_address = 0x1fe02fc0u;
	c.pte.pte1_address = 0x1fe02fc4u;
	c.inverse.descriptor_pte0_address = c.pte.pte0_address;
	c.inverse.logical_page = 0x000bfu;
	c.inverse.mapping_generation = c.common.mapping_generation;
	c.inverse.first_pa = 0x100c3f08u;
	c.inverse.last_pa = 0x100c3f0bu;
	c.pte.pte1 = 0x100c3112u;
	return c;
}

static void test_address_claims()
{
	const GuestAddress physical = GuestAddress::claim_machine_physical(
		0x10004000u, AccessIntent::DataRead);
	const GuestAddress effective = GuestAddress::claim_effective(
		0x00004000u, AccessIntent::PpcFetch);
	const GuestAddress private_address = GuestAddress::claim_dr_private(
		0x50004000u, AccessIntent::Dr68kFetch);
	const GuestAddress machine_pointer = GuestAddress::claim_effective_machine_pointer(
		0x100c3f08u, AccessIntent::Dr68kFetch);

	CHECK(physical.well_formed_claim());
	CHECK(effective.well_formed_claim());
	CHECK(private_address.well_formed_claim());
	CHECK(machine_pointer.well_formed_claim());
	CHECK(physical.realm() == GuestRealm::MachinePhysical);
	CHECK(effective.realm() == GuestRealm::Effective);
	CHECK(private_address.realm() == GuestRealm::DrPrivate);
	CHECK(machine_pointer.realm() == GuestRealm::Effective);
	CHECK(machine_pointer.encoding() == GuestEncoding::MachinePointer);
	CHECK(machine_pointer.bits() == 0x100c3f08u);
	CHECK(machine_pointer.intent() == AccessIntent::Dr68kFetch);
	CHECK(physical != effective);

	const GuestRealm realms[] = {
		GuestRealm::Unknown, GuestRealm::MachinePhysical,
		GuestRealm::Effective, GuestRealm::DrPrivate
	};
	const GuestEncoding encodings[] = {
		GuestEncoding::RealmNative, GuestEncoding::MachinePointer
	};
	for (unsigned r = 0; r < 4; ++r) {
		for (unsigned e = 0; e < 2; ++e) {
			const bool expected =
				(e == 0 && r >= 1) || (e == 1 && r == 2);
			CHECK(GuestAddress::combination_valid(realms[r], encodings[e]) == expected);
		}
	}

	CHECK(!GuestAddress().well_formed_claim());
	const GuestAddress unknown = GuestAddress::unknown(
		0x12345678u, AccessIntent::DataRead);
	CHECK(!unknown.well_formed_claim());
	CHECK(unknown.bits() == 0x12345678u);
	CHECK(!GuestAddress::claim_effective(
	       0x1000u, AccessIntent::Unknown).well_formed_claim());
	CHECK(!GuestAddress::claim_effective(
	       0x1000u, static_cast<AccessIntent>(0xff)).well_formed_claim());
}

static void test_intent_kind_contract()
{
	CHECK(access_kind_matches(AccessIntent::PpcFetch,
	                          AccessKind::PpcInstructionFetch));
	CHECK(!access_kind_matches(AccessIntent::PpcFetch, AccessKind::DataRead));
	CHECK(access_kind_matches(AccessIntent::Dr68kFetch, AccessKind::DataRead));
	CHECK(!access_kind_matches(AccessIntent::Dr68kFetch,
	                           AccessKind::PpcInstructionFetch));
	CHECK(access_kind_matches(AccessIntent::DataRead, AccessKind::DataRead));
	CHECK(access_kind_matches(AccessIntent::VectorRead, AccessKind::DataRead));
	CHECK(access_kind_matches(AccessIntent::DataWrite, AccessKind::DataWrite));
	CHECK(access_kind_matches(AccessIntent::ReturnPush, AccessKind::DataWrite));
	CHECK(access_kind_matches(AccessIntent::ExceptionFrame, AccessKind::DataWrite));
	CHECK(access_kind_matches(AccessIntent::ContextSave, AccessKind::DataWrite));
	CHECK(access_kind_matches(AccessIntent::HostService, AccessKind::DataRead));
	CHECK(access_kind_matches(AccessIntent::HostService, AccessKind::DataWrite));
	CHECK(!access_kind_matches(AccessIntent::HostService,
	                           AccessKind::PpcInstructionFetch));
	CHECK(!access_kind_matches(AccessIntent::Unknown, AccessKind::DataRead));

	struct IntentRow { AccessIntent intent; unsigned kind_mask; };
	const IntentRow rows[] = {
		{ AccessIntent::Unknown, 0 },
		{ AccessIntent::PpcFetch, 1u << 1 },
		{ AccessIntent::Dr68kFetch, 1u << 2 },
		{ AccessIntent::DataRead, 1u << 2 },
		{ AccessIntent::DataWrite, 1u << 3 },
		{ AccessIntent::ReturnPush, 1u << 3 },
		{ AccessIntent::ExceptionFrame, 1u << 3 },
		{ AccessIntent::VectorRead, 1u << 2 },
		{ AccessIntent::ContextSave, 1u << 3 },
		{ AccessIntent::HostService, (1u << 2) | (1u << 3) }
	};
	const AccessKind kinds[] = {
		AccessKind::Unknown, AccessKind::PpcInstructionFetch,
		AccessKind::DataRead, AccessKind::DataWrite
	};
	for (unsigned r = 0; r < sizeof(rows) / sizeof(rows[0]); ++r) {
		for (unsigned k = 0; k < sizeof(kinds) / sizeof(kinds[0]); ++k) {
			const bool expected = (rows[r].kind_mask & (1u << k)) != 0;
			CHECK(access_kind_matches(rows[r].intent, kinds[k]) == expected);
		}
	}
}

static void test_positive_candidates()
{
	CHECK(validate_translation_evidence_candidate(native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead,
		TranslationRoute::RealModeIdentity)) == WitnessValidation::StructurallyComplete);
	CHECK(validate_translation_evidence_candidate(native_candidate(
		AccessIntent::PpcFetch, AccessKind::PpcInstructionFetch,
		TranslationRoute::Bat)) == WitnessValidation::StructurallyComplete);
	CHECK(validate_translation_evidence_candidate(native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead,
		TranslationRoute::Bat)) == WitnessValidation::StructurallyComplete);
	CHECK(validate_translation_evidence_candidate(native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead,
		TranslationRoute::Pte)) == WitnessValidation::StructurallyComplete);
	CHECK(validate_translation_evidence_candidate(native_candidate(
		AccessIntent::DataWrite, AccessKind::DataWrite,
		TranslationRoute::Pte)) == WitnessValidation::StructurallyComplete);
	CHECK(validate_translation_evidence_candidate(machine_pointer_candidate()) ==
	      WitnessValidation::StructurallyComplete);
	TranslationEvidenceCandidate host_read = native_candidate(
		AccessIntent::HostService, AccessKind::DataRead, TranslationRoute::Pte);
	CHECK(validate_translation_evidence_candidate(host_read) ==
	      WitnessValidation::StructurallyComplete);
	TranslationEvidenceCandidate host_write = native_candidate(
		AccessIntent::HostService, AccessKind::DataWrite, TranslationRoute::Pte);
	CHECK(validate_translation_evidence_candidate(host_write) ==
	      WitnessValidation::StructurallyComplete);
	TranslationEvidenceCandidate mmio = native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead, TranslationRoute::Pte);
	mmio.common.storage = GuestStorage::Mmio;
	CHECK(validate_translation_evidence_candidate(mmio) ==
	      WitnessValidation::StructurallyComplete);
}

static void test_common_failures()
{
	TranslationEvidenceCandidate c = native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead, TranslationRoute::Pte);
	c.common.source = GuestAddress::claim_machine_physical(
		0x00123100u, AccessIntent::DataRead);
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::InvalidSource);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.kind = AccessKind::DataWrite;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::IntentKindMismatch);

	const uint8_t widths[] = { 1, 2, 4, 8, 16 };
	for (unsigned i = 0; i < sizeof(widths); ++i) {
		c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
		                     TranslationRoute::Pte);
		c.common.width = widths[i];
		CHECK(validate_translation_evidence_candidate(c) ==
		      WitnessValidation::StructurallyComplete);
	}
	c.common.width = 3;
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::InvalidWidth);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.logical_ea = 0xfffffffcu;
	c.common.source = GuestAddress::claim_effective(
		0xfffffffcu, AccessIntent::DataRead);
	c.common.width = 8;
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::AddressOverflow);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.resolved_pa = 0xfffffffcu;
	c.common.width = 8;
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::AddressOverflow);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.logical_ea = 0x00123fffu;
	c.common.source = GuestAddress::claim_effective(
		0x00123fffu, AccessIntent::DataRead);
	c.common.resolved_pa = 0x00456fffu;
	c.common.width = 2;
	c.common.page_crossing = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::PageCrossingMismatch);
	c.common.page_crossing = true;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::CrossPageUnsupported);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.resolved_pa++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::AddressOffsetMismatch);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.snapshot_present = false;
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::MissingSnapshot);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.byte_order = GuestByteOrder::Unknown;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnresolvedByteOrder);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.byte_order = static_cast<GuestByteOrder>(0xff);
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnresolvedByteOrder);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.storage = GuestStorage::Unknown;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnresolvedStorage);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.storage = static_cast<GuestStorage>(0xff);
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnresolvedStorage);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.permission_claim = TranslationPermission::Denied;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::PermissionNotAllowed);
	c.common.permission_claim = TranslationPermission::Unresolved;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::PermissionNotAllowed);
}

static void test_route_failures()
{
	TranslationEvidenceCandidate c = native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead, TranslationRoute::Pte);
	c.route = TranslationRoute::Unresolved;
	CHECK(validate_translation_evidence_candidate(c) == WitnessValidation::UnresolvedRoute);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::RealModeIdentity);
	c.common.msr = 0x10u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::TranslationModeMismatch);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::RealModeIdentity);
	c.common.resolved_pa++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::TranslationModeMismatch);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::RealModeIdentity);
	c.pte.present = true;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedRouteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::RealModeIdentity);
	c.bat.upper = 1; // stale payload is not absent evidence
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedRouteEvidence);

	c = native_candidate(AccessIntent::PpcFetch, AccessKind::PpcInstructionFetch,
	                     TranslationRoute::Bat);
	c.bat.instruction_bank = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidBatEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Bat);
	c.bat.pair = 4;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidBatEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Bat);
	c.pte.present = true;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedRouteEvidence);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.present = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidPteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.pte0_address += 4;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidPteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.pte0 &= ~0x80000000u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidPteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.common.relevant_sr |= 0x80000000u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidPteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.pte1 += 0x1000u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidPteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.bat.present = true;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedRouteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.bat.lower = 1; // present=false cannot hide stale route evidence
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedRouteEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.requested_rc_delta = 0x40u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidRcDelta);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.requested_rc_delta = 0x100u; // R is already set in PTE1.
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidRcDelta);
	c = native_candidate(AccessIntent::DataWrite, AccessKind::DataWrite,
	                     TranslationRoute::Pte);
	c.pte.requested_rc_delta = 0;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InvalidRcDelta);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.pte.pte1 &= ~0x100u;
	c.pte.requested_rc_delta = 0x100u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::StructurallyComplete);
	c = native_candidate(AccessIntent::DataWrite, AccessKind::DataWrite,
	                     TranslationRoute::Pte);
	c.pte.pte1 &= ~0x100u;
	c.pte.requested_rc_delta = 0x180u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::StructurallyComplete);
	c = native_candidate(AccessIntent::DataWrite, AccessKind::DataWrite,
	                     TranslationRoute::Pte);
	c.pte.pte1 |= 0x80u;
	c.pte.requested_rc_delta = 0;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::StructurallyComplete);
}

static void test_inverse_failures()
{
	TranslationEvidenceCandidate c = machine_pointer_candidate();
	c.inverse.present = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::MissingInverseEvidence);
	c = machine_pointer_candidate();
	c.inverse.current = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseNotCurrent);
	c = machine_pointer_candidate();
	c.inverse.scan_complete = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.evidence_complete = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.owner_matches = 2;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseNotUnique);
	c = machine_pointer_candidate();
	c.inverse.owner_matches = 0;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseNotUnique);
	c = machine_pointer_candidate();
	c.inverse.mapping_generation++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseGenerationMismatch);
	c = machine_pointer_candidate();
	c.inverse.logical_page++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseLogicalPageMismatch);
	c = machine_pointer_candidate();
	c.inverse.page_array_count = 0;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.descriptor_address += 4;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.descriptor_in_htab = false;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.descriptor_pte0_address += 8;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.descriptor_value += 0x1000u;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.page_array_address = 0xfffffffcu;
	c.inverse.page_array_count = 2;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseOwnerIdentityMismatch);
	c = machine_pointer_candidate();
	c.inverse.first_pa++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseClosureMismatch);
	c = machine_pointer_candidate();
	c.inverse.last_pa++;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::InverseClosureMismatch);

	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.inverse.present = true;
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedInverseEvidence);
	c = native_candidate(AccessIntent::DataRead, AccessKind::DataRead,
	                     TranslationRoute::Pte);
	c.inverse.descriptor_value = 1; // present=false cannot hide stale evidence
	CHECK(validate_translation_evidence_candidate(c) ==
	      WitnessValidation::UnexpectedInverseEvidence);
}

static void test_witness_seal()
{
	const GuestAddress source = GuestAddress::claim_effective(
		0x00123100u, AccessIntent::DataRead);
	const TranslationWitness invalid;
	CHECK(invalid.state() == WitnessState::Invalid);
	CHECK(!invalid.authenticated());
	CHECK(!invalid.untrusted_candidate_present());

	const TranslationEvidenceCandidate candidate = native_candidate(
		AccessIntent::DataRead, AccessKind::DataRead, TranslationRoute::Pte);
	const WitnessValidation validation =
		validate_translation_evidence_candidate(candidate);
	CHECK(validation == WitnessValidation::StructurallyComplete);
	const TranslationWitness unresolved =
		TranslationWitness::unresolved(candidate);
	CHECK(unresolved.state() == WitnessState::Unresolved);
	CHECK(unresolved.source() == source);
	CHECK(unresolved.untrusted_candidate_present());
	CHECK(unresolved.untrusted_candidate().common.resolved_pa == 0x00456100u);
	CHECK(unresolved.structural_validation() == WitnessValidation::StructurallyComplete);
	CHECK(!unresolved.authenticated());

	TranslationEvidenceCandidate denied = candidate;
	denied.common.permission_claim = TranslationPermission::Denied;
	const TranslationWitness rejected = TranslationWitness::unresolved(denied);
	CHECK(rejected.state() == WitnessState::Unresolved);
	CHECK(!rejected.authenticated());
	CHECK(rejected.untrusted_candidate_present());
	CHECK(rejected.structural_validation() ==
	      WitnessValidation::PermissionNotAllowed);

	const TranslationWitness no_evidence = TranslationWitness::unresolved(source);
	CHECK(no_evidence.state() == WitnessState::Unresolved);
	CHECK(!no_evidence.untrusted_candidate_present());
	CHECK(no_evidence.structural_validation() == WitnessValidation::NoEvidence);
	CHECK(TranslationWitness::unresolved(GuestAddress()).state() ==
	      WitnessState::Invalid);
}

int main()
{
	test_address_claims();
	test_intent_kind_contract();
	test_positive_candidates();
	test_common_failures();
	test_route_failures();
	test_inverse_failures();
	test_witness_seal();
	printf("guest-address contract: PASS (%u checks)\n", checks);
	return 0;
}
