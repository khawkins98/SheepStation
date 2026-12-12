/*
 * Private exact-v02.27/v02.28 live DSI preflight and delivery-plan staging.
 *
 * The architectural model is two-phase: first authenticate the NanoKernel's
 * current exception-delivery realm from actual CPU and physical authority;
 * only then may the canonical Effective data transaction run.  If that real
 * transaction reports an architectural fault, revalidate the same authority
 * and compose the register values the instruction glue will later apply.
 * This file performs no CPU-state mutation.
 */
#include "guest_dsi_live.h"
#include "nk_kdp_identity.h"
#include "guest_vec_route.h"
#include "core99_native_execution_live.hpp"
#include <cstdio>
#include <cstdlib>
#include "guest_data_mmu_live_platform.h"
#include "guest_data_mmu_live.hpp"
#include "opcode_test_authority.h"
#include "exc_core.h"
#include "nk_v0224_mmu_auth.h"

/* rom_patches.h imports the emulator's legacy uint aliases and a broad patch
 * surface that this private kpx component must not depend on. Consume only the
 * sealed post-commit identity query's exact production symbol. */
extern bool RomCompatIsV0227(void);
extern bool RomCompatIsV0228(void);
extern bool RomCompatIsV0224(void);

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace newsheep {
namespace nkdr {
namespace internal {

/* LOAD-BEARING ROM ALLOWLIST -- its failure mode reads like a VM defect and is not one.
 *
 * WHAT IT GATES: the live guest-DSI preflight/delivery route below.  Callers reach it only
 * through the canonical DR=1 data path, which production arms via
 * NsPpcCanonicalDataAuthority() (ppc_memory_realm.h) = `shadow_published || arena`.
 *
 * WHEN THAT PATH IS REACHABLE: mostly post-publish -- after `[NW-VM-SHADOW] INSTALLED`.  So
 * "ROM X boots" and "ROM X aborts here" can both be true of the same ROM; they are different
 * PAIRINGS, not a contradiction.  This exact confusion cost #1165 and at least three lanes a
 * day (2026-09-02).  ⚠ EXCEPTION (measured 2026-10-02, #2288): ppc_data_needs_canonical_dr1()'s
 * `native_vector_site` admits the two native copy vectors (500f50f4 lvx, 500f5108 stvx) BEFORE
 * publication, so a guest-authored VM-OFF boot does reach this route at those two sites.  There
 * the handler-identity check failed: the NK table named 00f132c0, but physical RAM at 00f132c0
 * did not hold the recipe's handler prefix.  The [GUEST-DSI-HANDLER] line names the word.
 *
 * WHAT THE REFUSAL LOOKS LIKE (verbatim, from ppc-execute.cpp; an unconditional abort(), OURS,
 * not a guest fault):
 *
 *   [GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 width=2 msr=... status=1
 *                    reject=1 hasResult=0 hasPlan=0 txnStatus=0 txnReject=0 txnFault=0
 *
 * DECODE THE TRAILING FIELDS BEFORE THEORISING ABOUT THE ADDRESS (guest_dsi_live.h):
 *   status=1  = GuestDsiLiveOutcomeStatus::PreflightRejected -- declined before doing anything
 *   reject=1  = GuestDsiLiveRejectCause::UnsupportedRuntime  -- i.e. THIS allowlist said no
 *   hasResult=0 / hasPlan=0 = THE MMU NEVER WALKED THE ADDRESS.  The `ea` is not evidence
 *                             about that EA; nothing translated it.
 *
 * NS_GUEST_DATA_MMU IS INERT FOR PRODUCTION ARMING.  It is read only by
 * guest_dsi_live_route_enabled() below, and in ppc_data_needs_canonical_dr1() that predicate
 * gates ONLY the lexical opcode-test lease -- production_active is ORed in and never consults
 * it.  Measured: NS_GUEST_DATA_MMU=0 produces a byte-identical abort.  Do not "turn the route
 * off" with it.
 *
 * WHAT CHANGED (#1165, 2026-09-04): the allowlist is no longer a bare family key.  It is now
 * the presence of a MEASURED per-family handler row (guest_dsi_live_active_recipe() below), and
 * a v02.24 row exists.  v02.24 is admitted only when the DEFAULT-OFF operator gate
 * NS_M18_V0224_MMU_AUTH is armed, which prints `[V0224-MMU-AUTH] route=dsi gate=…`; the
 * v02.27/v02.28 path is unchanged.  With the gate unset, everything above still holds verbatim.
 *
 * Matrix, receipts and the reporting rule: docs/newworld-boot/BOOT-PAIRING-MATRIX.md.
 * v02.24 recon: docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md.
 */
/* THE FAMILY ROWS.  What the old `RomCompatIsV0227() || RomCompatIsV0228()`
 * allowlist actually protected was not a behaviour and not a table layout: it
 * was the two ABSOLUTE handler physical addresses below.  Everything else in
 * this file's contract -- KDP = (SDR1&0xffff0000)-0x2000, SPRG0 == KDP,
 * table_offset = SPRG3-KDP in {0x360,0x420,0x4e0}, the vector word at
 * SPRG3+0x0c, the writable EWA span, and the four-word handler prologue -- is
 * read from the live guest and revalidated on every pass.  Only the PA a given
 * ROM build links its NanoKernel DSI handlers at is static, so only that needs
 * a per-family row.  Naming that explicitly is the point of this table: the
 * allowlist was never a statement that v02.24 behaves differently.
 *
 * MEASURED, not derived.  All rows were located by signature in the DECODED
 * image each ROM produces (NS_DUMP_ROM), by searching for the prologue words
 * and verifying the NK vector-table initializer rather than by applying an
 * offset delta:
 *
 *   route                v02.27 decoded  v02.28 decoded  v02.24 decoded
 *   DSI system handler   0x003132c0      0x003132c0      0x003132a0 (-0x20)
 *   DSI mem-retry        0x003135a0      0x003135a0      0x003135c0 (+0x20)
 *
 * The v02.24 deltas have OPPOSITE SIGNS, so no uniform image shift exists and
 * an assumed one would have mis-pointed the mem-retry row by 0x40.  v02.24's
 * bodies are also not identical -- its system handler inserts an extra
 * `rlwimi. r16,r16,12,0,0` after `lwz r1,-4(r1)`, and its mem-retry handler
 * omits a `mfcr r8` -- while the first four words, the ones this file checks,
 * are the same in all three.  v02.28's decoded NK [0x300000..0x30d000) and
 * [0x310900..0x316854) (low stubs, vector-table init at 0x311580/0x3116a8/
 * 0x3116f0, and both DSI handlers) compare byte-for-byte identical to v02.27.
 * Guest physical = decoded offset + TrampolineRomVirt() (0x00c00000 on this
 * rig), which is how 0x003132c0 becomes 0x00f132c0.
 *
 * The word arrays are deliberately NOT shared between rows even though they
 * compare equal today: each row is an independent measurement of its own ROM,
 * and a shared array would let one family's drift silently redefine the
 * other's contract.  (Same rule as nw_vm_page_coord_recipe.h.)
 *
 * Recon and receipts: docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md.
 */
static const unsigned kHandlerPrefixWords = 4;

struct DsiHandlerRecipe {
	const char *family_name;
	uint32_t system_handler_pa;
	uint32_t mem_retry_handler_pa;
	const uint32_t *system_prefix;    /* kHandlerPrefixWords */
	const uint32_t *mem_retry_prefix; /* kHandlerPrefixWords */
};

/* v02.27 -- the constants this file shipped with before the table existed.
 * Exact decoded v02.27 source, container MD5 66210b4f71df8a580eb175f52b9d0f88,
 * `[S2B-ROM-ADMITTED] family=v02.27 header=ec86128e`, decoded-sha256
 * 0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8.
 * At static 503132c0 the words disassemble as mfspr r1,SPRG0; stmw
 * r2,8(r1); mfspr r11,SPRG1; stw r0,0(r1). At static 503135a0 they
 * disassemble as mfspr r1,SPRG0; mfdsisr r31; mfdar r27; andis.
 * r28,r31,0xc030. Checking the code prefix as well as the vector value
 * prevents a writable table slot from blessing unrelated low-RAM code. */
static const uint32_t kSystemHandlerPrefixV0227[kHandlerPrefixWords] = {
	0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u
};
static const uint32_t kMemRetryHandlerPrefixV0227[kHandlerPrefixWords] = {
	0x7c3042a6u, 0x7ff202a6u, 0x7f7302a6u, 0x77fcc030u
};

/* v02.28 -- independently measured in the decoded "Mac OS ROM 9.2.2 Universal"
 * image (#2871).  Container MD5 d69b40cf8fe0fa00c98c75dd41e888d4, admitted as
 * `[S2B-ROM-ADMITTED] family=v02.28 header=ecc6f29a`, decoded-sha256
 * 7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7.  Both
 * handler PAs (0x00f132c0 system/alt, 0x00f135a0 mem-retry), low DSI stub
 * (0x00f00308), NK vector-table initializer (0x311580/0x3116a8/0x3116f0), and
 * full handler bodies match v02.27 byte-for-byte; kept as an independent row
 * so v02.28 no longer rides v02.27's recipe. */
static const uint32_t kSystemHandlerPrefixV0228[kHandlerPrefixWords] = {
	0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u
};
static const uint32_t kMemRetryHandlerPrefixV0228[kHandlerPrefixWords] = {
	0x7c3042a6u, 0x7ff202a6u, 0x7f7302a6u, 0x77fcc030u
};

/* v02.24 -- independently measured in the decoded "Mac OS ROM 8.4" image, the
 * ROM the 9.2.1 boot medium's own System Folder carries.  Decoded SHA-256
 * 8f38dceae5a81e307995ef33f9cfa435661eac5b13b6c9b5797a5d9f75880496,
 * container MD5 f97d43821fea307578697a64b1705f8b, admitted as
 * `[S2B-ROM-ADMITTED] family=v02.24 header=ed26a1ef`. */
static const uint32_t kSystemHandlerPrefixV0224[kHandlerPrefixWords] = {
	0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u
};
static const uint32_t kMemRetryHandlerPrefixV0224[kHandlerPrefixWords] = {
	0x7c3042a6u, 0x7ff202a6u, 0x7f7302a6u, 0x77fcc030u
};

static const DsiHandlerRecipe kDsiRecipeV0227 = {
	"v02.27", 0x00f132c0u, 0x00f135a0u,
	kSystemHandlerPrefixV0227, kMemRetryHandlerPrefixV0227
};
static const DsiHandlerRecipe kDsiRecipeV0228 = {
	"v02.28", 0x00f132c0u, 0x00f135a0u,
	kSystemHandlerPrefixV0228, kMemRetryHandlerPrefixV0228
};
static const DsiHandlerRecipe kDsiRecipeV0224 = {
	"v02.24", 0x00f132a0u, 0x00f135c0u,
	kSystemHandlerPrefixV0224, kMemRetryHandlerPrefixV0224
};

/* The single authority.  A NULL return means REFUSE THE ROUTE; it must never
 * be read as "use the last known good recipe".  Each admitted family returns
 * its own measured row pointer so a mid-preflight family flip is caught by
 * pointer inequality.  The lexical test lease maps to the v02.27 row, which
 * is the image its fixtures were built against. */
static const DsiHandlerRecipe *guest_dsi_live_active_recipe(void)
{
	if (RomCompatIsV0227() ||
	    ns_opcode_test_v0227_data_mmu_scope_active())
		return &kDsiRecipeV0227;
	if (RomCompatIsV0228())
		return &kDsiRecipeV0228;
	/* Order matters: ask the sealed identity FIRST, so a boot on any other
	 * ROM never emits the gate receipt and cannot be misread as "the gate
	 * was consulted and said no" when the family simply was not v02.24. */
	if (RomCompatIsV0224() && NkV0224MmuAuthArmed("dsi"))
		return &kDsiRecipeV0224;
	return NULL;
}

bool guest_dsi_live_route_authorized(void)
{
	return guest_dsi_live_active_recipe() != NULL;
}

bool guest_dsi_live_route_enabled(void)
{
	/* Cache only user intent.  Runtime authority is intentionally re-read: the
	 * real ROM contract commits after startup, while the test lease is lexical. */
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_GUEST_DATA_MMU");
		requested = value && *value && strcmp(value, "0") != 0 ? 1 : 0;
	}
	return requested != 0 && guest_dsi_live_route_authorized();
}

namespace {

static const uint32_t kDsiSlotOffset = 0x0cu;
static const uint32_t kSystemTableOffset = 0x360u;
static const uint32_t kAlternateTableOffset = 0x420u;
static const uint32_t kMemRetryTableOffset = 0x4e0u;
static const uint32_t kEwaBefore = 0x20u;
static const uint32_t kEwaLength = 0xa0u;

struct GuestDsiLivePreflight {
	GuestDsiLivePreflight()
		: cpu(), recipe(0), foreign(false), kdp(0), table_offset(0),
		  handler_pa(0), ewa(), vector()
	{
	}

	GuestDataMmuCpuSnapshot cpu;
	const DsiHandlerRecipe *recipe;
	/* Foreign realm (guest_vec_route.h): only cpu and recipe are captured; no KDP,
	 * table, EWA or handler receipt applies to a foreign supervisor. */
	bool foreign;
	uint32_t kdp;
	uint32_t table_offset;
	uint32_t handler_pa;
	GuestDataMmuWritableRamSpanReceipt ewa;
	GuestDataMmuBe32RamWordReceipt vector;
	GuestDataMmuBe32RamWordReceipt prefix[kHandlerPrefixWords];
};

struct PreparedFields {
	PreparedFields()
		: dsisr(0), dar(0), sprg1(0), sprg2(0), srr0(0), srr1(0),
		  msr(0), handler_pc(0) {}
	uint32_t dsisr;
	uint32_t dar;
	uint32_t sprg1;
	uint32_t sprg2;
	uint32_t srr0;
	uint32_t srr1;
	uint32_t msr;
	uint32_t handler_pc;
};

/* Resolve the vector table the guest selected (SPRG3-KDP) to the handler the
 * ACTIVE family row pins for it.  Re-reading the row here rather than caching
 * it in the preflight is deliberate: the revalidation passes must see the same
 * authority the capture saw, and a row that has become unavailable must fail
 * the route rather than silently reuse a captured pointer. */
/* The row is a PARAMETER, not a fresh query.  The number and placement of
 * sealed-identity queries per preflight is itself part of this file's
 * contract -- a mid-preflight revocation must be caught at a specific point --
 * so resolving the row must not add queries.  Each caller derives the row
 * exactly where the pre-#1165 code called guest_dsi_live_route_authorized(). */
/* #2288: HandlerInvalid used to reach the caller's FATAL as a bare reject code.
 * Say which handler word disagreed, once per process, so the next reader can
 * tell "a different NK exception table is live" (table_offset / handler_pa)
 * from "the expected handler's code changed" (word index, got vs expected).
 * Printed only on the rejecting path, which production turns into an abort. */
static void handler_invalid_note(const char *where, uint32_t table_offset,
	                             uint32_t handler_pa, unsigned word,
	                             uint32_t got, uint32_t expected)
{
	static bool printed = false;
	if (printed)
		return;
	printed = true;
	fprintf(stderr, "[GUEST-DSI-HANDLER] invalid at=%s table_offset=%08x "
	        "handler_pa=%08x word=%u got=%08x expected=%08x (#2288)\n",
	        where, table_offset, handler_pa, word, got, expected);
	fflush(stderr);
}

static bool table_handler(const DsiHandlerRecipe *recipe,
	                      uint32_t table_offset, uint32_t *handler_pa,
	                      const uint32_t **handler_prefix)
{
	if (!handler_pa || !handler_prefix || !recipe)
		return false;
	if (table_offset == kSystemTableOffset ||
	    table_offset == kAlternateTableOffset) {
		*handler_pa = recipe->system_handler_pa;
		*handler_prefix = recipe->system_prefix;
		return true;
	}
	if (table_offset == kMemRetryTableOffset) {
		*handler_pa = recipe->mem_retry_handler_pa;
		*handler_prefix = recipe->mem_retry_prefix;
		return true;
	}
	return false;
}

static GuestDsiLiveRejectCause preflight_receipts_current(
	const GuestDsiLivePreflight &preflight)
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
	    preflight.cpu.sprg3 > UINT32_MAX - kDsiSlotOffset)
		return GuestDsiLiveRejectCause::RouteInvalid;
	if (preflight.ewa.pa() != preflight.cpu.sprg0 - kEwaBefore ||
	    preflight.ewa.length() != kEwaLength)
		return GuestDsiLiveRejectCause::GeometryInvalid;
	if (!guest_data_mmu_live_writable_ram_span_current(&preflight.ewa))
		return GuestDsiLiveRejectCause::GeometryInvalid;
	if (!guest_data_mmu_live_be32_ram_word_current(&preflight.vector) ||
	    preflight.vector.pa() != preflight.cpu.sprg3 + kDsiSlotOffset ||
	    preflight.vector.value() != preflight.handler_pa)
		return GuestDsiLiveRejectCause::VectorInvalid;
	const uint32_t *expected = 0;
	uint32_t expected_handler = 0;
	if (!table_handler(preflight.recipe, preflight.table_offset,
	                   &expected_handler, &expected) ||
	    expected_handler != preflight.handler_pa)
		return GuestDsiLiveRejectCause::RouteInvalid;
	for (unsigned i = 0; i < kHandlerPrefixWords; ++i) {
		if (!guest_data_mmu_live_be32_ram_word_current(
		        &preflight.prefix[i]) ||
		    preflight.prefix[i].pa() != preflight.handler_pa + i * 4u ||
		    preflight.prefix[i].value() != expected[i]) {
			handler_invalid_note("revalidate", preflight.table_offset,
			                     preflight.handler_pa, i,
			                     preflight.prefix[i].value(), expected[i]);
			return GuestDsiLiveRejectCause::HandlerInvalid;
		}
	}
	return GuestDsiLiveRejectCause::None;
}

static GuestDsiLiveRejectCause capture_preflight(
	GuestDsiLivePreflight *out_preflight)
{
	if (!out_preflight)
		return GuestDsiLiveRejectCause::RouteInvalid;
	*out_preflight = GuestDsiLivePreflight();
	const DsiHandlerRecipe *recipe = guest_dsi_live_active_recipe();
	if (!recipe)
		return GuestDsiLiveRejectCause::UnsupportedRuntime;

	GuestDataMmuCpuSnapshot first;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&first) ||
	    first.owner_cookie == 0 || first.scope_serial == 0)
		return GuestDsiLiveRejectCause::SnapshotUnavailable;

	/* Realm first (guest_vec_route.h), BEFORE the NanoKernel route validation below
	 * (which runs before the data transaction): a foreign supervisor's access must not
	 * be refused for lacking a kernel exception realm.  Its fault, if any, is checked
	 * against the physical 0x300 stub at prepare time. */
	if (ns_guest_vec::foreign_route(first.state.sdr1, first.sprg0)) {
		GuestDsiLivePreflight captured;
		captured.cpu = first;
		captured.recipe = recipe;
		captured.foreign = true;
		if (guest_dsi_live_active_recipe() != recipe)
			return GuestDsiLiveRejectCause::UnsupportedRuntime;
		GuestDataMmuCpuSnapshot final_cpu;
		if (!guest_data_mmu_live_capture_cpu_snapshot(&final_cpu))
			return GuestDsiLiveRejectCause::SnapshotUnavailable;
		if (!first.same_exception_delivery_state(final_cpu))
			return GuestDsiLiveRejectCause::SnapshotChanged;
		*out_preflight = captured;
		return GuestDsiLiveRejectCause::None;
	}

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
		return GuestDsiLiveRejectCause::RouteInvalid;
	if (first.sprg0 != kdp || first.sprg0 < kEwaBefore ||
	    first.sprg0 > UINT32_MAX - (kEwaLength - kEwaBefore - 1u))
		return GuestDsiLiveRejectCause::RouteInvalid;
	if (first.sprg3 < kdp)
		return GuestDsiLiveRejectCause::RouteInvalid;
	const uint32_t table_offset = first.sprg3 - kdp;
	uint32_t handler_pa = 0;
	const uint32_t *handler_prefix = 0;
	if (!table_handler(recipe, table_offset, &handler_pa, &handler_prefix) ||
	    first.sprg3 > UINT32_MAX - kDsiSlotOffset)
		return GuestDsiLiveRejectCause::RouteInvalid;

	GuestDsiLivePreflight captured;
	captured.cpu = first;
	captured.recipe = recipe;
	captured.kdp = kdp;
	captured.table_offset = table_offset;
	captured.handler_pa = handler_pa;
	if (!guest_data_mmu_live_capture_writable_ram_span(
	        first.sprg0 - kEwaBefore, kEwaLength, &captured.ewa) ||
	    captured.ewa.pa() != first.sprg0 - kEwaBefore ||
	    captured.ewa.length() != kEwaLength)
		return GuestDsiLiveRejectCause::GeometryInvalid;
	if (!guest_data_mmu_live_capture_be32_ram_word(
	        first.sprg3 + kDsiSlotOffset, &captured.vector) ||
	    captured.vector.pa() != first.sprg3 + kDsiSlotOffset ||
	    captured.vector.value() != handler_pa)
		return GuestDsiLiveRejectCause::VectorInvalid;
	for (unsigned i = 0; i < kHandlerPrefixWords; ++i) {
		if (!guest_data_mmu_live_capture_be32_ram_word(
		        handler_pa + i * 4u, &captured.prefix[i]) ||
		    captured.prefix[i].pa() != handler_pa + i * 4u ||
		    captured.prefix[i].value() != handler_prefix[i]) {
			handler_invalid_note("capture", table_offset, handler_pa, i,
			                     captured.prefix[i].value(), handler_prefix[i]);
			return GuestDsiLiveRejectCause::HandlerInvalid;
		}
	}

	/* Revalidate every physical receipt before the final CPU capture. The final
	 * capture is deliberately last: a nested execution that restores identical
	 * registers still changes scope_serial and invalidates this preflight. */
	GuestDsiLiveRejectCause current = preflight_receipts_current(captured);
	if (current != GuestDsiLiveRejectCause::None)
		return current;
	/* Same single identity query as before, but it must also prove the row did
	 * not CHANGE: an authority that flipped families mid-preflight would
	 * otherwise silently re-point an already-staged handler. */
	if (guest_dsi_live_active_recipe() != recipe)
		return GuestDsiLiveRejectCause::UnsupportedRuntime;
	GuestDataMmuCpuSnapshot final_cpu;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&final_cpu))
		return GuestDsiLiveRejectCause::SnapshotUnavailable;
	if (!first.same_exception_delivery_state(final_cpu))
		return GuestDsiLiveRejectCause::SnapshotChanged;

	/* A matching SPRG0 can identify a relocation before the old KDP is
	 * replaced. Publish only after preflight succeeds and RAM covers the
	 * whole page. The smaller exception workspace omits FlatPageList fields. */
	NsNkKdpIdentity &nk_id = ns_nk_kdp_identity_state();
	if (nk_id.foreign_active && kdp != nk_id.kdp) {
		GuestDataMmuWritableRamSpanReceipt page;
		if (!guest_data_mmu_live_capture_writable_ram_span(kdp, 0x1000u, &page) ||
		    page.pa() != kdp || page.length() != 0x1000u)
			return GuestDsiLiveRejectCause::GeometryInvalid;
		if (ns_nk_identity_reconcile(nk_id, first.state.sdr1, first.sprg0, 0u, 0u))
			ns_nk_identity_receipt(stderr, nk_id, NS_NK_SDR1_RELOCATED_LATE, first.pc,
			                       first.state.sdr1, first.state.sdr1, first.sprg0, 0u,
			                       nk_id.kdp);
	}

	*out_preflight = captured;
	return GuestDsiLiveRejectCause::None;
}

