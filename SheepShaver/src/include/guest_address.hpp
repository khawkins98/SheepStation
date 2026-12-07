/*
 * guest_address.hpp - Typed NanoKernel/DR guest-address claims.
 *
 * These types record what a caller claims an address means; they do not grant
 * permission to read, write, translate, or bypass the guest MMU.  In
 * particular, a semantic seam, numeric range, PTE hit, or walk miss cannot turn
 * a claim into authority.  Only the request-only live MMU facades declared
 * below may construct an authenticated TranslationWitness.
 *
 * This header remains standalone and is not included by the CPU, JIT, VM, or
 * legacy MMU. Keeping the contract data-only prevents the authority layer from
 * quietly changing routing or offset-sensitive CPU layouts.
 */
#ifndef GUEST_ADDRESS_HPP
#define GUEST_ADDRESS_HPP

#include <stdint.h>

namespace newsheep {
namespace nkdr {

struct DataAccessRequest;
struct DataTransactionResult;
DataTransactionResult guest_data_mmu_execute_live(
	const DataAccessRequest &request);
struct InstructionFetchRequest;
struct InstructionTransactionResult;
InstructionTransactionResult guest_instruction_mmu_execute_live(
	const InstructionFetchRequest &request);

enum class GuestRealm : uint8_t {
	Unknown = 0,
	MachinePhysical,
	Effective,
	DrPrivate
};

enum class GuestEncoding : uint8_t {
	RealmNative = 0,
	MachinePointer
};

enum class AccessIntent : uint8_t {
	Unknown = 0,
	PpcFetch,
	Dr68kFetch,
	DataRead,
	DataWrite,
	ReturnPush,
	ExceptionFrame,
	VectorRead,
	ContextSave,
	HostService
};

/*
 * AccessIntent describes why the boundary is being crossed.  AccessKind says
 * which PPC translation/protection rules apply.  They are separate because a
 * DR 68k instruction fetch is architecturally a PPC D-side data read.
 */
enum class AccessKind : uint8_t {
	Unknown = 0,
	PpcInstructionFetch,
	DataRead,
	DataWrite
};

enum class GuestByteOrder : uint8_t {
	Unknown = 0,
	BigEndian,
	LittleEndian
};

/* Memory includes guest RAM or ROM; MMIO is a translated result, never a realm. */
enum class GuestStorage : uint8_t {
	Unknown = 0,
	Memory,
	Mmio
};

enum class TranslationRoute : uint8_t {
	Unresolved = 0,
	RealModeIdentity,
	Bat,
	Pte
};

enum class TranslationPermission : uint8_t {
	Unresolved = 0,
	Allowed,
	Denied
};

enum class WitnessState : uint8_t {
	Invalid = 0,
	Unresolved,
	Resolved
};

inline bool access_intent_valid(AccessIntent intent)
{
	switch (intent) {
	case AccessIntent::PpcFetch:
	case AccessIntent::Dr68kFetch:
	case AccessIntent::DataRead:
	case AccessIntent::DataWrite:
	case AccessIntent::ReturnPush:
	case AccessIntent::ExceptionFrame:
	case AccessIntent::VectorRead:
	case AccessIntent::ContextSave:
	case AccessIntent::HostService:
		return true;
	case AccessIntent::Unknown:
		return false;
	}
	return false;
}

class GuestAddress {
public:
	GuestAddress()
		: bits_(0), realm_(GuestRealm::Unknown),
		  encoding_(GuestEncoding::RealmNative), intent_(AccessIntent::Unknown)
	{
	}

	static GuestAddress claim_machine_physical(uint32_t bits, AccessIntent intent)
	{
		return make_claim(bits, GuestRealm::MachinePhysical,
		                  GuestEncoding::RealmNative, intent);
	}

	static GuestAddress claim_effective(uint32_t bits, AccessIntent intent)
	{
		return make_claim(bits, GuestRealm::Effective,
		                  GuestEncoding::RealmNative, intent);
	}

