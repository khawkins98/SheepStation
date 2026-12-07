/*
 * Non-vacuous micro-test for #1170 Task-1's fault-chain classification logic
 * (SheepShaver/src/include/ns_nk_copy_access.h). Pure-logic: no CPU/emulator
 * state, mirrors the standalone `c++ -std=c++17 ... && run` test pattern used
 * elsewhere in this tree (ns_nk_copy_dsisr_trace_test.cpp).
 *
 * The stateful custody machinery that wires this pure classifier against real
 * GuestDsiLiveDeliveryPlan/HtabPteFingerprint values lives in ppc-execute.cpp
 * (SHEEPSHAVER-gated) and is exercised only through the JIT/interpreter test
 * gate (make test-jit) and, eventually, an instrumented boot -- not here. This
 * test covers exactly what the header owns: site admission, table-selector
 * classification, closure classification (outer completion / nested retry /
 * unclassifiable), the cache-hint same-PC exception, the retry-without-
 * mapping-production decision rule (design doc S3), the MSR-context
 * authentication predicate (BLOCK-verdict fix, 2026-09-06 -- see
 * NsNkCopyAccessMsrContextMismatch), and the gate-off no-op contract.
 */
#include "ns_nk_copy_access.h"
#include <initializer_list>

#include <cstdio>
#include <cstdlib>
#include <cstring>

static int failures = 0;

#define CHECK(cond, msg)                                                     \
	do {                                                                      \
		if (!(cond)) {                                                        \
			fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);   \
			failures++;                                                       \
		}                                                                      \
	} while (0)