static GuestDsiLiveRejectCause preflight_current(
	const GuestDsiLivePreflight &preflight)
{
	if (preflight.recipe == 0 ||
	    guest_dsi_live_active_recipe() != preflight.recipe)
		return GuestDsiLiveRejectCause::UnsupportedRuntime;
	if (preflight.foreign) {
		GuestDataMmuCpuSnapshot now;
		if (!guest_data_mmu_live_capture_cpu_snapshot(&now))
			return GuestDsiLiveRejectCause::SnapshotUnavailable;
		return preflight.cpu.same_exception_delivery_state(now) &&
		       ns_guest_vec::classify(now.state.sdr1, now.sprg0) ==
		           ns_guest_vec::Realm::Foreign
			? GuestDsiLiveRejectCause::None
			: GuestDsiLiveRejectCause::SnapshotChanged;
	}
	GuestDsiLiveRejectCause current = preflight_receipts_current(preflight);
	if (current != GuestDsiLiveRejectCause::None)
		return current;
	GuestDataMmuCpuSnapshot now;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&now))
		return GuestDsiLiveRejectCause::SnapshotUnavailable;
	return preflight.cpu.same_exception_delivery_state(now)
		? GuestDsiLiveRejectCause::None
		: GuestDsiLiveRejectCause::SnapshotChanged;
}

