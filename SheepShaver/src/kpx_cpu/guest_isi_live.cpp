/*
 * Private exact-v02.27/v02.28 live ISI preflight and plan staging.
 *
 * IR-on fetches authenticate the NanoKernel exception realm before the
 * canonical transaction because a matching-PTE protection or Guarded fault may
 * set PTE R.  Early exact-v02.27/v02.28 IR-off fetches cannot fault through the
 * MMU; they instead require an authenticated real-mode identity result and never
 * stage an ISI. All authority is revalidated afterward. This file itself
 * performs no CPU mutation.
 */
#include "guest_isi_live.h"
#include "ppc_le_mode.h"
#include "nk_kdp_identity.h"
#include "guest_vec_route.h"
#include "guest_data_mmu_live_platform.h"
#include "guest_instruction_mmu_live.hpp"
#include "opcode_test_authority.h"
#include "exc_core.h"
#include "vm_shadow_map.h"
#include "nk_v0224_mmu_auth.h"

extern "C" uint64_t ns_m18_natmem_logical_base;
extern "C" volatile uint32_t ns_m18_packed_translation_active;

/* Avoid importing the broad legacy patch surface. This post-PatchROM query is
 * the sole production runtime-family authority.  The second authority source
 * is the private lexical, process-isolated instruction-test lease. */
extern bool RomCompatIsV0227(void);
extern bool RomCompatIsV0228(void);
extern bool RomCompatIsV0213(void);
extern bool RomCompatIsV0224(void);

#include <limits.h>
#include <stdlib.h>
#include <string.h>