int main() {
	/* C1 pure negative controls use the same typed predicate as live RFI.
	 * Architectural body execution is covered separately by the CPU fixture. */
	{
		const NsNkScExcursion sc{0x1234, 0x00ffe000, 2,
			0x50315920, 0x50314ac0, 0x50315924, 0x02004010, 0x02000000};
		auto check = [&](NsNkFrameKind kind, NsNkFrameKind parent, uintptr_t owner,
		                 uint32_t kdp, unsigned depth, uint32_t pc, uint32_t msr) {
			return NsNkCopyAccessScReturn(kind, parent, sc, owner, kdp, depth, pc, msr);
		};
		using K = NsNkFrameKind;
		using R = NsNkScReturn;
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000010) == R::Match,
		      "SC guest PR clearing retains the memory parent");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02004010) == R::Match,
		      "SC unchanged PR also returns");
		CHECK(check(K::Unknown, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000010) == R::WrongKind,
		      "unknown or missing SC child cannot qualify");
		CHECK(check(K::Memory, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000010) == R::WrongKind,
		      "memory child cannot impersonate SC");
		CHECK(check(K::Syscall, K::Syscall, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000010) == R::WrongKind,
		      "duplicate SC registration / recursive SC is unsupported");
		CHECK(check(K::Syscall, K::Memory, 0x9999, 0x00ffe000, 2, 0x50315924, 0x02000010) == R::WrongOwner,
		      "wrong CPU owner refuses even the right landing PC");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffd000, 2, 0x50315924, 0x02000010) == R::WrongOwner,
		      "KDP drift refuses SC closure");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 3, 0x50315924, 0x02000010) == R::WrongOrder,
		      "out-of-order child refuses closure");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 1, 0x50315924, 0x02000010) == R::WrongOrder,
		      "duplicate closure after child pop cannot qualify");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 2, 0x503165a8, 0x02000010) == R::WrongPc,
		      "unrelated RFI cannot consume open SC");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000000) == R::WrongContext,
		      "SC DR change refused");
		CHECK(check(K::Syscall, K::Memory, 0x1234, 0x00ffe000, 2, 0x50315924, 0x02000030) == R::WrongContext,
		      "SC IR change refused");
	}
	/* --- Site table integrity (S1.1) ------------------------------------ */
	CHECK(ns_nk_copy_access_site_count == 57, "site table must have exactly 57 entries");
	CHECK(ns_nk_copy_access_sites[0].pc == 0x500f4e68u,
	      "first site PC (design doc S1.1 start boundary)");
	CHECK(ns_nk_copy_access_sites[ns_nk_copy_access_site_count - 1].pc == 0x500f514cu,
	      "last site PC (design doc S1.1 end boundary)");

	/* --- Admission classification (S1.1/S1.3) --------------------------- */
	/* Exact match, family true -> Authenticated (fixed width) or
	 * VariableWidth (width==0 sites, the lswx/stswx composite path). */
	NsNkCopyAccessAdmission a = NsNkCopyAccessClassify(0x500f4e68u, 0xc8030000u, true);
	CHECK(a.status == NsNkCopyAccessStatus::Authenticated, "exact pin + family=true -> Authenticated");
	CHECK(a.width == 8 && !a.write && !a.update, "first site's pinned width/write/update");

	NsNkCopyAccessAdmission b = NsNkCopyAccessClassify(0x500f4e90u, 0x7d001c2au, true);
	CHECK(b.status == NsNkCopyAccessStatus::VariableWidth,
	      "width==0 pinned site (lswx-family) -> VariableWidth");

	/* PC match, opcode mismatch -> Rejected, never silently downgraded. */
	NsNkCopyAccessAdmission c = NsNkCopyAccessClassify(0x500f4e68u, 0xdeadbeefu, true);
	CHECK(c.status == NsNkCopyAccessStatus::Rejected,
	      "PC match with mismatched opcode word must be Rejected, not NotTarget (S1.3)");

	/* PC match, family false (ROM compat gate failed) -> Rejected. */
	NsNkCopyAccessAdmission d = NsNkCopyAccessClassify(0x500f4e68u, 0xc8030000u, false);
	CHECK(d.status == NsNkCopyAccessStatus::Rejected,
	      "family=false must reject even an exact opcode match (S1.1 gate 2 is not bypassable)");

	/* Prologue PC (explicitly NOT admitted, S1.1) and an arbitrary PC. */
	NsNkCopyAccessAdmission e = NsNkCopyAccessClassify(0x500f4e40u, 0, true);
	CHECK(e.status == NsNkCopyAccessStatus::NotTarget,
	      "routine prologue PC must NOT be an admitted site");
	NsNkCopyAccessAdmission f = NsNkCopyAccessClassify(0xdeadbeefu, 0, true);
	CHECK(f.status == NsNkCopyAccessStatus::NotTarget, "arbitrary PC must not match");

	/* --- Table-selector classification (S2.1) ---------------------------- */
	const uint32_t kdp = 0x68ffe000u;
	CHECK(NsNkCopyAccessTableSelector(kdp + 0x360u, kdp) == NsNkTableSelector::System,
	      "sprg3-kdp==0x360 -> System");
	CHECK(NsNkCopyAccessTableSelector(kdp + 0x420u, kdp) == NsNkTableSelector::Alternate,
	      "sprg3-kdp==0x420 -> Alternate");
	CHECK(NsNkCopyAccessTableSelector(kdp + 0x4e0u, kdp) == NsNkTableSelector::MemRetry,
	      "sprg3-kdp==0x4e0 -> MemRetry");
	CHECK(NsNkCopyAccessTableSelector(kdp + 0x123u, kdp) == NsNkTableSelector::Other,
	      "an unrecognized table offset must classify as Other, never guessed into a known one");
	CHECK(NsNkCopyAccessIsRootTable(NsNkTableSelector::System), "System is a valid root table");
	CHECK(NsNkCopyAccessIsRootTable(NsNkTableSelector::Alternate), "Alternate is a valid root table");
	CHECK(!NsNkCopyAccessIsRootTable(NsNkTableSelector::MemRetry),
	      "MemRetry must NOT be treated as a valid root-fault table");

	/* --- Cache-hint restab-62 detection (S2.1's one documented exception) -
	 * Opcode words are primary=31 (0x7c000000, ra=rb=0) | (xo<<1):
	 * dcbst xo=54 -> 0x7c00006c, dcbt xo=278 -> 0x7c00022c,
	 * icbi xo=982 -> 0x7c0007ac. */
	CHECK(NsNkCopyAccessIsCacheHintRestab62(0x7c00006cu /* dcbst r0,r0 */),
	      "dcbst must classify as the cache-hint restab-62 exception");
	CHECK(NsNkCopyAccessIsCacheHintRestab62(0x7c00022cu /* dcbt r0,r0 */),
	      "dcbt must classify as the cache-hint restab-62 exception");
	CHECK(NsNkCopyAccessIsCacheHintRestab62(0x7c0007acu /* icbi r0,r0 */),
	      "icbi must classify as the cache-hint restab-62 exception");
	CHECK(!NsNkCopyAccessIsCacheHintRestab62(0xc8030000u),
	      "an ordinary lfd (one of the 57 admitted sites) must NOT classify as cache-hint");

	/* --- Closure classification (S2.1/S4's central step) ------------------ */
	/* depth==1, DSISR=TranslationMiss (bit 1, 0x40000000): the ORDINARY
	 * VM-off case (exc_core.cpp's ExcDataStorageSyndrome is the only DSISR
	 * this emulator can produce on a VM-off system, design doc S7) -- must
	 * expect the SAME pc, per the real ROM dispatcher's hash-miss/same-PC
	 * branch (rev-4 S9.3/S7 addendum). This is the BLOCK-verdict fix: the
	 * old code expected origin_pc+4 here unconditionally and would have
	 * hard-stopped on the chain's very first real invocation. */
	NsNkClosureExpectation root_close_translation_miss =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0xc8030000u, 0x40000000u, 0);
	CHECK(root_close_translation_miss.kind == NsNkClosureKind::OuterCompletion,
	      "depth==1 TranslationMiss must classify as OuterCompletion");
	CHECK(root_close_translation_miss.expected_pc == 0x500f4e68u,
	      "TranslationMiss OuterCompletion must expect the SAME pc (hash-miss/same-PC branch)");

	/* depth==1, DSISR=Protection (bit 4, 0x08000000): the op-table/PC+4
	 * completion path. */
	NsNkClosureExpectation root_close_protection =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0xc8030000u, 0x08000000u, 0);
	CHECK(root_close_protection.kind == NsNkClosureKind::OuterCompletion,
	      "depth==1 Protection must classify as OuterCompletion");
	CHECK(root_close_protection.expected_pc == 0x500f4e68u + 4u,
	      "Protection OuterCompletion must expect origin_pc+4 (op-table completion path)");

	/* depth==1, DSISR=DirectStore (bit 5, 0x04000000): same PC+4 branch as
	 * Protection. */
	NsNkClosureExpectation root_close_direct_store =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0xc8030000u, 0x04000000u, 0);
	CHECK(root_close_direct_store.kind == NsNkClosureKind::OuterCompletion,
	      "depth==1 DirectStore must classify as OuterCompletion");
	CHECK(root_close_direct_store.expected_pc == 0x500f4e68u + 4u,
	      "DirectStore OuterCompletion must expect origin_pc+4 (op-table completion path)");

	/* depth==1, an unrecognized/ambiguous DSISR (neither of the three known
	 * bits alone, e.g. all zero, or more than one set) -- must NOT guess
	 * either branch; fail closed as Unclassifiable (S3's no-synthetic-
	 * completion rule, extended to this switch per the BLOCK-verdict fix). */
	NsNkClosureExpectation root_close_ambiguous_zero =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0xc8030000u, 0x00000000u, 0);
	CHECK(root_close_ambiguous_zero.kind == NsNkClosureKind::Unclassifiable,
	      "depth==1 with no recognized DSISR cause bit must be Unclassifiable, never guessed");
	NsNkClosureExpectation root_close_ambiguous_multi =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0xc8030000u, 0x48000000u, 0);
	CHECK(root_close_ambiguous_multi.kind == NsNkClosureKind::Unclassifiable,
	      "depth==1 with MULTIPLE recognized DSISR cause bits set must be Unclassifiable, never guessed");

	/* Same TranslationMiss case, but the root instruction IS one of the four
	 * cache-hint restab-62 opcodes -> the same-PC exception overrides the
	 * DSISR switch entirely (checked first, per S2.1's one documented
	 * override; using Protection's DSISR here specifically proves the
	 * cache-hint override wins even against the PC+4 branch). */
	NsNkClosureExpectation root_close_hint =
		NsNkCopyAccessClassifyClosure(1, 0x500f4e68u, 0x7c00006cu /* dcbst */, 0x08000000u, 0);
	CHECK(root_close_hint.kind == NsNkClosureKind::OuterCompletion,
	      "a cache-hint root instruction's closure is still OuterCompletion");
	CHECK(root_close_hint.expected_pc == 0x500f4e68u,
	      "cache-hint OuterCompletion must expect the SAME pc regardless of DSISR (S2.1's one exception)");

	/* depth>1: a nested frame closing -> NestedRetry at the nested fault's
	 * own recorded PC, independent of the root's origin PC or DSISR. */
	NsNkClosureExpectation nested_close =
		NsNkCopyAccessClassifyClosure(2, 0x500f4e68u, 0xc8030000u, 0x40000000u, 0x00313770u);
	CHECK(nested_close.kind == NsNkClosureKind::NestedRetry,
	      "depth>1 must classify as NestedRetry");
	CHECK(nested_close.expected_pc == 0x00313770u,
	      "NestedRetry must expect the nested fault's own PC, not the root origin");

	/* depth==0: custody was not actually open -- classification must fail
	 * closed rather than guess a closure kind. */
	NsNkClosureExpectation no_frame = NsNkCopyAccessClassifyClosure(0, 0x500f4e68u, 0, 0, 0);
	CHECK(no_frame.kind == NsNkClosureKind::Unclassifiable,
	      "depth==0 (no open frame) must be Unclassifiable, never guessed");

	/* --- Root DSISR-bit switch, direct coverage (rev-4 S9.3/S7 addendum) --- */
	CHECK(NsNkCopyAccessClassifyRootDsisr(0x40000000u) == NsNkRootFaultCause::TranslationMiss,
	      "DSISR bit 1 alone -> TranslationMiss");
	CHECK(NsNkCopyAccessClassifyRootDsisr(0x08000000u) == NsNkRootFaultCause::Protection,
	      "DSISR bit 4 alone -> Protection");
	CHECK(NsNkCopyAccessClassifyRootDsisr(0x04000000u) == NsNkRootFaultCause::DirectStore,
	      "DSISR bit 5 alone -> DirectStore");
	CHECK(NsNkCopyAccessClassifyRootDsisr(0x00000000u) == NsNkRootFaultCause::Unrecognized,
	      "no recognized cause bit -> Unrecognized (stop condition, never a default)");
	CHECK(NsNkCopyAccessClassifyRootDsisr(0x40000000u | 0x08000000u) ==
	              NsNkRootFaultCause::Unrecognized,
	      "TranslationMiss+Protection together -> Unrecognized (ambiguous, must stop)");

	/* --- MSR-context authentication (BLOCK-verdict fix, independent
	 * architecture review 2026-09-06): PC equality alone is not real
	 * authentication -- a different IR/DR/PR context landing at the same
	 * numeric PC must not be accepted as the same continuation. -------- */
	CHECK(!NsNkCopyAccessMsrContextMismatch(0x00003030u, 0x00003030u),
	      "identical MSR must never mismatch");
	CHECK(!NsNkCopyAccessMsrContextMismatch(0x0000b030u, 0x00003030u),
	      "a differing bit OUTSIDE IR/DR/PR (e.g. MSR[EE], 0x8000) must not "
	      "itself count as a context mismatch");
	CHECK(NsNkCopyAccessMsrContextMismatch(0x00003020u, 0x00003030u),
	      "DR cleared (0x10) relative to the expected frame MSR must mismatch");
	CHECK(NsNkCopyAccessMsrContextMismatch(0x00003010u, 0x00003030u),
	      "IR cleared (0x20) relative to the expected frame MSR must mismatch");
	CHECK(NsNkCopyAccessMsrContextMismatch(0x00007030u, 0x00003030u),
	      "PR set (0x4000) relative to the expected frame MSR must mismatch "
	      "(problem state vs. supervisor state is not the same continuation)");

	/* C2 requires explicit permission/backing; fingerprint change alone and
	 * unavailable readers remain fail-closed. Historical AREA first-guard
	 * refusal is retained in the immutable baseline, not repeated here. */
	CHECK(NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison::Unchanged),
	      "unchanged fingerprint without permission evidence stops");
	CHECK(NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison::Changed),
	      "changed fingerprint without permission evidence stops");
	CHECK(NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison::IndeterminateFailure, true, true, true),
	      "fingerprint reader failure remains explicit");

	/* --- String-op register-overlap reachability (S1.2/S3, point 2) -------- */
	for (auto mapping : {NsNkFingerprintComparison::Changed, NsNkFingerprintComparison::Unchanged}) {
		CHECK(!NsNkCopyAccessRetryRequiresStop(mapping, true, true, true, 0), "permitted backed identity retry");
		CHECK(NsNkCopyAccessRetryRequiresStop(mapping, false, true, true, 0), "still denied stops even after mapping change");
		CHECK(NsNkCopyAccessRetryRequiresStop(mapping, true, false, true, 0), "backing required");
		CHECK(NsNkCopyAccessRetryRequiresStop(mapping, true, true, false, 0), "access identity required");
		CHECK(!NsNkCopyAccessRetryRequiresStop(mapping, true, true, true, 1), "last bounded retry");
		CHECK(NsNkCopyAccessRetryRequiresStop(mapping, true, true, true, 2), "no-progress pop/reopen loop bounded");
	}
	for (bool write : {false, true}) {
		const NsNkRetryAccess original{0x50318230u, write ? 0x7c40b9ceu : 0x7c40b8ceu, 0x10012130u, 16, write};
		CHECK(NsNkCopyAccessSameAttempt(original, original), "whole16 read/write identity");
		auto changed = original; changed.width = 1;
		CHECK(!NsNkCopyAccessSameAttempt(original, changed), "scalar rerun cannot replace original width16");
		changed = original; changed.write = !write;
		CHECK(!NsNkCopyAccessSameAttempt(original, changed), "read/write intent drift");
		changed = original; changed.opcode ^= 0x20;
		CHECK(!NsNkCopyAccessSameAttempt(original, changed), "opcode drift");
		changed = original; changed.ea += 16;
		CHECK(!NsNkCopyAccessSameAttempt(original, changed), "operand address drift");
	}
	{
		const NsNkRetryAuthority expected{0x1234, 9, 0xefe000};
		CHECK(NsNkCopyAccessRetryAuthority(true, expected, expected), "pending authority positive");
		CHECK(!NsNkCopyAccessRetryAuthority(false, expected, expected), "missing capture cannot skip pending");
		auto drift = expected; ++drift.owner;
		CHECK(!NsNkCopyAccessRetryAuthority(true, expected, drift), "owner drift");
		drift = expected; ++drift.scope;
		CHECK(!NsNkCopyAccessRetryAuthority(true, expected, drift), "scope drift");
		drift = expected; ++drift.kdp;
		CHECK(!NsNkCopyAccessRetryAuthority(true, expected, drift), "KDP drift");
		CHECK(!NsNkCopyAccessMayReplacePending(true), "SC cannot overwrite pending");
		CHECK(NsNkCopyAccessMayReplacePending(false), "ordinary SC slot available");
		const NsNkRetryAccess access{0x500f5108, 0x7c4921ce, 0x10012130, 16, true};
		uint8_t before[16] = {1}, after[16] = {1};
		CHECK(NsNkCopyAccessVectorOperands(access, 0x10012000, 0x130, before, 0x10012000, 0x130, after), "vector identity positive");
		CHECK(!NsNkCopyAccessVectorOperands(access, 0x10012000, 0x130, before, 0x10012001, 0x12f, after), "compensating RA/RB drift despite same EA");
		CHECK(!NsNkCopyAccessVectorOperands(access, 0x10012000, 0x130, before, 0x10012000, 0x131, after), "RB drift despite same aligned EA");
		after[9] ^= 1;
		CHECK(!NsNkCopyAccessVectorOperands(access, 0x10012000, 0x130, before, 0x10012000, 0x130, after), "store VR drift");
		auto scalar = access; scalar.opcode = 0x90830000; scalar.width = 4;
		CHECK(!NsNkCopyAccessVectorShape(scalar), "unsupported scalar retry identity refused");
		CHECK(NsNkCopyAccessMayComplete(true, true, access, access), "matching validated completion");
		CHECK(!NsNkCopyAccessMayComplete(true, false, access, access), "completion without validation stops");
		CHECK(!NsNkCopyAccessMayComplete(true, true, access, scalar), "completion full descriptor drift stops");
	}
	/*
	 * BLOCK-verdict fix (independent architecture review follow-up,
	 * 2026-09-06): pins the exact rD/rA/rB register fields the 8
	 * VariableWidth (lswx/stswx) sites decode to, and reproduces the
	 * overlap-reachability math ppc-execute.cpp's
	 * admit_variable_width_register_overlap_or_stop() uses at runtime, so a
	 * future edit to ns_nk_copy_access_sites[] that silently changes one of
	 * these register fields (and could reintroduce or hide an overlap) is
	 * caught here, not just at runtime against a live boot. This does NOT
	 * duplicate the runtime guard itself (that lives in ppc-execute.cpp,
	 * SHEEPSHAVER-gated, untestable from this pure-logic header) -- it pins
	 * the static facts the guard's own reachability argument depends on.
	 */
	{
		struct VariableWidthSite {
			uint32_t pc, opcode;
			unsigned rD, rA, rB;
		};
		static const VariableWidthSite kExpected[] = {
			{0x500f4e90u, 0x7d001c2au, 8, 0, 3}, {0x500f4e94u, 0x7d00252au, 8, 0, 4},
			{0x500f4f0cu, 0x7d071c2au, 8, 7, 3}, {0x500f4f10u, 0x7d07252au, 8, 7, 4},
			{0x500f4f74u, 0x7d001c2au, 8, 0, 3}, {0x500f4f78u, 0x7d00252au, 8, 0, 4},
			{0x500f508cu, 0x7d001c2au, 8, 0, 3}, {0x500f5090u, 0x7d00252au, 8, 0, 4},
		};
		static const size_t kExpectedCount = sizeof(kExpected) / sizeof(kExpected[0]);
		size_t variable_width_seen = 0;
		for (size_t i = 0; i < ns_nk_copy_access_site_count; ++i) {
			const NsNkCopyAccessSite &site = ns_nk_copy_access_sites[i];
			if (site.width != 0)
				continue;
			++variable_width_seen;
			const unsigned rD = (site.opcode >> 21) & 0x1fu;
			const unsigned rA = (site.opcode >> 16) & 0x1fu;
			const unsigned rB = (site.opcode >> 11) & 0x1fu;
			bool matched = false;
			for (size_t j = 0; j < kExpectedCount; ++j) {
				if (kExpected[j].pc != site.pc || kExpected[j].opcode != site.opcode)
					continue;
				matched = true;
				CHECK(rD == kExpected[j].rD && rA == kExpected[j].rA &&
				          rB == kExpected[j].rB,
				      "VariableWidth site's decoded rD/rA/rB must match the pinned "
				      "expectation -- a change here can silently alter the "
				      "register-overlap reachability analysis below");
				break;
			}
			CHECK(matched, "every VariableWidth site must be one of the 8 pinned "
			                "(pc, opcode) pairs this table was built from");
		}
		CHECK(variable_width_seen == kExpectedCount,
		      "exactly 8 VariableWidth sites expected (COUNT CORRECTION, S1.2)");

		/* Reachability proof, mirrored from the runtime guard: a transfer of
		 * NB bytes touches ceil(NB/4) GPRs starting at rD, wrapping mod 32.
		 * At the architectural ceiling (NB==127, S1.2's 7-bit XER[25:31]
		 * field) every one of the 8 sites' rB register IS touched (all
		 * rD==8, so the touched set at NB==127 is all 32 registers), and the
		 * two rA==7 sites' own base register is touched too -- confirming
		 * the overlap this design's guard exists to catch is reachable in
		 * fact, not merely hypothetical, for every currently-admitted site. */
		for (size_t j = 0; j < kExpectedCount; ++j) {
			const int words_at_max = (127 + 3) / 4; /* == 32 */
			bool rb_touched = false, ra_touched = false;
			for (int k = 0; k < words_at_max; ++k) {
				const unsigned touched = (kExpected[j].rD + static_cast<unsigned>(k)) & 0x1fu;
				if (touched == kExpected[j].rB)
					rb_touched = true;
				if (kExpected[j].rA != 0 && touched == kExpected[j].rA)
					ra_touched = true;
			}
			CHECK(rb_touched, "at NB==127 every VariableWidth site's rB must be "
			                   "reachable by the destination register wrap");
			if (kExpected[j].rA != 0)
				CHECK(ra_touched, "at NB==127 an rA!=0 VariableWidth site's own base "
				                   "register must be reachable by the destination "
				                   "register wrap");
		}
	}

	/* --- Gate-off contract ------------------------------------------------- */
	CHECK(getenv("NS_M18_NK_COPY_ACCESS") == nullptr ||
	              strcmp(getenv("NS_M18_NK_COPY_ACCESS"), "1") != 0 ||
	              NsNkCopyAccessRequested(),
	      "NsNkCopyAccessRequested must be true when the env var is exactly \"1\"");
	/* This test process does not set the gate, so the memoized default must
	 * be false -- the byte-identical-when-off contract (per the task's own
	 * gate rule) starts here: every consumer of this header must see the
	 * same false value this process observes. */
	if (getenv("NS_M18_NK_COPY_ACCESS") == nullptr)
		CHECK(!NsNkCopyAccessRequested(), "default-OFF: unset env var must read as not requested");

	if (failures == 0) {
		printf("ns_nk_copy_access_test: PASS (%zu sites, admission/table/closure/retry "
		       "classification verified)\n",
		       ns_nk_copy_access_site_count);
		return 0;
	}
	fprintf(stderr, "ns_nk_copy_access_test: %d FAILURE(S)\n", failures);
	return 1;
}
