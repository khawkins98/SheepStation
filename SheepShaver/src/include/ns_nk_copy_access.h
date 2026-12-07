/*
 * #1170 Task-1: bounded per-CPU authenticated fault chain for the NanoKernel
 * copy-family routine's native (real) copy accesses. Design doc
 * docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md (rev-4) is the
 * authority for every rule encoded here; section references below (S1-S9)
 * point back at it.
 *
 * This header is deliberately pure logic -- no CPU/emulator state, no
 * guest_data_mmu_live.hpp dependency -- so it can be unit-tested standalone
 * (see ns_nk_copy_access_test.cpp), matching this tree's established pattern
 * for #1170 diagnostics (ns_nk_copy_dsisr_trace.h, ns_htab_pte_snapshot_trace.h).
 * The stateful custody machinery that consumes these pure functions against
 * real GuestDsiLiveDeliveryPlan/HtabPteFingerprint values lives in
 * ppc-execute.cpp's `ns_nk_copy_access` namespace, gated on SHEEPSHAVER, since
 * it needs live CPU/MMU access this header must never depend on (design doc
 * S3's no-synthetic-completion rule: nothing here may originate guest state).
 *
 * Design supersession note (S0/S0.1): draft PR #1171's `Custody`/`Frame` state
 * machine hard-coded a same-PC-only retry invariant and a fixed instruction-
 * offset script (0x313728, 0x3165ac, ...) for the sc/PR-clear/completion
 * sequence. Neither is reused here. What *is* kept from #1171, per S0's own
 * "What is salvageable" analysis: the 57-site exact-match whitelist shape
 * below, and the general fail-closed stop()-with-full-state-dump posture
 * (reimplemented in ppc-execute.cpp against the corrected completion/
 * nested-fault model in S2, not against the old same-PC invariant).
 */