static bool request_matches_preflight(const DataAccessRequest &request,
	                                  const GuestDsiLivePreflight &preflight)
{
	/* PC joins the caller's decoded request to this execution scope; it does not
	 * select a table or handler. The route remains solely SPRG0/SPRG3/SDR1 plus
	 * exact runtime and physical receipts. */
	return request.fault_pc == preflight.cpu.pc;
}

static bool map_fault_cause(DataFaultCause cause,
	                        ExcDataStorageCause *out_cause)
{
	if (!out_cause)
		return false;
	switch (cause) {
	case DataFaultCause::TranslationMiss:
		*out_cause = EXC_DSI_TRANSLATION_MISS;
		return true;
	case DataFaultCause::Protection:
		*out_cause = EXC_DSI_PROTECTION;
		return true;
	case DataFaultCause::DirectStore:
		*out_cause = EXC_DSI_UNSUPPORTED_DIRECT_STORE;
		return true;
	case DataFaultCause::None:
		return false;
	}
	return false;
}

/* Foreign realm (guest_vec_route.h): stub/slot words as RAM-word receipts, so the
 * post-transaction revalidation proves they did not change (the ISI twin). */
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

/* The DSI's architectural parts (translation, cause, DSISR/DAR) are composed by the
 * caller exactly as for the kernel lane; this replaces only the NanoKernel route with
 * the physical 0x300 stub check, and the plan saves nothing (the stub does). */