namespace newsheep {
namespace nkdr {
namespace internal {

bool guest_isi_live_route_requested(void)
{
	/* Intent is process configuration and may be cached.  Runtime/test
	 * authority is deliberately absent here because CPU initialization runs
	 * before the ROM contract is committed. */
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_GUEST_INSTRUCTION_MMU");
		/* This switch changes the instruction realm, so accept one literal
		 * spelling only.  Values such as "yes" or "2" are configuration
		 * errors, not permission to route architectural fetches. */
		requested = value && strcmp(value, "1") == 0 ? 1 : 0;
	}
	return requested != 0;
}

/* THE FAMILY ROWS -- the ISI twin of guest_dsi_live.cpp's table, and the same
 * finding: the family key protected one ABSOLUTE handler physical address (and
 * its static alias), not a behaviour.  The table offsets, the vector word at
 * SPRG3+0x10, the EWA span and the four-word prologue are all read from the
 * live guest and revalidated; only the PA the ROM links its NanoKernel ISI
 * handler at is static.
 *
 * MEASURED by signature in each ROM's DECODED image (NS_DUMP_ROM), searching
 * for the prologue words and verifying the NK vector-table initializer:
 *
 *   route          v02.27 decoded  v02.28 decoded  v02.24 decoded
 *   ISI handler    0x00313940      0x00313940      0x00313960 (+0x20)
 *
 * Exactly one hit in each image.  Note v02.24's sign is OPPOSITE to its DSI
 * system handler's -0x20, so there is no uniform shift to lean on.  The shared
 * low exception stub is at decoded 0x00300408 in ALL THREE images,
 * byte-identical, which is why the SPRG1/SPRG2 = interrupted r1/LR convention
 * this file's plan composes is the same across all three families.  v02.28's
 * decoded NK [0x300000..0x30d000) and [0x310900..0x316854) (low stub, vector
 * table init at 0x311594/0x311700, and ISI handler) match v02.27 byte-for-byte.
 * Guest physical = decoded offset + TrampolineRomVirt() (0x00c00000 here);
 * the static alias is 0x50000000 + the decoded offset.
 *
 * Arrays are per-row on purpose even where they compare equal -- see the same
 * note in nw_vm_page_coord_recipe.h.
 * Recon and receipts: docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md.
 */
static const unsigned kHandlerPrefixWords = 4;

struct IsiHandlerRecipe {
	const char *family_name;
	uint32_t handler_pa;
	uint32_t static_alias;
	const uint32_t *prefix; /* kHandlerPrefixWords */
};

/* v02.27 -- exact decoded v02.27 source, container MD5
 * 66210b4f71df8a580eb175f52b9d0f88, `[S2B-ROM-ADMITTED] family=v02.27
 * header=ec86128e`, decoded-sha256
 * 0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8.
 * Its exception stub at static 50300408 is:
 *   mtspr SPRG1,r1; mflr r1; mtspr SPRG2,r1; mfspr r1,SPRG3;
 *   lwz r1,0x10(r1); mtlr r1; blrl
 * (`7c3143a6 7c2802a6 7c3243a6 7c3342a6 80210010 7c2803a6
 * 4e800021`).  Thus the low live slot is the handler selected by guest code,
 * while SPRG1/2 must preserve the interrupted r1/LR.  The handler prefix at
 * relocated 00f13940 is separately captured below (`bl 00f13d40; andis.;
 * beq; mfspr r8,SPRG0`), so a writable vector alone cannot authorize a plan. */
static const uint32_t kHandlerPrefixV0227[kHandlerPrefixWords] = {
	0x48000401u, 0x75684020u, 0x418200a8u, 0x7d1042a6u
};

/* v02.28 -- independently measured in the decoded "Mac OS ROM 9.2.2 Universal"
 * image (#2871).  Container MD5 d69b40cf8fe0fa00c98c75dd41e888d4, admitted as
 * `[S2B-ROM-ADMITTED] family=v02.28 header=ecc6f29a`, decoded-sha256
 * 7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7.  The low
 * stub (0x00f00408), vector-table init (0x311594/0x311700), handler PA
 * (0x00f13940 / static 0x50313940), and full body match v02.27 byte-for-byte;
 * kept as an independent row so v02.28 no longer rides v02.27's recipe. */
static const uint32_t kHandlerPrefixV0228[kHandlerPrefixWords] = {
	0x48000401u, 0x75684020u, 0x418200a8u, 0x7d1042a6u
};

/* v02.24 -- independently measured in the decoded "Mac OS ROM 8.4" image (the
 * ROM the 9.2.1 boot medium's own System Folder carries).  Decoded SHA-256
 * 8f38dceae5a81e307995ef33f9cfa435661eac5b13b6c9b5797a5d9f75880496.  The words
 * are identical to v02.27's because the first is a PC-RELATIVE `bl +0x400`;
 * the row is kept separate so that stays a measurement, not an inheritance. */
static const uint32_t kHandlerPrefixV0224[kHandlerPrefixWords] = {
	0x48000401u, 0x75684020u, 0x418200a8u, 0x7d1042a6u
};

static const IsiHandlerRecipe kIsiRecipeV0227 = {
	"v02.27", 0x00f13940u, 0x50313940u, kHandlerPrefixV0227
};
static const IsiHandlerRecipe kIsiRecipeV0228 = {
	"v02.28", 0x00f13940u, 0x50313940u, kHandlerPrefixV0228
};
static const IsiHandlerRecipe kIsiRecipeV0224 = {
	"v02.24", 0x00f13960u, 0x50313960u, kHandlerPrefixV0224
};

/* NULL means REFUSE THE ROUTE, never "reuse the last good row".  v02.28 now
 * returns its own measured row pointer so a mid-preflight family flip is
 * caught by pointer inequality.  v02.13 keeps its existing conjunction and
 * preserved v02.27 row mapping. */
static const IsiHandlerRecipe *guest_isi_live_active_recipe(void)
{
	if (RomCompatIsV0227() ||
	    (RomCompatIsV0213() && ns_m18_natmem_logical_base != 0 &&
	     ns_m18_packed_translation_active != 0) ||
	    ns_opcode_test_v0227_instruction_mmu_scope_active())
		return &kIsiRecipeV0227;
	if (RomCompatIsV0228())
		return &kIsiRecipeV0228;
	/* Sealed identity first, so a non-v02.24 boot never emits the receipt. */
	if (RomCompatIsV0224() && NkV0224MmuAuthArmed("isi"))
		return &kIsiRecipeV0224;
	return NULL;
}

bool guest_isi_live_route_authorized(void)
{
	return guest_isi_live_active_recipe() != NULL;
}

bool guest_isi_live_route_enabled(void)
{
	return (guest_isi_live_route_requested() ||
	        ns_m18_vm_shadow_active_flag != 0 ||
	        ns_m18_packed_translation_active != 0) &&
	       guest_isi_live_route_authorized();
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep

/* #1621 S3 PR1 (NS_M18_XLATE=1, default 0): set on the CPU thread when XLATE arms
 * (ppc-execute.cpp ns_xlate_try_arm).  Defined here, not in the XLATE adapter, so the
 * standalone ISI fixtures that link this file alone still link. */
extern "C" { volatile uint32_t ns_xlate_isi_authority = 0; }

namespace newsheep {
namespace nkdr {
namespace internal {

GuestIsiLiveAdmissionSnapshot guest_isi_live_admission_snapshot(void)
{
	return {
		__atomic_load_n(&ns_xlate_isi_authority, __ATOMIC_ACQUIRE) != 0,
		guest_isi_live_route_authorized(),
	};
}

/* WHY a separate predicate (technical): XLATE hands an interpreter IR=1 fetch the ITLB
 * cannot satisfy to guest_isi_live_execute() so the guest takes its architectural ISI.  On
 * VM off neither the shadow nor NS_GUEST_INSTRUCTION_MMU enables this route, and widening
 * guest_isi_live_route_enabled() itself would also flip ppc-cpu.cpp's per-scope
 * guest_isi_fetch_route, sending EVERY fetch (IR=0 too) through the transaction.  So only
 * the transaction's own admission checks consult this wider predicate; the family recipe
 * is still required, unchanged.  WHY (plain): a translated fetch that misses must reach
 * the Mac's own fault handler, without changing how anything else is fetched. */
static bool guest_isi_live_route_live(void)
{
	return guest_isi_live_route_enabled() ||
	       (ns_xlate_isi_authority != 0 && guest_isi_live_route_authorized());
}

/* Called once per boot by XLATE's runtime interlock (ppc-execute.cpp ns_xlate_try_arm).  Grants
 * the widening above only when this ROM family's ISI recipe exists; a refusal leaves the
 * flag 0 and XLATE refuses to arm. */
bool guest_isi_live_xlate_admit(void)
{
	if (!guest_isi_live_route_authorized())
		return false;
	__atomic_store_n(&ns_xlate_isi_authority, 1u, __ATOMIC_RELEASE);
	return true;
}

void guest_isi_live_xlate_reset_boot(void)
{
	__atomic_store_n(&ns_xlate_isi_authority, 0u, __ATOMIC_RELEASE);
}

namespace {

static const uint32_t kSystemTableOffset = 0x360u;
static const uint32_t kAlternateTableOffset = 0x420u;
static const uint32_t kMemRetryTableOffset = 0x4e0u;
static const uint32_t kIsiSlotOffset = 0x10u;
static const uint32_t kEwaBefore = 0x20u;
static const uint32_t kEwaLength = 0xa0u;


struct GuestIsiLivePreflight {
	GuestIsiLivePreflight()
		: cpu(), recipe(0), kdp(0), table_offset(0), ewa(), vector() {}

	GuestDataMmuCpuSnapshot cpu;
	const IsiHandlerRecipe *recipe;
	uint32_t kdp;
	uint32_t table_offset;
	GuestDataMmuWritableRamSpanReceipt ewa;
	GuestDataMmuBe32RamWordReceipt vector;
	GuestDataMmuBe32RamWordReceipt prefix[kHandlerPrefixWords];
};

struct PreparedFields {
	PreparedFields()
		: sprg1(0), sprg2(0), srr0(0), srr1(0), msr(0), handler_pc(0) {}
	uint32_t sprg1;
	uint32_t sprg2;
	uint32_t srr0;
	uint32_t srr1;
	uint32_t msr;
	uint32_t handler_pc;
};

static bool same_architectural_snapshot(
	const GuestDataMmuCpuSnapshot &first,
	const GuestDataMmuCpuSnapshot &second)
{
	if (!first.same_exception_delivery_state(second) ||
	    first.state.mapping_generation != second.state.mapping_generation)
		return false;
	for (unsigned i = 0; i < 16; ++i) {
		if (first.state.sr[i] != second.state.sr[i] ||
		    first.state.bat[i] != second.state.bat[i])
			return false;
	}
	return true;
}

static bool admitted_table(uint32_t table_offset)
{
	/* MemRetry is deliberately absent. Its v02.27 default changes the retry
	 * contract and cannot share the System/Alternate ISI stub by address lore. */
	return table_offset == kSystemTableOffset ||
	       table_offset == kAlternateTableOffset;
}

static GuestIsiLiveRejectCause receipts_current(
	const GuestIsiLivePreflight &preflight)
{
	if (preflight.kdp == 0 ||
	    ns_nk_identity_route_kdp(preflight.cpu.state.sdr1,
	                             preflight.cpu.sprg0) != preflight.kdp ||
	    preflight.cpu.sprg0 != preflight.kdp ||
	    preflight.cpu.sprg0 < kEwaBefore ||
	    preflight.cpu.sprg0 >
	        UINT32_MAX - (kEwaLength - kEwaBefore - 1u) ||
	    preflight.cpu.sprg3 < preflight.kdp ||
	    preflight.table_offset != preflight.cpu.sprg3 - preflight.kdp ||
	    !admitted_table(preflight.table_offset) ||
	    preflight.table_offset == kMemRetryTableOffset ||
	    preflight.cpu.sprg3 > UINT32_MAX - kIsiSlotOffset)
		return GuestIsiLiveRejectCause::RouteInvalid;

	if (preflight.ewa.pa() != preflight.cpu.sprg0 - kEwaBefore ||
	    preflight.ewa.length() != kEwaLength ||
	    !guest_data_mmu_live_writable_ram_span_current(&preflight.ewa))
		return GuestIsiLiveRejectCause::GeometryInvalid;

	/* The CAPTURED row, not a fresh query: the number and placement of sealed
	 * identity queries per preflight is part of this file's contract, and the
	 * callers below own it.  A row that has since changed is caught there. */
	const IsiHandlerRecipe *recipe = preflight.recipe;
	if (recipe == NULL)
		return GuestIsiLiveRejectCause::UnsupportedRuntime;

	if (!guest_data_mmu_live_be32_ram_word_current(&preflight.vector) ||
	    preflight.vector.pa() != preflight.cpu.sprg3 + kIsiSlotOffset ||
	    preflight.vector.value() == recipe->static_alias ||
	    preflight.vector.value() != recipe->handler_pa)
		return GuestIsiLiveRejectCause::VectorInvalid;

	for (unsigned i = 0; i < kHandlerPrefixWords; ++i) {
		if (!guest_data_mmu_live_be32_ram_word_current(
		        &preflight.prefix[i]) ||
		    preflight.prefix[i].pa() != recipe->handler_pa + i * 4u ||
		    preflight.prefix[i].value() != recipe->prefix[i])
			return GuestIsiLiveRejectCause::HandlerInvalid;
	}
	return GuestIsiLiveRejectCause::None;
}

static GuestIsiLiveRejectCause capture_preflight(
	const GuestDataMmuCpuSnapshot &first,
	GuestIsiLivePreflight *out_preflight)
{
	if (!out_preflight)
		return GuestIsiLiveRejectCause::RouteInvalid;
	*out_preflight = GuestIsiLivePreflight();

	/* Exception realm: the kernel's own pointer (SPRG0) must name the KDP this
	 * route reads.  Historically that KDP was derived from the CURRENT SDR1
	 * only; nk_kdp_identity.h also admits the established NanoKernel identity,
	 * so a fault taken while supervisor code (e.g. Virtual PC) has its own HTAB
	 * installed still reaches the kernel's authenticated handler.  The fixed
	 * vector/handler-prefix authentication below is unchanged: a foreign
	 * context that replaced SPRG0/SPRG3, the table slot or the handler is still
	 * rejected, exactly as before. */
	const uint32_t kdp = ns_nk_identity_route_kdp(first.state.sdr1, first.sprg0);
	if (kdp == 0)
		return GuestIsiLiveRejectCause::RouteInvalid;
	if (first.sprg0 != kdp || first.sprg0 < kEwaBefore ||
	    first.sprg0 > UINT32_MAX - (kEwaLength - kEwaBefore - 1u) ||
	    first.sprg3 < kdp || first.sprg3 > UINT32_MAX - kIsiSlotOffset)
		return GuestIsiLiveRejectCause::RouteInvalid;
	const uint32_t table_offset = first.sprg3 - kdp;
	if (!admitted_table(table_offset) || table_offset == kMemRetryTableOffset)
		return GuestIsiLiveRejectCause::RouteInvalid;

	/* One identity query, in the same place the pre-#1165 code made its first
	 * one for this preflight; everything downstream compares against this row
	 * rather than asking again. */
	const IsiHandlerRecipe *recipe = guest_isi_live_active_recipe();
	if (recipe == NULL)
		return GuestIsiLiveRejectCause::UnsupportedRuntime;

	GuestIsiLivePreflight captured;
	captured.cpu = first;
	captured.recipe = recipe;
	captured.kdp = kdp;
	captured.table_offset = table_offset;
	if (!guest_data_mmu_live_capture_writable_ram_span(
	        first.sprg0 - kEwaBefore, kEwaLength, &captured.ewa) ||
	    captured.ewa.pa() != first.sprg0 - kEwaBefore ||
	    captured.ewa.length() != kEwaLength)
		return GuestIsiLiveRejectCause::GeometryInvalid;

	if (!guest_data_mmu_live_capture_be32_ram_word(
	        first.sprg3 + kIsiSlotOffset, &captured.vector) ||
	    captured.vector.pa() != first.sprg3 + kIsiSlotOffset ||
	    captured.vector.value() == recipe->static_alias ||
	    captured.vector.value() != recipe->handler_pa)
		return GuestIsiLiveRejectCause::VectorInvalid;

	for (unsigned i = 0; i < kHandlerPrefixWords; ++i) {
		if (!guest_data_mmu_live_capture_be32_ram_word(
		        recipe->handler_pa + i * 4u, &captured.prefix[i]) ||
		    captured.prefix[i].pa() != recipe->handler_pa + i * 4u ||
		    captured.prefix[i].value() != recipe->prefix[i])
			return GuestIsiLiveRejectCause::HandlerInvalid;
	}

	/* Physical authority is closed before the final CPU capture. A nested
	 * execute cannot restore this preflight because scope_serial is monotonic. */
	GuestIsiLiveRejectCause current = receipts_current(captured);
	if (current != GuestIsiLiveRejectCause::None)
		return current;
	if (!guest_isi_live_route_live() ||
	    guest_isi_live_active_recipe() != recipe)
		return GuestIsiLiveRejectCause::UnsupportedRuntime;
	GuestDataMmuCpuSnapshot final_cpu;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&final_cpu))
		return GuestIsiLiveRejectCause::SnapshotUnavailable;
	if (!same_architectural_snapshot(first, final_cpu))
		return GuestIsiLiveRejectCause::SnapshotChanged;

	/* A matching SPRG0 can identify a relocation before the old KDP is
	 * replaced. Publish only after preflight succeeds and RAM covers the
	 * whole page. The smaller exception workspace omits FlatPageList fields. */
	NsNkKdpIdentity &nk_id = ns_nk_kdp_identity_state();
	if (nk_id.foreign_active && kdp != nk_id.kdp) {
		GuestDataMmuWritableRamSpanReceipt page;
		if (!guest_data_mmu_live_capture_writable_ram_span(kdp, 0x1000u, &page) ||
		    page.pa() != kdp || page.length() != 0x1000u)
			return GuestIsiLiveRejectCause::GeometryInvalid;
		if (ns_nk_identity_reconcile(nk_id, first.state.sdr1, first.sprg0, 0u, 0u))
			ns_nk_identity_receipt(stderr, nk_id, NS_NK_SDR1_RELOCATED_LATE, first.pc,
			                       first.state.sdr1, first.state.sdr1, first.sprg0, 0u,
			                       nk_id.kdp);
	}

	*out_preflight = captured;
	return GuestIsiLiveRejectCause::None;
}

static GuestIsiLiveRejectCause preflight_current(
	const GuestIsiLivePreflight &preflight)
{
	if (!guest_isi_live_route_live() || preflight.recipe == NULL ||
	    guest_isi_live_active_recipe() != preflight.recipe)
		return GuestIsiLiveRejectCause::UnsupportedRuntime;
	const GuestIsiLiveRejectCause current = receipts_current(preflight);
	if (current != GuestIsiLiveRejectCause::None)
		return current;
	GuestDataMmuCpuSnapshot now;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&now))
		return GuestIsiLiveRejectCause::SnapshotUnavailable;
	return same_architectural_snapshot(preflight.cpu, now)
		? GuestIsiLiveRejectCause::None
		: GuestIsiLiveRejectCause::SnapshotChanged;
}

/* PEM 3.1.4.4. Only the transaction address is munged. The architectural
 * snapshot must retain PC so ISI and rfi agree on the interrupted word. */
static uint32_t instruction_ea(const GuestDataMmuCpuSnapshot &cpu)
{
	return (cpu.state.msr & ppc_le::kMsrLe) ? ppc_le::fetch_ea(cpu.pc) : cpu.pc;
}

static bool request_matches_cpu(
	const InstructionFetchRequest &request,
	const GuestDataMmuCpuSnapshot &cpu)
{
	/* Bind the request to this CPU scope before a transaction can set PTE R. */
	return request.source.well_formed_claim() &&
	       request.source.realm() == GuestRealm::Effective &&
	       request.source.encoding() == GuestEncoding::RealmNative &&
	       request.source.intent() == AccessIntent::PpcFetch &&
	       request.kind == AccessKind::PpcInstructionFetch &&
	       access_kind_matches(request.source.intent(), request.kind) &&
	       request.width == 4u &&
	       request.byte_order == GuestByteOrder::BigEndian &&
	       (request.source.bits() & 3u) == 0 &&
	       request.source.bits() == instruction_ea(cpu);
}

static bool completed_candidate_equal(const TranslationEvidenceCandidate &a,
	                                  const TranslationEvidenceCandidate &b)
{
	const TranslationCommonEvidence &x = a.common, &y = b.common;
	return x.source == y.source && x.logical_ea == y.logical_ea &&
	       x.resolved_pa == y.resolved_pa && x.kind == y.kind &&
	       x.width == y.width && x.byte_order == y.byte_order &&
	       x.storage == y.storage && x.permission_claim == y.permission_claim &&
	       x.page_crossing == y.page_crossing &&
	       x.snapshot_present == y.snapshot_present && x.msr == y.msr &&
	       x.relevant_sr == y.relevant_sr && x.sdr1 == y.sdr1 &&
	       x.mapping_generation == y.mapping_generation && a.route == b.route &&
	       a.bat.present == b.bat.present &&
	       a.bat.instruction_bank == b.bat.instruction_bank &&
	       a.bat.pair == b.bat.pair && a.bat.upper == b.bat.upper &&
	       a.bat.lower == b.bat.lower && a.pte.present == b.pte.present &&
	       a.pte.pte0_address == b.pte.pte0_address &&
	       a.pte.pte1_address == b.pte.pte1_address &&
	       a.pte.pte0 == b.pte.pte0 && a.pte.pte1 == b.pte.pte1 &&
	       a.pte.requested_rc_delta == b.pte.requested_rc_delta &&
	       a.inverse.present == b.inverse.present &&
	       a.inverse.current == b.inverse.current &&
	       a.inverse.scan_complete == b.inverse.scan_complete &&
	       a.inverse.evidence_complete == b.inverse.evidence_complete &&
	       a.inverse.owner_matches == b.inverse.owner_matches &&
	       a.inverse.page_array_address == b.inverse.page_array_address &&
	       a.inverse.page_array_count == b.inverse.page_array_count &&
	       a.inverse.descriptor_address == b.inverse.descriptor_address &&
	       a.inverse.descriptor_value == b.inverse.descriptor_value &&
	       a.inverse.descriptor_in_htab == b.inverse.descriptor_in_htab &&
	       a.inverse.descriptor_pte0_address == b.inverse.descriptor_pte0_address &&
	       a.inverse.logical_page == b.inverse.logical_page &&
	       a.inverse.mapping_generation == b.inverse.mapping_generation &&
	       a.inverse.first_pa == b.inverse.first_pa &&
	       a.inverse.last_pa == b.inverse.last_pa;
}

static bool valid_completed_result(const InstructionFetchRequest &request,
	                               const GuestDataMmuCpuSnapshot &cpu,
	                               const InstructionTransactionResult &result)
{
	return result.status == InstructionTransactionStatus::Completed &&
	       result.fault == InstructionFaultCause::None &&
	       result.reject == InstructionRejectCause::None &&
	       result.fault_ea == instruction_ea(cpu) && result.candidate_present &&
	       result.candidate.common.source == request.source &&
	       result.candidate.common.logical_ea == instruction_ea(cpu) &&
	       validate_translation_evidence_candidate(result.candidate) ==
	           WitnessValidation::StructurallyComplete &&
	       result.witness.authenticated() &&
	       result.witness.source() == request.source &&
	       result.witness.untrusted_candidate_present() &&
	       result.witness.structural_validation() ==
	           WitnessValidation::StructurallyComplete &&
	       completed_candidate_equal(
	           result.candidate, result.witness.untrusted_candidate());
}

static bool same_real_candidate(
	const TranslationEvidenceCandidate &first,
	const TranslationEvidenceCandidate &second)
{
	return first.common.source == second.common.source &&
	       first.common.logical_ea == second.common.logical_ea &&
	       first.common.resolved_pa == second.common.resolved_pa &&
	       first.common.kind == second.common.kind &&
	       first.common.width == second.common.width &&
	       first.common.byte_order == second.common.byte_order &&
	       first.common.storage == second.common.storage &&
	       first.common.permission_claim == second.common.permission_claim &&
	       first.common.page_crossing == second.common.page_crossing &&
	       first.common.snapshot_present == second.common.snapshot_present &&
	       first.common.msr == second.common.msr &&
	       first.common.relevant_sr == second.common.relevant_sr &&
	       first.common.sdr1 == second.common.sdr1 &&
	       first.common.mapping_generation ==
	           second.common.mapping_generation &&
	       first.route == second.route &&
	       bat_evidence_empty(first.bat) && bat_evidence_empty(second.bat) &&
	       pte_evidence_empty(first.pte) && pte_evidence_empty(second.pte) &&
	       inverse_evidence_empty(first.inverse) &&
	       inverse_evidence_empty(second.inverse);
}

static bool valid_real_mode_completed(
	const InstructionFetchRequest &request,
	const GuestDataMmuCpuSnapshot &cpu,
	const InstructionTransactionResult &result)
{
	if (result.status != InstructionTransactionStatus::Completed ||
	    result.fault != InstructionFaultCause::None ||
	    result.reject != InstructionRejectCause::None ||
	    result.fault_ea != instruction_ea(cpu) || !result.candidate_present ||
	    validate_translation_evidence_candidate(result.candidate) !=
	        WitnessValidation::StructurallyComplete ||
	    result.candidate.route != TranslationRoute::RealModeIdentity ||
	    result.candidate.common.source != request.source ||
	    result.candidate.common.logical_ea != instruction_ea(cpu) ||
	    result.candidate.common.resolved_pa != instruction_ea(cpu) ||
	    result.candidate.common.kind != AccessKind::PpcInstructionFetch ||
	    result.candidate.common.width != 4u ||
	    result.candidate.common.byte_order != GuestByteOrder::BigEndian ||
	    result.candidate.common.storage != GuestStorage::Memory ||
	    result.candidate.common.permission_claim !=
	        TranslationPermission::Allowed ||
	    result.candidate.common.page_crossing ||
	    !result.candidate.common.snapshot_present ||
	    result.candidate.common.msr != cpu.state.msr ||
	    result.candidate.common.relevant_sr != 0 ||
	    result.candidate.common.sdr1 != cpu.state.sdr1 ||
	    !bat_evidence_empty(result.candidate.bat) ||
	    !pte_evidence_empty(result.candidate.pte) ||
	    !inverse_evidence_empty(result.candidate.inverse) ||
	    !result.witness.authenticated() ||
	    result.witness.state() != WitnessState::Resolved ||
	    result.witness.source() != request.source ||
	    !result.witness.untrusted_candidate_present() ||
	    result.witness.structural_validation() !=
	        WitnessValidation::StructurallyComplete)
		return false;
	return same_real_candidate(
		result.candidate, result.witness.untrusted_candidate());
}

static InstructionTransactionResult execute_real_mode_bootstrap(
	const InstructionFetchRequest &request,
	const GuestDataMmuCpuSnapshot &first,
	bool expect_v0228,
	GuestIsiLiveOutcomeStatus *out_status,
	GuestIsiLiveRejectCause *out_reject)
{
	const InstructionTransactionResult result =
		guest_instruction_mmu_execute_live(request);
	*out_status = GuestIsiLiveOutcomeStatus::TransactionFatal;
	*out_reject = GuestIsiLiveRejectCause::None;
	if (result.status == InstructionTransactionStatus::Completed) {
		if (!valid_real_mode_completed(request, first, result)) {
			*out_status = GuestIsiLiveOutcomeStatus::PostTransactionFatal;
			*out_reject = GuestIsiLiveRejectCause::ResultInvalid;
			return result;
		}
		GuestDataMmuCpuSnapshot final_cpu;
		*out_status = GuestIsiLiveOutcomeStatus::PostTransactionFatal;
		/* A VM shadow can authenticate this lane after cold initialization, when
		 * no explicit diagnostic intent was requested.  Recheck the same live
		 * sealed authority (and same ROM family) that admitted the transaction,
		 * otherwise a completed real-mode fetch is falsely fatal solely because
		 * activation was organic, and a mid-transaction family flip still fails closed. */
		const bool identity_ok = expect_v0228
			? (!RomCompatIsV0227() && RomCompatIsV0228())
			: RomCompatIsV0227();
		if (!guest_isi_live_route_enabled() || !identity_ok) {
			*out_reject = GuestIsiLiveRejectCause::UnsupportedRuntime;
			return result;
		}
		if (!guest_data_mmu_live_capture_cpu_snapshot(&final_cpu)) {
			*out_reject = GuestIsiLiveRejectCause::SnapshotUnavailable;
			return result;
		}
		if (!same_architectural_snapshot(first, final_cpu)) {
			*out_reject = GuestIsiLiveRejectCause::SnapshotChanged;
			return result;
		}
		*out_status = GuestIsiLiveOutcomeStatus::Completed;
		*out_reject = GuestIsiLiveRejectCause::None;
		return result;
	}
	if (result.status == InstructionTransactionStatus::Rejected)
		*out_status = GuestIsiLiveOutcomeStatus::TransactionRejected;
	else if (result.status == InstructionTransactionStatus::ArchitecturalFault) {
		*out_status = GuestIsiLiveOutcomeStatus::PostTransactionFatal;
		*out_reject = GuestIsiLiveRejectCause::ResultInvalid;
	}
	return result;
}

static bool map_fault_cause(
	InstructionFaultCause fault, ExcInstructionStorageCause *out_cause)
{
	if (!out_cause)
		return false;
	switch (fault) {
	case InstructionFaultCause::TranslationMiss:
		*out_cause = EXC_ISI_TRANSLATION_MISS;
		return true;
	case InstructionFaultCause::NoExecute:
		*out_cause = EXC_ISI_NO_EXECUTE;
		return true;
	case InstructionFaultCause::DirectStore:
		*out_cause = EXC_ISI_UNSUPPORTED_DIRECT_STORE;
		return true;
	case InstructionFaultCause::Guarded:
		*out_cause = EXC_ISI_GUARDED;
		return true;
	case InstructionFaultCause::Protection:
		*out_cause = EXC_ISI_PROTECTION;
		return true;
	case InstructionFaultCause::None:
		return false;
	}
	return false;
}

static GuestIsiLiveRejectCause prepare_fault(
	const GuestIsiLivePreflight &preflight,
	const InstructionFetchRequest &request,
	const InstructionTransactionResult &result,
	PreparedFields *out_fields)
{
	if (!out_fields)
		return GuestIsiLiveRejectCause::FaultInvalid;
	*out_fields = PreparedFields();
	if (result.status != InstructionTransactionStatus::ArchitecturalFault ||
	    result.reject != InstructionRejectCause::None ||
	    result.fault_ea != request.source.bits() ||
	    result.fault == InstructionFaultCause::None ||
	    result.opcode != 0 || result.candidate_present ||
	    result.witness.state() != WitnessState::Unresolved ||
	    result.witness.source() != request.source ||
	    result.witness.untrusted_candidate_present() ||
	    result.witness.structural_validation() != WitnessValidation::NoEvidence)
		return GuestIsiLiveRejectCause::FaultInvalid;

	ExcInstructionStorageCause cause = EXC_ISI_TRANSLATION_MISS;
	if (!map_fault_cause(result.fault, &cause))
		return GuestIsiLiveRejectCause::FaultInvalid;

	uint32_t composed_srr1 = 0;
	if (!ExcInstructionStorageSyndrome(
	        cause, preflight.cpu.state.msr, &composed_srr1))
		return GuestIsiLiveRejectCause::FaultInvalid;

	/* Revalidate after the real canonical result. Protection or Guarded may
	 * already have set PTE R, so every later failure is fatal. */
	const GuestIsiLiveRejectCause current = preflight_current(preflight);
	if (current != GuestIsiLiveRejectCause::None)
		return current;

	/* preflight_current() above has just proved this row is still the live
	 * one, so the captured pointer is the authority here. */
	const IsiHandlerRecipe *recipe = preflight.recipe;
	if (recipe == NULL)
		return GuestIsiLiveRejectCause::UnsupportedRuntime;
	ExcEntryTable table = {};
	table.instruction_storage_entry = recipe->handler_pa;
	const ExcTransition transition = ExcEnter(
		preflight.cpu.pc, preflight.cpu.state.msr,
		EXC_INSTRUCTION_STORAGE, &table);
	if (transition.pc != recipe->handler_pa ||
	    transition.pc == EXC_PC_UNRESOLVED ||
	    transition.srr0 != preflight.cpu.pc ||
	    transition.srr1 !=
	        (preflight.cpu.state.msr & EXC_SRR1_KEEP_MASK))
		return GuestIsiLiveRejectCause::HandlerInvalid;

	PreparedFields fields;
	fields.sprg1 = preflight.cpu.gpr1;
	fields.sprg2 = preflight.cpu.link_register;
	fields.srr0 = transition.srr0;
	fields.srr1 = composed_srr1;
	fields.msr = transition.msr;
	fields.handler_pc = transition.pc;
	*out_fields = fields;
	return GuestIsiLiveRejectCause::None;
}

/* Foreign realm (guest_vec_route.h).  Physical stub words and the foreign table slot
 * are captured as RAM-word receipts so the post-transaction revalidation can prove they
 * did not change, exactly as the kernel lane revalidates its vector and prefix. */
struct ForeignStubReceipts {
	ForeignStubReceipts() : n(0), overflow(false) {}
	GuestDataMmuBe32RamWordReceipt word[16];
	unsigned n;
	bool overflow;
};

static bool foreign_stub_read(uint32_t pa, uint32_t *out, void *ctx)
{
	ForeignStubReceipts *r = static_cast<ForeignStubReceipts *>(ctx);
	if (!r || r->n >= 16u) {
		if (r) r->overflow = true;
		return false;
	}
	GuestDataMmuBe32RamWordReceipt receipt;
	if (!guest_data_mmu_live_capture_be32_ram_word(pa, &receipt) || receipt.pa() != pa)
		return false;
	r->word[r->n++] = receipt;
	*out = receipt.value();
	return true;
}

static bool foreign_receipts_current(const ForeignStubReceipts &r)
{
	if (r.overflow)
		return false;
	for (unsigned i = 0; i < r.n; ++i)
		if (!guest_data_mmu_live_be32_ram_word_current(&r.word[i]))
			return false;
	return true;
}

/* The ISI transaction's architectural parts (translation, cause, SRR1 syndrome) are the
 * same as prepare_fault's; only the NanoKernel route authentication is replaced by the
 * physical-stub check.  The plan enters physical 0x400 and saves nothing. */
static GuestIsiLiveRejectCause prepare_foreign_fault(
	const GuestDataMmuCpuSnapshot &first,
	const InstructionFetchRequest &request,
	const InstructionTransactionResult &result,
	PreparedFields *out_fields)
{
	if (!out_fields)
		return GuestIsiLiveRejectCause::FaultInvalid;
	*out_fields = PreparedFields();
	if (result.status != InstructionTransactionStatus::ArchitecturalFault ||
	    result.reject != InstructionRejectCause::None ||
	    result.fault_ea != request.source.bits() ||
	    result.fault == InstructionFaultCause::None ||
	    result.opcode != 0 || result.candidate_present ||
	    result.witness.state() != WitnessState::Unresolved ||
	    result.witness.source() != request.source ||
	    result.witness.untrusted_candidate_present() ||
	    result.witness.structural_validation() != WitnessValidation::NoEvidence)
		return GuestIsiLiveRejectCause::FaultInvalid;
	ExcInstructionStorageCause cause = EXC_ISI_TRANSLATION_MISS;
	if (!map_fault_cause(result.fault, &cause))
		return GuestIsiLiveRejectCause::FaultInvalid;
	uint32_t composed_srr1 = 0;
	if (!ExcInstructionStorageSyndrome(cause, first.state.msr, &composed_srr1))
		return GuestIsiLiveRejectCause::FaultInvalid;

	ForeignStubReceipts receipts;
	const ns_guest_vec::Check c = ns_guest_vec::check(
		ns_guest_vec::kIsi, first.state.msr, first.sprg3, foreign_stub_read, &receipts);
	if (c.refusal != ns_guest_vec::Refusal::None) {
		ns_guest_vec::note_refused(ns_guest_vec::kIsi, first.pc, first.state.msr,
		                           first.sprg0, first.sprg3, c, "isi");
		return GuestIsiLiveRejectCause::GuestVectorRefused;
	}
	ExcEntryTable table = {};
	table.instruction_storage_entry = c.vector_pa;
	const ExcTransition transition = ExcEnter(
		first.pc, first.state.msr, EXC_INSTRUCTION_STORAGE, &table);
	if (transition.pc != c.vector_pa || transition.srr0 != first.pc)
		return GuestIsiLiveRejectCause::FaultInvalid;

	/* Revalidate after the real canonical result, as the kernel lane does: the stub,
	 * the slot, the CPU snapshot and the realm must all be unchanged. */
	GuestDataMmuCpuSnapshot now;
	if (!foreign_receipts_current(receipts))
		return GuestIsiLiveRejectCause::GuestVectorRefused;
	if (!guest_isi_live_route_live())
		return GuestIsiLiveRejectCause::UnsupportedRuntime;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&now))
		return GuestIsiLiveRejectCause::SnapshotUnavailable;
	if (!same_architectural_snapshot(first, now) ||
	    ns_guest_vec::classify(now.state.sdr1, now.sprg0) != ns_guest_vec::Realm::Foreign)
		return GuestIsiLiveRejectCause::SnapshotChanged;