	static GuestAddress claim_dr_private(uint32_t bits, AccessIntent intent)
	{
		return make_claim(bits, GuestRealm::DrPrivate,
		                  GuestEncoding::RealmNative, intent);
	}

	static GuestAddress claim_effective_machine_pointer(uint32_t bits,
	                                                    AccessIntent intent)
	{
		return make_claim(bits, GuestRealm::Effective,
		                  GuestEncoding::MachinePointer, intent);
	}

	static GuestAddress unknown(uint32_t bits, AccessIntent intent)
	{
		return GuestAddress(bits, GuestRealm::Unknown,
		                    GuestEncoding::RealmNative, intent);
	}

	static bool combination_valid(GuestRealm realm, GuestEncoding encoding)
	{
		return (encoding == GuestEncoding::RealmNative &&
		        (realm == GuestRealm::MachinePhysical ||
		         realm == GuestRealm::Effective || realm == GuestRealm::DrPrivate)) ||
		       (encoding == GuestEncoding::MachinePointer &&
		        realm == GuestRealm::Effective);
	}

	bool well_formed_claim() const
	{
		return access_intent_valid(intent_) &&
		       combination_valid(realm_, encoding_);
	}

	uint32_t bits() const { return bits_; }
	GuestRealm realm() const { return realm_; }
	GuestEncoding encoding() const { return encoding_; }
	AccessIntent intent() const { return intent_; }

	bool operator==(const GuestAddress &other) const
	{
		return bits_ == other.bits_ && realm_ == other.realm_ &&
		       encoding_ == other.encoding_ && intent_ == other.intent_;
	}
	bool operator!=(const GuestAddress &other) const { return !(*this == other); }

private:
	GuestAddress(uint32_t bits, GuestRealm realm, GuestEncoding encoding,
	             AccessIntent intent)
		: bits_(bits), realm_(realm), encoding_(encoding), intent_(intent)
	{
	}

	static GuestAddress make_claim(uint32_t bits, GuestRealm realm,
	                               GuestEncoding encoding, AccessIntent intent)
	{
		if (!combination_valid(realm, encoding) || !access_intent_valid(intent))
			return GuestAddress();
		return GuestAddress(bits, realm, encoding, intent);
	}

	uint32_t bits_;
	GuestRealm realm_;
	GuestEncoding encoding_;
	AccessIntent intent_;
};

inline bool access_kind_matches(AccessIntent intent, AccessKind kind)
{
	/* HostService is a semantic purpose; its operation-specific entry point must
	 * still state DataRead or DataWrite explicitly. */
	switch (intent) {
	case AccessIntent::PpcFetch:
		return kind == AccessKind::PpcInstructionFetch;
	case AccessIntent::Dr68kFetch:
	case AccessIntent::DataRead:
	case AccessIntent::VectorRead:
		return kind == AccessKind::DataRead;
	case AccessIntent::DataWrite:
	case AccessIntent::ReturnPush:
	case AccessIntent::ExceptionFrame:
	case AccessIntent::ContextSave:
		return kind == AccessKind::DataWrite;
	case AccessIntent::HostService:
		return kind == AccessKind::DataRead || kind == AccessKind::DataWrite;
	case AccessIntent::Unknown:
		return false;
	}
	return false;
}

struct TranslationCommonEvidence {
	TranslationCommonEvidence()
		: source(), logical_ea(0), resolved_pa(0), kind(AccessKind::Unknown),
		  width(0), byte_order(GuestByteOrder::Unknown),
		  storage(GuestStorage::Unknown),
		  permission_claim(TranslationPermission::Unresolved), page_crossing(false),
		  snapshot_present(false), msr(0), relevant_sr(0), sdr1(0),
		  mapping_generation(0)
	{
	}

	GuestAddress source;
	uint32_t logical_ea;
	uint32_t resolved_pa;
	AccessKind kind;
	uint8_t width;
	GuestByteOrder byte_order;
	GuestStorage storage;
	TranslationPermission permission_claim;
	bool page_crossing;
	bool snapshot_present;
	uint32_t msr;
	uint32_t relevant_sr;
	uint32_t sdr1;
	uint64_t mapping_generation;
};

struct BatEvidence {
	BatEvidence()
		: present(false), instruction_bank(false), pair(0), upper(0), lower(0)
	{
	}
	bool present;
	bool instruction_bank;
	uint8_t pair;
	uint32_t upper;
	uint32_t lower;
};

struct PteEvidence {
	PteEvidence()
		: present(false), pte0_address(0), pte1_address(0),
		  pte0(0), pte1(0), requested_rc_delta(0)
	{
	}
	bool present;
	uint32_t pte0_address;
	uint32_t pte1_address;
	uint32_t pte0;
	uint32_t pte1;
	uint32_t requested_rc_delta;
};

struct MachinePointerInverseEvidence {
	MachinePointerInverseEvidence()
		: present(false), current(false), scan_complete(false),
		  evidence_complete(false), owner_matches(0),
		  page_array_address(0), page_array_count(0),
		  descriptor_address(0), descriptor_value(0), descriptor_in_htab(false),
		  descriptor_pte0_address(0), logical_page(0),
		  mapping_generation(0), first_pa(0), last_pa(0)
	{
	}
	bool present;
	bool current;
	bool scan_complete;
	bool evidence_complete;
	uint32_t owner_matches;
	uint32_t page_array_address;
	uint32_t page_array_count;
	uint32_t descriptor_address;
	uint32_t descriptor_value;
	bool descriptor_in_htab;
	uint32_t descriptor_pte0_address;
	uint32_t logical_page;
	uint64_t mapping_generation;
	uint32_t first_pa;
	uint32_t last_pa;
};

/*
 * A candidate is untrusted structural input, not a capability.  PR3 validates
 * field presence and cross-field shape only.  It checks basic PTE T/V/RPN
 * closure, but deliberately does NOT authenticate BAT validity/coverage/
 * permission; PTE VSID/H/API/hash placement/permission; or live PageArray
 * descriptor ownership.  Those architectural checks and their provenance
 * belong to PR4's canonical resolver.  StructurallyComplete must therefore
 * never be treated as translation authority.
 */
struct TranslationEvidenceCandidate {
	TranslationEvidenceCandidate()
		: common(), route(TranslationRoute::Unresolved), bat(), pte(), inverse()
	{
	}
	TranslationCommonEvidence common;
	TranslationRoute route;
	BatEvidence bat;
	PteEvidence pte;
	MachinePointerInverseEvidence inverse;
};

enum class WitnessValidation : uint8_t {
	NoEvidence = 0,
	StructurallyComplete,
	InvalidSource,
	IntentKindMismatch,
	InvalidWidth,
	AddressOverflow,
	AddressOffsetMismatch,
	PageCrossingMismatch,
	CrossPageUnsupported,
	MissingSnapshot,
	UnresolvedByteOrder,
	UnresolvedStorage,
	PermissionNotAllowed,
	UnresolvedRoute,
	LogicalAddressMismatch,
	UnexpectedInverseEvidence,
	MissingInverseEvidence,
	InverseNotCurrent,
	InverseNotUnique,
	InverseGenerationMismatch,
	InverseLogicalPageMismatch,
	InverseOwnerIdentityMismatch,
	InverseClosureMismatch,
	TranslationModeMismatch,
	UnexpectedRouteEvidence,
	InvalidBatEvidence,
	InvalidPteEvidence,
	InvalidRcDelta
};

inline bool guest_access_width_valid(uint8_t width)
{
	return width == 1 || width == 2 || width == 4 || width == 8 || width == 16;
}

inline bool bat_evidence_empty(const BatEvidence &bat)
{
	return !bat.present && !bat.instruction_bank && bat.pair == 0 &&
	       bat.upper == 0 && bat.lower == 0;
}

inline bool pte_evidence_empty(const PteEvidence &pte)
{
	return !pte.present && pte.pte0_address == 0 && pte.pte1_address == 0 &&
	       pte.pte0 == 0 && pte.pte1 == 0 && pte.requested_rc_delta == 0;
}

inline bool inverse_evidence_empty(const MachinePointerInverseEvidence &inverse)
{
	return !inverse.present && !inverse.current && inverse.owner_matches == 0 &&
	       !inverse.scan_complete && !inverse.evidence_complete &&
	       inverse.page_array_address == 0 && inverse.page_array_count == 0 &&
	       inverse.descriptor_address == 0 && inverse.descriptor_value == 0 &&
	       !inverse.descriptor_in_htab && inverse.descriptor_pte0_address == 0 &&
	       inverse.logical_page == 0 && inverse.mapping_generation == 0 &&
	       inverse.first_pa == 0 && inverse.last_pa == 0;
}

inline WitnessValidation validate_translation_evidence_candidate(
	const TranslationEvidenceCandidate &candidate)
{
	const TranslationCommonEvidence &common = candidate.common;
	if (!common.source.well_formed_claim() ||
	    common.source.realm() != GuestRealm::Effective)
		return WitnessValidation::InvalidSource;
	if (!access_kind_matches(common.source.intent(), common.kind))
		return WitnessValidation::IntentKindMismatch;
	if (!guest_access_width_valid(common.width))
		return WitnessValidation::InvalidWidth;

	const uint64_t logical_last = static_cast<uint64_t>(common.logical_ea) +
	                              static_cast<uint64_t>(common.width) - 1;
	const uint64_t physical_last = static_cast<uint64_t>(common.resolved_pa) +
	                               static_cast<uint64_t>(common.width) - 1;
	if (logical_last > UINT32_MAX || physical_last > UINT32_MAX)
		return WitnessValidation::AddressOverflow;
	const bool calculated_crossing =
		(common.logical_ea >> 12) != (static_cast<uint32_t>(logical_last) >> 12);
	const bool calculated_physical_crossing =
		(common.resolved_pa >> 12) != (static_cast<uint32_t>(physical_last) >> 12);
	if (common.page_crossing != calculated_crossing)
		return WitnessValidation::PageCrossingMismatch;
	if (calculated_crossing != calculated_physical_crossing)
		return WitnessValidation::AddressOffsetMismatch;
	if (calculated_crossing)
		return WitnessValidation::CrossPageUnsupported;
	if (!common.snapshot_present)
		return WitnessValidation::MissingSnapshot;
	if (common.byte_order != GuestByteOrder::BigEndian &&
	    common.byte_order != GuestByteOrder::LittleEndian)
		return WitnessValidation::UnresolvedByteOrder;
	if (common.storage != GuestStorage::Memory &&
	    common.storage != GuestStorage::Mmio)
		return WitnessValidation::UnresolvedStorage;
	if (common.permission_claim != TranslationPermission::Allowed)
		return WitnessValidation::PermissionNotAllowed;
	if (candidate.route == TranslationRoute::Unresolved)
		return WitnessValidation::UnresolvedRoute;

	if (common.source.encoding() == GuestEncoding::RealmNative) {
		if (common.logical_ea != common.source.bits())
			return WitnessValidation::LogicalAddressMismatch;
		if (!inverse_evidence_empty(candidate.inverse))
			return WitnessValidation::UnexpectedInverseEvidence;
	} else {
		if (!candidate.inverse.present)
			return WitnessValidation::MissingInverseEvidence;
		if (!candidate.inverse.current)
			return WitnessValidation::InverseNotCurrent;
		if (!candidate.inverse.scan_complete || !candidate.inverse.evidence_complete)
			return WitnessValidation::InverseOwnerIdentityMismatch;
		if (candidate.inverse.owner_matches != 1)
			return WitnessValidation::InverseNotUnique;
		if (candidate.inverse.mapping_generation != common.mapping_generation)
			return WitnessValidation::InverseGenerationMismatch;
		if (candidate.inverse.logical_page != (common.logical_ea >> 12))
			return WitnessValidation::InverseLogicalPageMismatch;
		const uint64_t page_array_end =
			static_cast<uint64_t>(candidate.inverse.page_array_address) +
			static_cast<uint64_t>(candidate.inverse.page_array_count) * 4u;
		const uint64_t descriptor_address =
			static_cast<uint64_t>(candidate.inverse.page_array_address) +
			static_cast<uint64_t>(candidate.inverse.logical_page) * 4u;
		const uint64_t descriptor_pte0_address =
			static_cast<uint64_t>(common.sdr1 & 0xffff0000u) +
			(static_cast<uint64_t>(candidate.inverse.descriptor_value >> 12) << 3);
		if (candidate.inverse.page_array_count == 0 ||
		    (candidate.inverse.page_array_address & 3u) != 0 ||
		    candidate.inverse.logical_page >= candidate.inverse.page_array_count ||
		    page_array_end > static_cast<uint64_t>(UINT32_MAX) + 1u ||
		    descriptor_address != candidate.inverse.descriptor_address ||
		    !candidate.inverse.descriptor_in_htab ||
		    (candidate.inverse.descriptor_value & 0x00000801u) != 0x00000801u ||
		    descriptor_pte0_address > UINT32_MAX ||
		    candidate.route != TranslationRoute::Pte || !candidate.pte.present ||
		    descriptor_pte0_address != candidate.pte.pte0_address ||
		    candidate.inverse.descriptor_pte0_address !=
		        candidate.pte.pte0_address)
			return WitnessValidation::InverseOwnerIdentityMismatch;
		if (candidate.inverse.first_pa != common.resolved_pa ||
		    candidate.inverse.first_pa != common.source.bits() ||
		    candidate.inverse.last_pa != static_cast<uint32_t>(physical_last))
			return WitnessValidation::InverseClosureMismatch;
	}

	const uint32_t translation_mask =
		common.kind == AccessKind::PpcInstructionFetch ? 0x20u : 0x10u;
	if (candidate.route == TranslationRoute::RealModeIdentity) {
		if ((common.msr & translation_mask) != 0 ||
		    common.logical_ea != common.resolved_pa)
			return WitnessValidation::TranslationModeMismatch;
		if (!bat_evidence_empty(candidate.bat) ||
		    !pte_evidence_empty(candidate.pte))
			return WitnessValidation::UnexpectedRouteEvidence;
		return WitnessValidation::StructurallyComplete;
	}

	if ((common.msr & translation_mask) == 0)
		return WitnessValidation::TranslationModeMismatch;
	/* BAT and PTE translations preserve the page offset. */
	if ((common.logical_ea & 0xfffu) != (common.resolved_pa & 0xfffu))
		return WitnessValidation::AddressOffsetMismatch;
	if (candidate.route == TranslationRoute::Bat) {
		if (!candidate.bat.present || candidate.bat.pair >= 4 ||
		    candidate.bat.instruction_bank !=
		        (common.kind == AccessKind::PpcInstructionFetch))
			return WitnessValidation::InvalidBatEvidence;
		if (!pte_evidence_empty(candidate.pte))
			return WitnessValidation::UnexpectedRouteEvidence;
		return WitnessValidation::StructurallyComplete;
	}

	if (candidate.route != TranslationRoute::Pte)
		return WitnessValidation::UnresolvedRoute;
	if (!bat_evidence_empty(candidate.bat))
		return WitnessValidation::UnexpectedRouteEvidence;
	if (!candidate.pte.present || (candidate.pte.pte0_address & 7u) != 0 ||
	    candidate.pte.pte0_address > UINT32_MAX - 4u ||
	    candidate.pte.pte1_address != candidate.pte.pte0_address + 4u)
		return WitnessValidation::InvalidPteEvidence;
	if ((common.relevant_sr & 0x80000000u) != 0 ||
	    (candidate.pte.pte0 & 0x80000000u) == 0 ||
	    ((candidate.pte.pte1 & 0xfffff000u) |
	     (common.logical_ea & 0xfffu)) != common.resolved_pa)
		return WitnessValidation::InvalidPteEvidence;

	static const uint32_t kReferenced = 0x00000100u;
	static const uint32_t kChanged = 0x00000080u;
	static const uint32_t kRcMask = kReferenced | kChanged;
	if ((candidate.pte.requested_rc_delta & ~kRcMask) != 0 ||
	    (candidate.pte.pte1 & candidate.pte.requested_rc_delta) != 0)
		return WitnessValidation::InvalidRcDelta;
	const uint32_t final_pte1 =
		candidate.pte.pte1 | candidate.pte.requested_rc_delta;
	const uint32_t required = common.kind == AccessKind::DataWrite
		? kRcMask : kReferenced;
	if ((final_pte1 & required) != required)
		return WitnessValidation::InvalidRcDelta;
	return WitnessValidation::StructurallyComplete;
}

class TranslationWitness {
public:
	TranslationWitness()
		: state_(WitnessState::Invalid), source_(), candidate_present_(false),
		  candidate_(), structural_validation_(WitnessValidation::NoEvidence)
	{
	}

	/* Records a failed/unavailable resolution without inventing route or PA. */
	static TranslationWitness unresolved(const GuestAddress &source)
	{
		if (!source.well_formed_claim())
			return TranslationWitness();
		return TranslationWitness(source);
	}

	/* Retains untrusted evidence and its pure structural result, still unresolved. */
	static TranslationWitness unresolved(const TranslationEvidenceCandidate &candidate)
	{
		if (!candidate.common.source.well_formed_claim())
			return TranslationWitness();
		return TranslationWitness(candidate);
	}

	WitnessState state() const { return state_; }
	const GuestAddress &source() const { return source_; }
	bool untrusted_candidate_present() const { return candidate_present_; }
	const TranslationEvidenceCandidate &untrusted_candidate() const
	{
		return candidate_;
	}
	WitnessValidation structural_validation() const { return structural_validation_; }
	bool authenticated() const { return state_ == WitnessState::Resolved; }

private:
	/* Only the non-injectable, request-only live facade may cross from checked
	 * structural evidence to authority. The constructor repeats the structural
	 * validation so even that friend fails closed if its final checks drift. */
	friend DataTransactionResult guest_data_mmu_execute_live(
		const DataAccessRequest &request);
	friend InstructionTransactionResult guest_instruction_mmu_execute_live(
		const InstructionFetchRequest &request);
	explicit TranslationWitness(const TranslationEvidenceCandidate &candidate,
	                            WitnessState authenticated_state)
		: state_(WitnessState::Invalid), source_(candidate.common.source),
		  candidate_present_(false), candidate_(candidate),
		  structural_validation_(validate_translation_evidence_candidate(candidate))
	{
		if (authenticated_state == WitnessState::Resolved &&
		    structural_validation_ == WitnessValidation::StructurallyComplete) {
			state_ = WitnessState::Resolved;
			candidate_present_ = true;
		}
	}

	explicit TranslationWitness(const GuestAddress &source)
		: state_(WitnessState::Unresolved), source_(source),
		  candidate_present_(false), candidate_(),
		  structural_validation_(WitnessValidation::NoEvidence)
	{
	}

	explicit TranslationWitness(const TranslationEvidenceCandidate &candidate)
		: state_(WitnessState::Unresolved), source_(candidate.common.source),
		  candidate_present_(true), candidate_(candidate),
		  structural_validation_(validate_translation_evidence_candidate(candidate))
	{
	}

	WitnessState state_;
	GuestAddress source_;
	bool candidate_present_;
	TranslationEvidenceCandidate candidate_;
	WitnessValidation structural_validation_;
};

} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_ADDRESS_HPP */