static GuestDsiLiveRejectCause prepare_foreign_fault(
	const GuestDsiLivePreflight &preflight,
	const DataTransactionResult &result, uint32_t dsisr,
	PreparedFields *out_fields)
{
	const GuestDataMmuCpuSnapshot &cpu = preflight.cpu;
	ForeignStubReceipts receipts;
	const ns_guest_vec::Check c = ns_guest_vec::check(
		ns_guest_vec::kDsi, cpu.state.msr, cpu.sprg3, foreign_stub_read, &receipts);
	if (c.refusal != ns_guest_vec::Refusal::None) {
		ns_guest_vec::note_refused(ns_guest_vec::kDsi, cpu.pc, cpu.state.msr, cpu.sprg0,
		                           cpu.sprg3, c, "dsi");
		return GuestDsiLiveRejectCause::GuestVectorRefused;
	}
	ExcEntryTable table = {};
	table.data_storage_entry = c.vector_pa;
	const ExcTransition transition = ExcEnter(
		cpu.pc, cpu.state.msr, EXC_DATA_STORAGE, &table);
	if (transition.pc != c.vector_pa)
		return GuestDsiLiveRejectCause::FaultInvalid;
	/* Revalidate after the real MMU result: stub and slot unchanged, CPU snapshot,
	 * recipe authority and realm unchanged (preflight_current's foreign arm). */
	if (receipts.overflow)
		return GuestDsiLiveRejectCause::GuestVectorRefused;
	for (unsigned i = 0; i < receipts.n; ++i)
		if (!guest_data_mmu_live_be32_ram_word_current(&receipts.word[i]))
			return GuestDsiLiveRejectCause::GuestVectorRefused;
	const GuestDsiLiveRejectCause current = preflight_current(preflight);
	if (current != GuestDsiLiveRejectCause::None)
		return current;
	ns_guest_vec::note_routed(ns_guest_vec::kDsi, cpu.pc, transition.srr0, cpu.state.msr,
	                          cpu.sprg0, cpu.sprg3, c);
	PreparedFields fields;
	fields.dsisr = dsisr;
	fields.dar = result.dar;
	fields.srr0 = transition.srr0;
	fields.srr1 = transition.srr1;
	fields.msr = transition.msr;
	fields.handler_pc = transition.pc;
	*out_fields = fields;
	return GuestDsiLiveRejectCause::None;
}