	ns_guest_vec::note_routed(ns_guest_vec::kIsi, first.pc, transition.srr0,
	                          first.state.msr, first.sprg0, first.sprg3, c);
	PreparedFields fields;
	fields.srr0 = transition.srr0;
	fields.srr1 = composed_srr1;
	fields.msr = transition.msr;
	fields.handler_pc = transition.pc;
	*out_fields = fields;
	return GuestIsiLiveRejectCause::None;
}

} // anonymous namespace

GuestIsiLiveOutcome guest_isi_live_execute(
	const InstructionFetchRequest &request)
{
	const InstructionTransactionResult no_result;
	const GuestIsiLiveDeliveryPlan no_plan;
	if (!guest_isi_live_route_live())
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::PreflightRejected,
			GuestIsiLiveRejectCause::UnsupportedRuntime,
			false, no_result, no_plan);

	GuestDataMmuCpuSnapshot first;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&first) ||
	    first.owner_cookie == 0 || first.scope_serial == 0)
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::PreflightRejected,
			GuestIsiLiveRejectCause::SnapshotUnavailable,
			false, no_result, no_plan);
	if (!request_matches_cpu(request, first))
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::PreflightRejected,
			GuestIsiLiveRejectCause::RequestMismatch,
			false, no_result, no_plan);

	/* An actual IR-clear fetch resolves EA==PA before BAT/SR/HTAB, so it cannot
	 * produce an ISI or a PTE-R side effect and does not need an exception-table
	 * preflight merely to complete. Accept only the canonical live facade's
	 * authenticated real identity result; lexical test authority deliberately
	 * remains on the full synthetic-vector preflight path. */
	if ((first.state.msr & 0x20u) == 0) {
		const bool bootstrap_v27 = RomCompatIsV0227();
		const bool bootstrap_v28 = !bootstrap_v27 && RomCompatIsV0228();
		if (bootstrap_v27 || bootstrap_v28) {
			GuestIsiLiveOutcomeStatus status = GuestIsiLiveOutcomeStatus::Invalid;
			GuestIsiLiveRejectCause bootstrap_reject =
				GuestIsiLiveRejectCause::None;
			const InstructionTransactionResult result =
				execute_real_mode_bootstrap(
					request, first, bootstrap_v28, &status,
					&bootstrap_reject);
			return GuestIsiLiveOutcome(
				status, bootstrap_reject, true, result, no_plan);
		}
	}

	/* Execute the canonical fetch before consulting exception-delivery state.
	 * A successful fetch needs no vector and must remain valid in transient NK
	 * contexts (notably the mem-retry table).  Only a genuine architectural
	 * fault earns the more restrictive ISI preflight below. */
	const InstructionTransactionResult result =
		guest_instruction_mmu_execute_live(request);
	GuestIsiLiveRejectCause reject = GuestIsiLiveRejectCause::None;
	switch (result.status) {
	case InstructionTransactionStatus::Completed: {
		if (!valid_completed_result(request, first, result))
			return GuestIsiLiveOutcome(
				GuestIsiLiveOutcomeStatus::PostTransactionFatal,
				GuestIsiLiveRejectCause::ResultInvalid,
				true, result, no_plan);
		GuestDataMmuCpuSnapshot now;
		if (!guest_data_mmu_live_capture_cpu_snapshot(&now) ||
		    !same_architectural_snapshot(first, now))
			return GuestIsiLiveOutcome(
				GuestIsiLiveOutcomeStatus::PostTransactionFatal,
				GuestIsiLiveRejectCause::SnapshotChanged,
				true, result, no_plan);
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::Completed,
			GuestIsiLiveRejectCause::None, true, result, no_plan);
	}
	case InstructionTransactionStatus::ArchitecturalFault: {
		/* Realm first (guest_vec_route.h), before any NanoKernel route validation:
		 * a foreign supervisor's fault enters physical 0x400 and its own stub. */
		if (ns_guest_vec::foreign_route(first.state.sdr1, first.sprg0)) {
			PreparedFields fields;
			reject = prepare_foreign_fault(first, request, result, &fields);
			if (reject != GuestIsiLiveRejectCause::None)
				return GuestIsiLiveOutcome(
					GuestIsiLiveOutcomeStatus::PostTransactionFatal, reject,
					true, result, no_plan);
			const GuestIsiLiveDeliveryPlan plan(
				0u, 0u, fields.srr0, fields.srr1, fields.msr,
				fields.handler_pc, true);
			return GuestIsiLiveOutcome(
				GuestIsiLiveOutcomeStatus::FaultPrepared,
				GuestIsiLiveRejectCause::None, true, result, plan);
		}
		GuestIsiLivePreflight preflight;
		reject = capture_preflight(first, &preflight);
		if (reject != GuestIsiLiveRejectCause::None)
			return GuestIsiLiveOutcome(
				GuestIsiLiveOutcomeStatus::PostTransactionFatal, reject,
				true, result, no_plan);
		PreparedFields fields;
		reject = prepare_fault(preflight, request, result, &fields);
		if (reject != GuestIsiLiveRejectCause::None)
			return GuestIsiLiveOutcome(
				GuestIsiLiveOutcomeStatus::PostTransactionFatal, reject,
				true, result, no_plan);
		const GuestIsiLiveDeliveryPlan plan(
			fields.sprg1, fields.sprg2, fields.srr0, fields.srr1,
			fields.msr, fields.handler_pc);
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::FaultPrepared,
			GuestIsiLiveRejectCause::None, true, result, plan);
	}
	case InstructionTransactionStatus::Rejected:
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::TransactionRejected,
			GuestIsiLiveRejectCause::None, true, result, no_plan);
	case InstructionTransactionStatus::Fatal:
	case InstructionTransactionStatus::Invalid:
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::TransactionFatal,
			GuestIsiLiveRejectCause::None, true, result, no_plan);
	}
	return GuestIsiLiveOutcome(
		GuestIsiLiveOutcomeStatus::TransactionFatal,
		GuestIsiLiveRejectCause::None, true, result, no_plan);
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep
