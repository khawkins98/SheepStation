/*
 * Non-vacuous micro-test for #1170 Task-1.0's read-only DSISR-at-fault
 * diagnostic (SheepShaver/src/include/ns_nk_copy_dsisr_trace.h). Pure-logic:
 * no CPU/emulator state, mirrors the standalone `c++ -std=c++17 ... && run`
 * test pattern used elsewhere in this tree (e.g. phase_ledger_state_test.cpp).
 */
#include "ns_nk_copy_dsisr_trace.h"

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
	/* Site table: exact count and both endpoints, pinned so a later accidental
	 * widen/shrink of the table is caught here rather than only in a boot. */
	CHECK(ns_nk_copy_dsisr_site_count == 57, "site table must have exactly 57 entries");
	CHECK(ns_nk_copy_dsisr_sites[0].pc == 0x500f4e68u, "first site PC (design doc S1.1 start boundary)");
	CHECK(ns_nk_copy_dsisr_sites[ns_nk_copy_dsisr_site_count - 1].pc == 0x500f514cu,
	      "last site PC (design doc S1.1 end boundary)");

	/* Site lookup: hit on a real pinned site, miss on the prologue PC
	 * (0x500f4e40..0x500f4e68 is explicitly NOT admitted, S1.1) and on an
	 * arbitrary non-member PC. */
	const NsNkCopyDsisrSite *hit = NsNkCopyDsisrFindSite(0x500f4e68u);
	CHECK(hit != nullptr, "0x500f4e68 must be found (first admitted site)");
	if (hit) {
		CHECK(hit->opcode == 0xc8030000u, "first site's pinned opcode word");
		CHECK(hit->width == 8 && !hit->write && !hit->update, "first site's width/write/update");
	}
	CHECK(NsNkCopyDsisrFindSite(0x500f4e40u) == nullptr,
	      "routine prologue PC must NOT be an admitted site");
	CHECK(NsNkCopyDsisrFindSite(0xdeadbeefu) == nullptr, "arbitrary PC must not match");

	/* Branch classification is the whole point of Task-1.0: bit-exact
	 * reproduction of the ROM's own `andis. r28,r31,0xc030` test at
	 * 0x503135ac (design doc S9.1). `andis.` ANDs its 16-bit immediate
	 * SHIFTED LEFT 16 against the register, so the real mask is
	 * 0xc0300000 (bits 0/1/10/11), not the raw 0xc030 -- a real captured
	 * observation (dsisr=0x40000000, bit 1) caught a prior version of
	 * NsNkCopyDsisrClassify using the unshifted mask, which silently
	 * misclassified it. Exercise both sides, a boundary case (only the
	 * lowest mask bit set), and a case with unrelated bits (including the
	 * raw unshifted 0xc030 value itself, which must NOT classify as
	 * hash-miss now that the mask is corrected) that must not perturb the
	 * classification. */
	CHECK(NsNkCopyDsisrClassify(0x00000000u) == NsNkCopyDsisrBranch::OpTablePc4,
	      "DSISR=0 -> optable/PC+4 branch (0xc0300000 clear)");
	CHECK(NsNkCopyDsisrClassify(0x40000000u) == NsNkCopyDsisrBranch::HashMissSamePc,
	      "DSISR bit 0x40000000 set (bit 1, within 0xc0300000) -> hash-miss branch");
	CHECK(NsNkCopyDsisrClassify(0x80000000u) == NsNkCopyDsisrBranch::HashMissSamePc,
	      "DSISR bit 0x80000000 set (bit 0, within 0xc0300000) -> hash-miss branch");
	CHECK(NsNkCopyDsisrClassify(0x00100000u) == NsNkCopyDsisrBranch::HashMissSamePc,
	      "DSISR bit 0x00100000 set (bit 11, the lowest bit of 0xc0300000) -> hash-miss branch");
	CHECK(NsNkCopyDsisrClassify(0x00000001u) == NsNkCopyDsisrBranch::OpTablePc4,
	      "unrelated DSISR bit outside 0xc0300000 must NOT flip the classification");
	CHECK(NsNkCopyDsisrClassify(0x0000c030u) == NsNkCopyDsisrBranch::OpTablePc4,
	      "the raw unshifted 0xc030 pattern is NOT the real mask -- must classify as optable/PC+4");
	CHECK(NsNkCopyDsisrClassify(0xffffffffu) == NsNkCopyDsisrBranch::HashMissSamePc,
	      "all-bits-set DSISR still classifies as hash-miss (0xc0300000 subset is set)");

	/* Formatting is pure and deterministic -- check the wire format contains
	 * every field a consumer needs to aggregate "which branch did each site
	 * take" across a real boot, and that the branch name matches the
	 * predicted classification. */
	char line[256];
	int n = NsNkCopyDsisrFormatLine(line, sizeof(line), 0x500f4e68u, 0xc8030000u,
	                                 hit, 0x40000000u, 0x12345678u, 0x503135a0u);
	CHECK(n > 0 && (size_t)n < sizeof(line), "format must produce a bounded, non-empty line");
	CHECK(strstr(line, "[NK-COPY-DSISR]") != nullptr, "line must carry the expected tag");
	CHECK(strstr(line, "pc=500f4e68") != nullptr, "line must carry the origin pc");
	CHECK(strstr(line, "dsisr=40000000") != nullptr, "line must carry the real dsisr value");
	CHECK(strstr(line, "hash-miss-same-pc") != nullptr,
	      "0x40000000 dsisr must format as the hash-miss branch");

	char line2[256];
	NsNkCopyDsisrFormatLine(line2, sizeof(line2), 0x500f4e68u, 0xc8030000u,
	                         hit, 0x00000000u, 0, 0x503165a0u);
	CHECK(strstr(line2, "optable-pc-plus-4") != nullptr,
	      "dsisr=0 must format as the optable/PC+4 branch");

	/* Env gate: default-off, and the memoized bool must reflect whatever was
	 * set at first call in this process -- verify the getenv contract itself
	 * (not the memoization, which a single-process test can't re-probe once
	 * cached) by checking the unset-by-default case a fresh child process
	 * would see. This process may have inherited an unrelated env; only
	 * assert the documented values parse as expected. */
	CHECK(getenv("NS_M18_NK_COPY_DSISR_TRACE") == nullptr ||
	              strcmp(getenv("NS_M18_NK_COPY_DSISR_TRACE"), "1") != 0 ||
	              NsNkCopyDsisrTraceRequested(),
	      "NsNkCopyDsisrTraceRequested must be true when the env var is exactly \"1\"");

	/* NsNkCopyDsisrTraceOnFault with the gate off (the default in this test
	 * process, since it is not set above) must be a true no-op: no crash, no
	 * output. Exercised for a real admitted PC so a regression that removes
	 * the gate check would be caught by any output-capturing harness. */
	if (!NsNkCopyDsisrTraceRequested())
		NsNkCopyDsisrTraceOnFault(0x500f4e68u, 0xc8030000u, 0x00004000u, 0xdead0000u, 0x503135a0u);

	/* Round-2: bounded record-and-continue state for the force-admit
	 * instrument. Exercise the pure bookkeeping directly (no env vars, no
	 * CPU/emulator state) against the default 8-distinct-site/60s bounds. */
	CHECK(NsNkCopyDsisrForceAdmitMaxSites() >= 1 &&
	              NsNkCopyDsisrForceAdmitMaxSites() <= ns_nk_copy_dsisr_site_count,
	      "max distinct sites must be clamped into [1, site_count]");
	CHECK(NsNkCopyDsisrForceAdmitTimeoutS() >= 1, "timeout must be at least 1s");

	{
		/* Repeat hits of the SAME site must never grow distinct_count and
		 * must report is_new_site=false after the first hit -- this is what
		 * lets a copy loop's many retries of one site count only once
		 * against the distinct-site budget. */
		NsNkCopyDsisrForceAdmitState s1 = NsNkCopyDsisrForceAdmitObserve(0x500f4e68u);
		CHECK(s1.is_new_site, "first-ever observation of a site must be new");
		CHECK(s1.distinct_count == 1, "first observation must set distinct_count=1");
		CHECK(!s1.bound_exceeded, "single observation must not exceed the default bound");

		NsNkCopyDsisrForceAdmitState s2 = NsNkCopyDsisrForceAdmitObserve(0x500f4e68u);
		CHECK(!s2.is_new_site, "repeat hit of the same site must not be new");
		CHECK(s2.distinct_count == 1, "repeat hit must not grow distinct_count");

		NsNkCopyDsisrForceAdmitState s3 = NsNkCopyDsisrForceAdmitObserve(0x500f4e6cu);
		CHECK(s3.is_new_site, "a different site must be new");
		CHECK(s3.distinct_count == 2, "a second distinct site must grow distinct_count to 2");
	}

	{
		/* Round-2 red-team fix: exercise the actual max_sites boundary and the
		 * off-by-one, not just "one observation doesn't exceed the bound" --
		 * a wrong `>` vs `>=` in NsNkCopyDsisrForceAdmitObserve's
		 * bound_exceeded expression would still pass every check above this
		 * block. NsNkCopyDsisrForceAdmitObserve's state is a function-local
		 * static shared across this whole test process, so this continues
		 * from wherever the repeat-hit block above left off (distinct_count
		 * == 2, from 0x500f4e68 and 0x500f4e6c) -- drive it forward using
		 * fresh, never-before-used site PCs from the table rather than
		 * assuming a count from zero. */
		const size_t max_sites = NsNkCopyDsisrForceAdmitMaxSites();
		CHECK(max_sites <= ns_nk_copy_dsisr_site_count - 2,
		      "test needs at least 2 unused site slots beyond max_sites; "
		      "table size or NS_M18_NK_COPY_DSISR_FORCE_ADMIT_MAX changed underneath this test");
		size_t distinct_count = 2; /* set by the repeat-hit block above */
		size_t site_idx = 2;       /* first two entries (index 0, 1) already consumed above */
		NsNkCopyDsisrForceAdmitState last = {};
		/* Drive distinct_count up to exactly max_sites: must never report
		 * bound_exceeded at or before the boundary. */
		while (distinct_count < max_sites) {
			last = NsNkCopyDsisrForceAdmitObserve(ns_nk_copy_dsisr_sites[site_idx].pc);
			CHECK(last.is_new_site, "boundary-drive site must be new (never repeated in this test)");
			++site_idx;
			++distinct_count;
			CHECK(last.distinct_count == distinct_count, "distinct_count must track 1:1 with new sites");
			CHECK(!last.bound_exceeded, "bound must not be exceeded at or below max_sites");
		}
		CHECK(last.distinct_count == max_sites, "must have driven distinct_count to exactly max_sites");
		CHECK(!last.bound_exceeded, "distinct_count == max_sites is NOT exceeded (must be strictly greater)");
		/* One more distinct site: the exact (max_sites + 1)th observation
		 * must be the one that flips bound_exceeded true. */
		NsNkCopyDsisrForceAdmitState over = NsNkCopyDsisrForceAdmitObserve(ns_nk_copy_dsisr_sites[site_idx].pc);
		CHECK(over.is_new_site, "the (max_sites+1)th site must still be new");
		CHECK(over.distinct_count == max_sites + 1, "distinct_count must be max_sites+1 at the boundary");
		CHECK(over.bound_exceeded, "distinct_count == max_sites+1 MUST flip bound_exceeded true");
	}

	{
		/* Round-2 red-team fix: the per-(site, page) repeat-fault stop. Uses a
		 * site PC not touched by the two blocks above (0x500f4e90, later in
		 * the table) since NsNkCopyDsisrForceAdmitTrackRepeat's state is also
		 * a function-local static shared across this test process, keyed by
		 * site index -- an already-exercised site would carry no state here
		 * regardless (repeat tracking is independent per site), but a fresh
		 * PC keeps this block's intent obvious on its own. */
		const uint32_t site_pc = 0x500f4e90u;
		const uint32_t page_a = 0x00100000u;
		const uint32_t page_b = 0x00200000u;

		NsNkCopyDsisrRepeatFaultState r1 =
			NsNkCopyDsisrForceAdmitTrackRepeat(site_pc, page_a | 0x88u, /*faulted=*/true);
		CHECK(!r1.repeat_fault_stop, "first fault at a page must not stop");
		CHECK(r1.page == page_a, "page must be page-aligned (low 12 bits masked off)");

		NsNkCopyDsisrRepeatFaultState r2 =
			NsNkCopyDsisrForceAdmitTrackRepeat(site_pc, page_a | 0x40u, /*faulted=*/true);
		CHECK(r2.repeat_fault_stop,
		      "second fault at the SAME page (different byte offset) with no intervening "
		      "success must stop -- page-aligned comparison, not exact-DAR");

		NsNkCopyDsisrRepeatFaultState r3 =
			NsNkCopyDsisrForceAdmitTrackRepeat(site_pc, page_b, /*faulted=*/true);
		CHECK(!r3.repeat_fault_stop,
		      "a fault at a DIFFERENT page must not stop, even with no intervening success");

		NsNkCopyDsisrRepeatFaultState r4 =
			NsNkCopyDsisrForceAdmitTrackRepeat(site_pc, page_b, /*faulted=*/false);
		CHECK(!r4.repeat_fault_stop, "a non-faulting access must never itself report a stop");

		NsNkCopyDsisrRepeatFaultState r5 =
			NsNkCopyDsisrForceAdmitTrackRepeat(site_pc, page_b, /*faulted=*/true);
		CHECK(!r5.repeat_fault_stop,
		      "after an intervening successful non-faulting access to the site, the same "
		      "page faulting again must NOT stop -- success clears the pending-fault memory");
	}

	if (failures == 0) {
		printf("ns_nk_copy_dsisr_trace_test: PASS (%zu sites, branch classification "
		       "and formatting verified)\n",
		       ns_nk_copy_dsisr_site_count);
		return 0;
	}
	fprintf(stderr, "ns_nk_copy_dsisr_trace_test: %d FAILURE(S)\n", failures);
	return 1;
}