static GuestDsiLiveRejectCause prepare_fault(
	const GuestDsiLivePreflight &preflight,
	const DataAccessRequest &request,
	const DataTransactionResult &result,
	PreparedFields *out_fields)
{
	if (!out_fields)
		return GuestDsiLiveRejectCause::FaultInvalid;
	*out_fields = PreparedFields();
	if (result.status != DataTransactionStatus::ArchitecturalFault ||
	    result.reject != DataRejectCause::None ||
	    result.dar != request.source.bits() ||
	    result.store_fault != (request.kind == AccessKind::DataWrite))
		return GuestDsiLiveRejectCause::FaultInvalid;
	ExcDataStorageCause exc_cause = EXC_DSI_TRANSLATION_MISS;
	if (!map_fault_cause(result.fault, &exc_cause))
		return GuestDsiLiveRejectCause::FaultInvalid;
	uint32_t dsisr = 0;
	if (!ExcDataStorageSyndrome(
	        exc_cause, result.store_fault ? 1 : 0, &dsisr))
		return GuestDsiLiveRejectCause::FaultInvalid;

	if (preflight.foreign)
		return prepare_foreign_fault(preflight, result, dsisr, out_fields);

	/* This is the prepare-time capture required after the real MMU result. It
	 * also rechecks vector, code, geometry, and committed runtime identity; a
	 * protection DSI may already have set PTE R, so failure is fatal upstream. */
	const GuestDsiLiveRejectCause current = preflight_current(preflight);
	if (current != GuestDsiLiveRejectCause::None)
		return current;

	ExcEntryTable table = {};
	table.data_storage_entry = preflight.handler_pa;
	const ExcTransition transition = ExcEnter(
		preflight.cpu.pc, preflight.cpu.state.msr, EXC_DATA_STORAGE, &table);
	if (transition.pc != preflight.handler_pa ||
	    transition.pc == EXC_PC_UNRESOLVED) {
		handler_invalid_note("exc-enter", preflight.table_offset,
		                     preflight.handler_pa, 0, transition.pc,
		                     preflight.handler_pa);
		return GuestDsiLiveRejectCause::HandlerInvalid;
	}

	PreparedFields fields;
	fields.dsisr = dsisr;
	fields.dar = result.dar;
	fields.sprg1 = preflight.cpu.gpr1;
	fields.sprg2 = preflight.cpu.link_register;
	fields.srr0 = transition.srr0;
	fields.srr1 = transition.srr1;
	fields.msr = transition.msr;
	fields.handler_pc = transition.pc;
	*out_fields = fields;
	return GuestDsiLiveRejectCause::None;
}

} // anonymous namespace