#ifndef NS_NK_COPY_ACCESS_H
#define NS_NK_COPY_ACCESS_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------
 * S1.1/S1.3: the 57-site exact-match admission table.
 *
 * ANTI-WIDENING (S1.1's binding requirement, CLAUDE.md S7): this is a
 * CLOSED, EXACT-MATCH admission list, not a PC range. The admitted range
 * happens to be 0x500f4e68-0x500f514c, but membership is decided by
 * (pc, opcode) pair equality, never by "this PC falls inside the range."
 * Adding, removing, or widening an entry requires re-deriving it from a
 * fresh ROM disassembly against the exact pinned SHA256 this table was
 * built from (design doc S7's "re-derive the exact 57-site table" item,
 * done 2026-09-06, clean, no edit needed) -- never from "this PC looks
 * adjacent to an admitted one." A later agent must not add an entry on
 * that basis.
 *
 * width==0 marks the VariableWidth composite sites (lswx/stswx, S1.2) whose
 * real width comes from XER[25:31] at execution time, capped at 127 bytes
 * (7-bit field, S1.2's TECHNICAL drift fix from an earlier, wrong 128 cap)
 * -- never treat width==0 as "zero bytes accessed."
 *
 * COUNT CORRECTION (independent architecture review, 2026-09-06): earlier
 * prose in this tree (this file and ppc-execute.cpp's ns_nk_copy_access
 * doc comment) said "the two VariableWidth sites." A direct recount against
 * the table below finds EIGHT width==0 entries, across two opcode families
 * (lswx, XO=533 -- opcodes ending 1c2a; and stswx, XO=661 -- opcodes ending
 * 252a), each appearing at four distinct admitted PCs
 * (0x500f4e90/0x500f4f0c/0x500f4f74/0x500f508c for lswx,
 * 0x500f4e94/0x500f4f10/0x500f4f78/0x500f5090 for stswx). "Two opcode
 * families, eight sites" is the corrected count; "two sites" undercounted
 * by 4x and must not be reused. This does not change the admission or LE
 * logic below, which was already written in terms of "a VariableWidth
 * site" generically, not a hardcoded count -- only the prose count was
 * wrong.
 *
 * Exact source words: retained boot4 SHA256
 * 3d357658e2ba8365773761fb8dffa8d8001c64551227c9e8e7bc2f1e00b84e16,
 * verified byte-for-byte 2026-09-06 (design doc S7). Copied from the
 * closed fix/1170-native-copy-access branch's ns_nk_copy_access.h, which
 * is the same table ns_nk_copy_dsisr_trace.h already carries read-only --
 * this is the first place it is used as an actual admission gate.
 */
struct NsNkCopyAccessSite {
	uint32_t pc, opcode;
	uint8_t width;
	bool write, update;
};

static const NsNkCopyAccessSite ns_nk_copy_access_sites[] = {
	{0x500f4e68u, 0xc8030000u, 8, false, false},  {0x500f4e6cu, 0xc8230008u, 8, false, false},
	{0x500f4e74u, 0xd8040000u, 8, true, false},   {0x500f4e78u, 0xd8240008u, 8, true, false},
	{0x500f4e90u, 0x7d001c2au, 0, false, false},  {0x500f4e94u, 0x7d00252au, 0, true, false},
	{0x500f4ea0u, 0x81030000u, 4, false, false},  {0x500f4ea4u, 0x81230004u, 4, false, false},
	{0x500f4ea8u, 0x81430008u, 4, false, false},  {0x500f4eacu, 0x8163000cu, 4, false, false},
	{0x500f4eb4u, 0x91040000u, 4, true, false},   {0x500f4eb8u, 0x91240004u, 4, true, false},
	{0x500f4ebcu, 0x91440008u, 4, true, false},   {0x500f4ec0u, 0x9164000cu, 4, true, false},
	{0x500f4ee8u, 0xc803fff8u, 8, false, false},  {0x500f4eecu, 0xcc23fff0u, 8, false, true},
	{0x500f4ef0u, 0xd804fff8u, 8, true, false},   {0x500f4ef4u, 0xdc24fff0u, 8, true, true},
	{0x500f4f0cu, 0x7d071c2au, 0, false, false},  {0x500f4f10u, 0x7d07252au, 0, true, false},
	{0x500f4f1cu, 0x8103fffcu, 4, false, false},  {0x500f4f20u, 0x8123fff8u, 4, false, false},
	{0x500f4f24u, 0x8143fff4u, 4, false, false},  {0x500f4f28u, 0x8563fff0u, 4, false, true},
	{0x500f4f2cu, 0x9104fffcu, 4, true, false},   {0x500f4f30u, 0x9124fff8u, 4, true, false},
	{0x500f4f34u, 0x9144fff4u, 4, true, false},   {0x500f4f38u, 0x9564fff0u, 4, true, true},
	{0x500f4f74u, 0x7d001c2au, 0, false, false},  {0x500f4f78u, 0x7d00252au, 0, true, false},
	{0x500f4f98u, 0x7c2018ceu, 16, false, false}, {0x500f4facu, 0x7c4918ceu, 16, false, false},
	{0x500f4fc0u, 0x7ca021ceu, 16, true, false},  {0x500f4ffcu, 0x7c4918ceu, 16, false, false},
	{0x500f5000u, 0x7c6a18ceu, 16, false, false}, {0x500f5004u, 0x7c8b18ceu, 16, false, false},
	{0x500f500cu, 0x7c2300ceu, 16, false, false}, {0x500f5014u, 0x7ca021ceu, 16, true, false},
	{0x500f501cu, 0x7cc921ceu, 16, true, false},  {0x500f5024u, 0x7cea21ceu, 16, true, false},
	{0x500f502cu, 0x7cab21ceu, 16, true, false},  {0x500f5060u, 0x7c4918ceu, 16, false, false},
	{0x500f5070u, 0x7ca021ceu, 16, true, false},  {0x500f508cu, 0x7d001c2au, 0, false, false},
	{0x500f5090u, 0x7d00252au, 0, true, false},   {0x500f509cu, 0x7c2018ceu, 16, false, false},
	{0x500f50b4u, 0x7c2021ceu, 16, true, false},  {0x500f50f0u, 0x7c2018ceu, 16, false, false},
	{0x500f50f4u, 0x7c4918ceu, 16, false, false}, {0x500f50f8u, 0x7c6a18ceu, 16, false, false},
	{0x500f50fcu, 0x7c8b18ceu, 16, false, false}, {0x500f5104u, 0x7c2021ceu, 16, true, false},
	{0x500f5108u, 0x7c4921ceu, 16, true, false},  {0x500f510cu, 0x7c6a21ceu, 16, true, false},
	{0x500f5110u, 0x7c8b21ceu, 16, true, false},  {0x500f5144u, 0x7c2018ceu, 16, false, false},
	{0x500f514cu, 0x7c2021ceu, 16, true, false},
};

static constexpr size_t ns_nk_copy_access_site_count =
	sizeof(ns_nk_copy_access_sites) / sizeof(ns_nk_copy_access_sites[0]);

enum class NsNkCopyAccessStatus { NotTarget, Authenticated, VariableWidth, Rejected };

struct NsNkCopyAccessAdmission {
	NsNkCopyAccessStatus status;
	uint8_t width;
	bool write, update;
};

/*
 * S1.1/S1.3: admission by exact (pc, opcode) pin. `family` is the live
 * ROM-compatibility gate (RomCompatIsV0227() || the sealed opcode-test
 * lease, S6 item 6) -- passed in rather than read here so this stays a
 * pure function. A PC match with a mismatched opcode word, or a PC match
 * while `family` is false, is Rejected (hard stop), never silently
 * downgraded to NotTarget: S1.3 requires a ROM patch/relocation at one of
 * these 57 exact addresses to be caught, not quietly ignored.
 */
static inline NsNkCopyAccessAdmission NsNkCopyAccessClassify(uint32_t pc, uint32_t opcode,
                                                               bool family) {
	for (const NsNkCopyAccessSite &s : ns_nk_copy_access_sites) {
		if (s.pc != pc)
			continue;
		if (!family || s.opcode != opcode)
			return {NsNkCopyAccessStatus::Rejected, s.width, s.write, s.update};
		return {s.width ? NsNkCopyAccessStatus::Authenticated
		                 : NsNkCopyAccessStatus::VariableWidth,
		        s.width, s.write, s.update};
	}
	return {NsNkCopyAccessStatus::NotTarget, 0, false, false};
}

/* S1.2 TECHNICAL drift fix: XER[25:31] is a 7-bit field, ceiling 127 bytes,
 * not 128. Faithful (ceiling), Poke if an implementation caps lower (S5). */
static constexpr uint32_t kNsNkCopyAccessMaxStringWidth = 127u;

static inline bool NsNkCopyAccessRequested() {
	static const bool enabled = []() {
		const char *s = getenv("NS_M18_NK_COPY_ACCESS");
		return s && !strcmp(s, "1");
	}();
	return enabled;
}

/* Diagnostic sub-flag: per-fault/per-closure trace lines (fault_applied/
 * on_rfi in ppc-execute.cpp). Additive over NS_M18_NK_COPY_ACCESS -- never
 * armed alone, and never itself a gating input (S3's no-synthetic-completion
 * rule applies to gates too: a diagnostic flag must never change behavior,
 * only what gets printed). */
static inline bool NsNkCopyAccessTraceRequested() {
	static const bool enabled = []() {
		const char *s = getenv("NS_M18_NK_COPY_ACCESS_TRACE");
		return s && !strcmp(s, "1");
	}();
	return enabled;
}

/* ---------------------------------------------------------------------
 * S2.1: table-selector classification. Every recognized transition while
 * a custody frame is open is keyed off which fault-vector table the
 * guest is currently inside, per sprg[3]-kdp (I1151-MAKE-IT-FAULT.md S1,
 * guest_dsi_live.h's GuestDsiLiveDeliveryPlan::handler_pc(), and #1171's
 * own context() check, whose table-offset constants ARE reused here --
 * they are genuine architectural vector-table offsets, not part of the
 * same-PC-only invariant S0.1 says is not salvageable). System (+0x360)
 * and Alternate (+0x420) are first-level DSI vector targets; MemRetry
 * (+0x4e0) is the table a nested fault during the outer completion's own
 * accesses is delivered through.
 */
enum class NsNkTableSelector { System, Alternate, MemRetry, Other };

static inline NsNkTableSelector NsNkCopyAccessTableSelector(uint32_t sprg3, uint32_t kdp) {
	const uint32_t table = sprg3 - kdp;
	if (table == 0x360u)
		return NsNkTableSelector::System;
	if (table == 0x420u)
		return NsNkTableSelector::Alternate;
	if (table == 0x4e0u)
		return NsNkTableSelector::MemRetry;
	return NsNkTableSelector::Other;
}

static inline bool NsNkCopyAccessIsRootTable(NsNkTableSelector t) {
	return t == NsNkTableSelector::System || t == NsNkTableSelector::Alternate;
}

/*
 * S2.1's single documented exception to "outer completion always resumes
 * at original-PC+4": the four cache-hint instructions dispatched through
 * MRRestab.s restab entry 62 (MRSecRedoNoTrace's `subi r10,r10,4`
 * cancels the +4). None of the 57 admitted sites are cache-hint
 * instructions (this table is ordinary/composite load-store only, never
 * dcbt/dcbst/dcbtst/icbi) so this branch is not reachable through the
 * current site table -- implemented anyway, per S2.1/S9.3's own
 * requirement that the classifier "special-case exactly this restab
 * entry, not treat same-PC resumption as a second general shape," rather
 * than assuming it can never matter to a future site-table change.
 */
static inline bool NsNkCopyAccessIsCacheHintRestab62(uint32_t opcode) {
	if ((opcode >> 26) != 31u)
		return false;
	const unsigned xo = (opcode >> 1) & 1023u;
	return xo == 54u   /* dcbst */
	    || xo == 246u  /* dcbtst */
	    || xo == 278u  /* dcbt */
	    || xo == 982u; /* icbi */
}

/*
 * BLOCK-verdict fix (rev-4 S9.3 + the rev-4 S7 addendum, both live-ROM-
 * verified): the depth==1 (root) closure's expected landing PC is NOT a
 * fixed origin_pc+4 -- it is a DSISR-bit switch, exactly like the real ROM
 * dispatcher's own `andis. r28,r31,0xc0300000; bne 0x313768` test. Bit
 * definitions are exc_core.cpp's ExcDataStorageSyndrome, verbatim:
 * TranslationMiss = DSISR bit 1 (0x40000000) -> hash-miss/same-PC branch;
 * Protection = DSISR bit 4 (0x08000000) and DirectStore = DSISR bit 5
 * (0x04000000) -> the op-table/PC+4 completion path. exc_core.cpp's own
 * synthesis never sets more than one of these three bits at a time, but a
 * *captured* real-fault DSISR is guest/hardware-sourced data this header
 * must not assume is well-formed -- S3's no-synthetic-completion rule
 * extends to never guessing a completion PC for a DSISR shape this switch
 * doesn't recognize, so "more than one bit set" and "none of the three set"
 * both fall through to Unrecognized (a hard stop at the call site, never a
 * silent default to either branch).
 */
enum class NsNkRootFaultCause { TranslationMiss, Protection, DirectStore, Unrecognized };

static inline NsNkRootFaultCause NsNkCopyAccessClassifyRootDsisr(uint32_t dsisr) {
	const bool translation_miss = (dsisr & 0x40000000u) != 0;
	const bool protection = (dsisr & 0x08000000u) != 0;
	const bool direct_store = (dsisr & 0x04000000u) != 0;
	if (translation_miss && !protection && !direct_store)
		return NsNkRootFaultCause::TranslationMiss;
	if (protection && !translation_miss && !direct_store)
		return NsNkRootFaultCause::Protection;
	if (direct_store && !translation_miss && !protection)
		return NsNkRootFaultCause::DirectStore;
	return NsNkRootFaultCause::Unrecognized;
}

/*
 * S2.1/S4's central classification step: which of the two legitimate
 * closures (or neither) does an `rfi` observed while a custody frame is
 * open correspond to? `depth_before_rfi` is the number of open frames
 * immediately before this rfi executes (>=1, since custody is only
 * "active" with depth>0). Exactly depth==1 is the ROOT frame's own
 * closure -- the outer completion, S2.1's first case, uniform across
 * every admitted instruction class including updating and multi-chunk
 * string/multi-word forms (S9's rev-4 note: this is a strict refinement
 * of rev-2, not a simplification). `root_dsisr` is the DSISR the ROOT
 * fault was actually delivered with (captured at fault_applied() time,
 * see ppc-execute.cpp's Frame::dsisr) -- it decides same-PC vs +4 via
 * NsNkCopyAccessClassifyRootDsisr() above, with the cache-hint restab-62
 * same-PC exception (S2.1's one documented override) checked first and
 * taking priority regardless of DSISR. depth>1 is a NESTED frame's own
 * closure -- a fault during the outer completion's own accesses, resuming
 * at that access's own PC (S2.1's second case) and falling back into the
 * still-open outer completion, never closing the root.
 *
 * This function only predicts the *expected* landing PC; the caller must
 * still check the actual post-rfi PC against it and treat a mismatch as
 * Unclassifiable (S4's "unclassifiable closure" stop) -- classification
 * must succeed before any closure is accepted, per S2.1's "corrected
 * rule."
 */
enum class NsNkClosureKind { OuterCompletion, NestedRetry, Unclassifiable };

struct NsNkClosureExpectation {
	NsNkClosureKind kind;
	uint32_t expected_pc;
};

static inline NsNkClosureExpectation NsNkCopyAccessClassifyClosure(unsigned depth_before_rfi,
                                                                     uint32_t root_origin_pc,
                                                                     uint32_t root_origin_opcode,
                                                                     uint32_t root_dsisr,
                                                                     uint32_t nested_retry_pc) {
	if (depth_before_rfi == 0)
		return {NsNkClosureKind::Unclassifiable, 0};
	if (depth_before_rfi == 1) {
		if (NsNkCopyAccessIsCacheHintRestab62(root_origin_opcode))
			return {NsNkClosureKind::OuterCompletion, root_origin_pc};
		switch (NsNkCopyAccessClassifyRootDsisr(root_dsisr)) {
		case NsNkRootFaultCause::TranslationMiss:
			return {NsNkClosureKind::OuterCompletion, root_origin_pc};
		case NsNkRootFaultCause::Protection:
		case NsNkRootFaultCause::DirectStore:
			return {NsNkClosureKind::OuterCompletion, root_origin_pc + 4u};
		case NsNkRootFaultCause::Unrecognized:
		default:
			return {NsNkClosureKind::Unclassifiable, 0};
		}
	}
	return {NsNkClosureKind::NestedRetry, nested_retry_pc};
}

/*
 * BLOCK-verdict fix (independent architecture review, 2026-09-06): a closure
 * is not authenticated by PC equality alone. `new_msr` is the architectural
 * MSR the guest is about to resume with; `expected_msr` is the MSR the
 * closing frame's own fault was delivered against (Frame::srr1 in
 * ppc-execute.cpp -- the value hardware saved into SRR1 at the moment this
 * exact frame's fault was taken, i.e. the translation/protection/privilege
 * context this frame's eventual resumption must land back in). A different
 * translation, protection, or privilege context landing at the identical
 * numeric PC is not the same continuation and must not be accepted as one
 * -- e.g. a guest that changed MSR[DR] between the fault and an unrelated
 * `rfi` that happens to target the same address. Only IR/DR/PR are checked
 * (the bits this design's admission/permission model actually depends on);
 * an unrelated bit differing (e.g. MSR[EE]) is not itself evidence of a
 * different continuation and is deliberately not compared.
 */
static constexpr uint32_t kNsNkCopyAccessMsrIR = 0x00000020u;
static constexpr uint32_t kNsNkCopyAccessMsrDR = 0x00000010u;
static constexpr uint32_t kNsNkCopyAccessMsrPR = 0x00004000u;
static constexpr uint32_t kNsNkCopyAccessMsrAuthMask =
	kNsNkCopyAccessMsrIR | kNsNkCopyAccessMsrDR | kNsNkCopyAccessMsrPR;

static inline bool NsNkCopyAccessMsrContextMismatch(uint32_t new_msr, uint32_t expected_msr) {
	return (new_msr & kNsNkCopyAccessMsrAuthMask) !=
	       (expected_msr & kNsNkCopyAccessMsrAuthMask);
}

/* #1151 C1: default-OFF diagnostic custody distinguishes an actual SC
 * excursion from a memory retry. These fields describe an applied exception,
 * never an observer's guessed PC/ID. Only one SC over a memory parent is
 * supported; recursive SC and DSI within that SC remain outside this contract. */
/* #2210: the VectorUnavailable kind (a research NS_M18_VECTOR_LANE child frame
 * opened by ns_m18_vector_custody_applied) was retired with that lane. */
enum class NsNkFrameKind { Unknown, Memory, Syscall };

struct NsNkScExcursion {
	uintptr_t owner_cookie;
	uint32_t kdp;
	unsigned depth;
	uint32_t source_pc, handler_pc, srr0, srr1, handler_msr;
};

enum class NsNkScReturn { Match, WrongKind, WrongOwner, WrongOrder, WrongPc, WrongContext };

static inline NsNkScReturn NsNkCopyAccessScReturn(
	NsNkFrameKind kind, NsNkFrameKind parent_kind, const NsNkScExcursion &sc,
	uintptr_t owner, uint32_t kdp, unsigned depth, uint32_t pc, uint32_t msr) {
	if (kind != NsNkFrameKind::Syscall || parent_kind != NsNkFrameKind::Memory)
		return NsNkScReturn::WrongKind;
	if (!owner || owner != sc.owner_cookie || kdp != sc.kdp)
		return NsNkScReturn::WrongOwner;
	if (depth < 2 || depth != sc.depth)
		return NsNkScReturn::WrongOrder;
	if (!sc.handler_pc || sc.srr0 != sc.source_pc + 4u || pc != sc.srr0)
		return NsNkScReturn::WrongPc;
	/* The real SC handler clears saved PR. That guest effect is permitted;
	 * it does not authorize a different instruction/data translation realm. */
	if ((msr ^ sc.srr1) & (kNsNkCopyAccessMsrIR | kNsNkCopyAccessMsrDR))
		return NsNkScReturn::WrongContext;
	return NsNkScReturn::Match;
}

/* Fingerprint classification remains tri-state so reader failures cannot
 * become permission. C2 checks proposed-context permission and backing for
 * both Changed and Unchanged below; neither alone proves guest progress. */
enum class NsNkFingerprintComparison {
	Unchanged,
	Changed,
	IndeterminateFailure,
};

/* C2: fingerprints are diagnostic evidence, not permission. AREA can change
 * privilege without changing a PTE. Both fingerprint outcomes need whole-span
 * permission/backing and a bounded same-operation identity check. */
static constexpr unsigned kNsNkCopyAccessRetryLimit = 2;
struct NsNkRetryAccess {
	uint32_t pc, opcode, ea;
	unsigned width;
	bool write;
};
static inline bool NsNkCopyAccessSameAttempt(const NsNkRetryAccess &a, const NsNkRetryAccess &b) {
	return a.width != 0 && a.pc == b.pc && a.opcode == b.opcode &&
	       a.ea == b.ea && a.width == b.width && a.write == b.write;
}
struct NsNkRetryAuthority { uintptr_t owner; uint64_t scope; uint32_t kdp; };
static inline bool NsNkCopyAccessRetryAuthority(bool captured,
	const NsNkRetryAuthority &expected, const NsNkRetryAuthority &actual) {
	return captured && expected.owner && expected.owner == actual.owner &&
	       expected.scope == actual.scope && expected.kdp == actual.kdp;
}
static inline bool NsNkCopyAccessVectorShape(const NsNkRetryAccess &a) {
	const unsigned xo = (a.opcode >> 1) & 1023u;
	return a.width == 16 && (a.opcode >> 26) == 31 &&
	       (xo == 103 || xo == 231) && a.write == (xo == 231) && !(a.ea & 15u);
}
static inline bool NsNkCopyAccessVectorOperands(const NsNkRetryAccess &a,
	uint32_t saved_ra, uint32_t saved_rb, const void *saved_vr,
	uint32_t actual_ra, uint32_t actual_rb, const void *actual_vr) {
	return NsNkCopyAccessVectorShape(a) && saved_ra == actual_ra && saved_rb == actual_rb &&
	       ((actual_ra + actual_rb) & ~15u) == a.ea &&
	       (!a.write || (saved_vr && actual_vr && memcmp(saved_vr, actual_vr, 16) == 0));
}
static inline bool NsNkCopyAccessMayReplacePending(bool pending) { return !pending; }
static inline bool NsNkCopyAccessMayComplete(bool pending, bool validated,
	const NsNkRetryAccess &attempt, const NsNkRetryAccess &completed) {
	return pending && validated && NsNkCopyAccessSameAttempt(attempt, completed);
}
static inline bool NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison mapping,
	bool permitted = false, bool backed = false, bool same_access = false,
	unsigned retries = 0) {
	return mapping == NsNkFingerprintComparison::IndeterminateFailure ||
	       !permitted || !backed || !same_access || retries >= kNsNkCopyAccessRetryLimit;
}

/*
 * S2.4 cached-JIT safety: while a custody frame is open for this CPU, the
 * dispatcher must force the interpreted/precise path (ppc-cpu.cpp's existing
 * GATE 1 "NS_USE_JIT=0" mechanism, generalized per S2.4's own note that this
 * specific piece "needs no correction, only generalization" -- reused, not
 * reinvented). Implemented in ppc-execute.cpp's ns_nk_copy_access namespace
 * (needs live Custody state); a true no-op (returns false) whenever the gate
 * is off or SHEEPSHAVER is not defined, so a non-SheepShaver build (and a
 * SheepShaver build with the gate off) never forces anything.
 */
struct powerpc_registers;
#ifdef SHEEPSHAVER
bool ns_nk_copy_access_active(powerpc_registers *r);
#else
static inline bool ns_nk_copy_access_active(powerpc_registers *) { return false; }
#endif

#endif /* NS_NK_COPY_ACCESS_H */