GuestDsiLiveOutcome guest_dsi_live_execute(const DataAccessRequest &request)
{
	/* NULL: no conversion; exactly the pre-#1621 behaviour. */
	return guest_dsi_live_execute_unbacked_as_miss(request, NULL);
}

/* One body for both entry points so the preflight, transaction and plan composition cannot drift.
 * converted == NULL is the ordinary guest_dsi_live_execute; non-NULL enables the gated
 * BackingUnsupported conversion (header). */
GuestDsiLiveOutcome guest_dsi_live_execute_unbacked_as_miss(const DataAccessRequest &request,
                                                            bool *converted)
{
	const bool unbacked_as_miss = converted != NULL;
	if (converted)
		*converted = false;
	const DataTransactionResult no_result;
	const GuestDsiLiveDeliveryPlan no_plan;
	GuestDsiLivePreflight preflight;
	GuestDsiLiveRejectCause reject = capture_preflight(&preflight);
	if (reject != GuestDsiLiveRejectCause::None)
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::PreflightRejected, reject, false,
			no_result, no_plan);
	if (!request_matches_preflight(request, preflight))
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::PreflightRejected,
			GuestDsiLiveRejectCause::RequestMismatch, false, no_result,
			no_plan);

	/* No public result enters this function. This local call is what makes an
	 * ArchitecturalFault a real canonical-MMU outcome rather than a structurally
	 * plausible caller fabrication. */
	// Functional owner transition is allowed only after this real DSI recipe
	// has authenticated CPU/handler authority. It never flushes live JIT frames.
	if (newsheep::core99::internal::native_execution_bound() &&
	    (!newsheep::core99::internal::native_execution_before_live(request) ||
	     preflight_current(preflight) != GuestDsiLiveRejectCause::None)) {
		fprintf(stderr,"[CORE99-NATIVE-OWNER] FATAL before transaction\n");
		abort();
	}
	DataTransactionResult result = guest_data_mmu_execute_live(request);
	// The aperture callback has returned: no device lock/busy scope is held.
	// Queue the accepted command before any following compute-only block, and
	// consume receipts on every polling access without timers or observers.
	if (!newsheep::core99::internal::native_execution_after_live()) {
		fprintf(stderr,"[CORE99-NATIVE-OWNER] FATAL after transaction\n");
		abort();
	}

	bool synthesized = false;
	if (unbacked_as_miss && result.status == DataTransactionStatus::Rejected &&
	    result.reject == DataRejectCause::BackingUnsupported) {
		/* See guest_dsi_live_execute_unbacked_as_miss in the header for scope. */
		result.status = DataTransactionStatus::ArchitecturalFault;
		result.fault = DataFaultCause::TranslationMiss;
		result.reject = DataRejectCause::None;
		result.dar = request.source.bits();
		result.store_fault = request.kind == AccessKind::DataWrite;
		synthesized = true;
	}
	switch (result.status) {
	case DataTransactionStatus::Completed:
		reject = preflight_current(preflight);
		if (reject != GuestDsiLiveRejectCause::None)
			return GuestDsiLiveOutcome(
				GuestDsiLiveOutcomeStatus::PostTransactionFatal, reject,
				true, result, no_plan);
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::Completed,
			GuestDsiLiveRejectCause::None, true, result, no_plan);
	case DataTransactionStatus::ArchitecturalFault: {
		PreparedFields fields;
		reject = prepare_fault(preflight, request, result, &fields);
		if (reject != GuestDsiLiveRejectCause::None)
			return GuestDsiLiveOutcome(
				GuestDsiLiveOutcomeStatus::PostTransactionFatal, reject,
				true, result, no_plan);
		const GuestDsiLiveDeliveryPlan plan(
			fields.dsisr, fields.dar, fields.sprg1, fields.sprg2,
			fields.srr0, fields.srr1, fields.msr, fields.handler_pc,
			preflight.foreign);
		if (synthesized && converted)
			*converted = true;
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::FaultPrepared,
			GuestDsiLiveRejectCause::None, true, result, plan);
	}
	case DataTransactionStatus::Rejected:
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::TransactionRejected,
			GuestDsiLiveRejectCause::None, true, result, no_plan);
	case DataTransactionStatus::Fatal:
	case DataTransactionStatus::Invalid:
		return GuestDsiLiveOutcome(
			GuestDsiLiveOutcomeStatus::TransactionFatal,
			GuestDsiLiveRejectCause::None, true, result, no_plan);
	}
	return GuestDsiLiveOutcome(
		GuestDsiLiveOutcomeStatus::TransactionFatal,
		GuestDsiLiveRejectCause::None, true, result, no_plan);
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep
