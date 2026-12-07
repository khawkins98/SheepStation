/*
 * #1170 Task-1.0 diagnostic: real DSISR capture at first fault, for each of
 * the 57 admitted NanoKernel copy-family sites, plus a bit-exact prediction
 * of which of the two live completion branches the guest's own NK code takes.
 *
 * This is read-only instrumentation, not the fault-chain implementation:
 * it observes an already-applied GuestDsiLiveDeliveryPlan (never constructs
 * or mutates one) and only ever prints. Default-off
 * (NS_M18_NK_COPY_DSISR_TRACE=1); a single getenv() memoized to a static bool
 * makes the disabled path one branch, zero guest-visible effect.
 *
 * Why classify from DSISR instead of probing a subsequent guest PC: the ROM's
 * own dispatcher decides between the two branches with exactly one
 * instruction, `andis. r28,r31,0xc030` at guest PC 0x503135ac (r31 = DSISR,
 * loaded once at 0x503135a4 and never reloaded before the test) followed by
 * `bne 0x50313768` -- confirmed by direct capstone disassembly of the live
 * ROM, not inferred from a sink (design doc
 * docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md, S9.1-S9.2).
 * Reusing that exact bitmask on the DSISR value our own guest_dsi_live
 * machinery already captured faithfully determines the branch with the same
 * certainty a guest PC probe would, without the block-entry/chaining/arena
 * blind spots that make NS_PROBE_PC unreliable for this ROM region (see
 * SheepShaver/docs/DIAGNOSTICS.md's NS_PROBE_PC caveats). This is a
 * *prediction* computed from a real captured value against a verified ROM
 * fact, not a synthesized value and not (yet) a directly observed guest PC
 * transition -- the output says "predicted" so a reader cannot mistake it for
 * an independent PC-trace confirmation.
 */
#ifndef NS_NK_COPY_DSISR_TRACE_H
#define NS_NK_COPY_DSISR_TRACE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum class NsNkCopyDsisrBranch { HashMissSamePc, OpTablePc4 };

struct NsNkCopyDsisrSite {
	uint32_t pc, opcode;
	uint8_t width;
	bool write, update;
};

/* Closed, exact-match admission list -- NOT a PC range. Copied read-only from
 * the salvageable 57-site whitelist in ns_nk_copy_access.h
 * (branch fix/1170-native-copy-access, tip d375433c0; exact source words
 * pinned against retained boot4 SHA256
 * 3d357658e2ba8365773761fb8dffa8d8001c64551227c9e8e7bc2f1e00b84e16). Adding an
 * entry requires re-deriving it from the ROM disassembly, never from "this PC
 * looks adjacent" (CLAUDE.md S7 / design doc S1.1's anti-widening
 * requirement) -- this table is read-only reference data for diagnostic site
 * matching, it is not reused as an admission/gating mechanism here. */
static const NsNkCopyDsisrSite ns_nk_copy_dsisr_sites[] = {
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

static constexpr size_t ns_nk_copy_dsisr_site_count =
	sizeof(ns_nk_copy_dsisr_sites) / sizeof(ns_nk_copy_dsisr_sites[0]);

/* The two live ROM PCs this design's S9 pinned by direct disassembly of the
 * retained boot4 ROM image (same SHA256 as the site table above). Not a
 * general "DSI vector" model -- these are the two concrete branch targets of
 * the one `andis./bne` test at 0x503135ac that this diagnostic decodes. */
static constexpr uint32_t NS_NK_COPY_DSISR_HASHMISS_PC = 0x50313768u;
static constexpr uint32_t NS_NK_COPY_DSISR_OPTABLE_PC4_TAIL_PC = 0x503165a0u;

static inline bool NsNkCopyDsisrTraceRequested() {
	static const bool enabled = []() {
		const char *s = getenv("NS_M18_NK_COPY_DSISR_TRACE");
		return s && !strcmp(s, "1");
	}();
	return enabled;
}

/*
 * NS_M18_NK_COPY_DSISR_FORCE_ADMIT -- a RESEARCH INSTRUMENT, NOT the real
 * fault-chain admission gate (that is the not-yet-built NS_M18_NK_COPY_ACCESS
 * the design doc names). Distinct from NS_M18_NK_COPY_DSISR_TRACE above: the
 * trace hook only ever *reads* an already-taken canonical-DR1 path and is
 * always guest-behavior-neutral. This knob instead OVERRIDES admission --
 * when armed, it forces exactly one of the 57 whitelisted (pc, opcode) sites
 * into the canonical DR1 path even when the real admission predicate
 * (ppc_data_needs_canonical_dr1's `production_active`, see
 * ppc-execute.cpp) would have kept it on the ordinary flat/NATMEM route. That
 * IS a guest-visible behavior change (unlike the trace hook), and it exists
 * for exactly one purpose: observe the real DSISR that guest_dsi_live would
 * compute for that site, once. There is no real retry/completion contract
 * backing this override (Task-1.0 is diagnostic-only, not custody design), so
 * the caller (ppc-execute.cpp's PPC_CANONICAL_DR1_REQUIRE_COMPLETED macro)
 * MUST fail closed (abort with a full state dump) immediately after
 * recording one observation -- for a genuine fault AND for a non-fault
 * outcome alike -- rather than let the guest resume as though this were a
 * designed path. One armed boot therefore yields at most a handful of
 * observations before the process dies; that is the intended shape of this
 * instrument, not a bug to fix. Default-off, single getenv() memoized to a
 * static bool: unset, this is one branch with zero effect on any call site.
 */
static inline bool NsNkCopyDsisrForceAdmitRequested() {
	static const bool enabled = []() {
		const char *s = getenv("NS_M18_NK_COPY_DSISR_FORCE_ADMIT");
		return s && !strcmp(s, "1");
	}();
	return enabled;
}

/*
 * Round-2 broadened-coverage extension of the force-admit instrument above
 * (manifest.json's "next_step_options", option 2: "extend the instrument to
 * record-and-continue ... rather than fail-closed on the very first hit").
 * This changes the instrument's safety contract from "abort after exactly
 * one observation" to "abort after at most N *distinct* sites, or after a
 * bounded wall-clock window since the first observation, whichever comes
 * first" -- it does NOT remove the fail-closed abort, it only widens what one
 * armed boot can capture before that abort fires. The instrument still never
 * lets the guest reach a completion state it wasn't designed to have: the
 * bound is enforced on every single force-admitted hit (repeat hits of an
 * already-recorded site count against the same wall-clock window, and do not
 * buy extra distinct-site budget), and the process still terminates via
 * abort(), never via a designed exit.
 *
 * Why N distinct sites, not N total hits: a single site inside a copy loop
 * can fault far more than once per boot (each retry/each loop iteration is
 * its own force-admitted hit) with zero new information after the first --
 * capping on distinct sites is what actually buys broader table coverage per
 * boot; capping on raw hit count would mostly just re-observe the one or two
 * sites the guest happens to reach first, as manifest.json's prior single-
 * shot run already showed for 0x500f4e90.
 *
 * Why also a wall-clock bound, not distinct-site count alone: if the guest's
 * boot order never reaches N distinct sites (e.g. it parks or wedges after
 * touching only a handful), a distinct-site-only bound would let this
 * instrument hold the guest in an unowned, no-completion-contract state for
 * the rest of the run instead of failing closed promptly. The default (60s)
 * is chosen against this repo's own documented HD-boot time (~10s, CLAUDE.md
 * S3) with a generous margin so a healthy boot's real work is never
 * truncated, while still terminating this research instrument well inside
 * the 150s --timeout already used by the standing probe-boot recipe -- the
 * instrument's own abort, not a harness timeout, should be what ends the run.
 *
 * NS_M18_NK_COPY_DSISR_FORCE_ADMIT_MAX (default 8): max distinct sites to
 * observe before the fail-closed abort. Deliberately small (~14% of the
 * 57-site table) -- this is still a bounded research probe, not a general
 * replacement for the real (not-yet-built) fault-chain admission gate.
 * NS_M18_NK_COPY_DSISR_FORCE_ADMIT_TIMEOUT_S (default 60): wall-clock ceiling
 * from the first force-admitted observation, independent of distinct-site
 * count.
 */
static inline size_t NsNkCopyDsisrForceAdmitMaxSites() {
	static const size_t max_sites = []() -> size_t {
		const char *s = getenv("NS_M18_NK_COPY_DSISR_FORCE_ADMIT_MAX");
		long v = s ? strtol(s, nullptr, 10) : 8;
		if (v < 1) v = 1;
		if ((size_t)v > ns_nk_copy_dsisr_site_count) v = (long)ns_nk_copy_dsisr_site_count;
		return (size_t)v;
	}();
	return max_sites;
}

static inline long NsNkCopyDsisrForceAdmitTimeoutS() {
	static const long timeout_s = []() -> long {
		const char *s = getenv("NS_M18_NK_COPY_DSISR_FORCE_ADMIT_TIMEOUT_S");
		long v = s ? strtol(s, nullptr, 10) : 60;
		return v < 1 ? 1 : v;
	}();
	return timeout_s;
}

/* Result of observing one force-admitted hit against the bounded
 * record-and-continue state below. `is_new_site` is false for a repeat hit
 * of an already-recorded site (still counted against the wall-clock window,
 * never re-printed as a fresh observation). `bound_exceeded` means this
 * exact call is the one that must fail closed -- the caller must abort
 * without applying/completing this access. */
struct NsNkCopyDsisrForceAdmitState {
	bool is_new_site;
	bool bound_exceeded;
	size_t distinct_count;
	size_t max_sites;
	long elapsed_s;
	long timeout_s;
};

/* Bounded record-and-continue bookkeeping. Function-local statics (same
 * memoization pattern as the env-gate booleans above): one instance per
 * process, exactly matching this instrument's own single-process research
 * scope. Never resets mid-process -- the whole point is a per-boot ceiling. */
static inline NsNkCopyDsisrForceAdmitState NsNkCopyDsisrForceAdmitObserve(uint32_t pc) {
	static uint32_t observed_pcs[ns_nk_copy_dsisr_site_count];
	static size_t observed_count = 0;
	static time_t first_observation_time = 0;

	NsNkCopyDsisrForceAdmitState result = {};
	result.max_sites = NsNkCopyDsisrForceAdmitMaxSites();
	result.timeout_s = NsNkCopyDsisrForceAdmitTimeoutS();

	bool already_known = false;
	for (size_t i = 0; i < observed_count; ++i) {
		if (observed_pcs[i] == pc) { already_known = true; break; }
	}
	result.is_new_site = !already_known;

	const time_t now = time(nullptr);
	if (first_observation_time == 0) first_observation_time = now;
	result.elapsed_s = (long)(now - first_observation_time);

	if (!already_known && observed_count < ns_nk_copy_dsisr_site_count)
		observed_pcs[observed_count++] = pc;
	result.distinct_count = observed_count;

	result.bound_exceeded = observed_count > result.max_sites ||
		result.elapsed_s > result.timeout_s;
	return result;
}

/* Exact-PC lookup only (this is a diagnostic observer, not an admission
 * gate -- it never rejects or authenticates a transaction). Returns nullptr
 * for any PC outside the closed 57-site list. */
static inline const NsNkCopyDsisrSite *NsNkCopyDsisrFindSite(uint32_t pc) {
	for (const NsNkCopyDsisrSite &s : ns_nk_copy_dsisr_sites)
		if (s.pc == pc)
			return &s;
	return nullptr;
}

/* Exact (pc, opcode) match against the closed 57-site table above -- reuses
 * NsNkCopyDsisrFindSite rather than duplicating the table, and additionally
 * requires the opcode word to match so a stale/rebuilt ROM whose code moved
 * cannot silently force-admit an unrelated instruction that now happens to
 * sit at one of these addresses. Never widen this to a PC range or a
 * pc-only match: the whole point of Task-1.0 is that admission is granted to
 * exactly these 57 instructions and nothing adjacent. */
static inline bool NsNkCopyDsisrIsForcedSite(uint32_t pc, uint32_t opcode) {
	const NsNkCopyDsisrSite *site = NsNkCopyDsisrFindSite(pc);
	return site != nullptr && site->opcode == opcode;
}

/*
 * Round-2 red-team fix: a per-(site, page) repeat-fault stop, standing in for
 * the real Task-1a HTAB/PTE snapshot primitive (design doc S3/S4's "retry
 * without guest mapping production" stop condition) -- that real primitive
 * does not exist yet and building it is out of scope here. Measured directly
 * from the round-2 boot.log (rundir 20260906-114746.14153, commit 0da8c38c1,
 * BEFORE this fix and before the double-print bug fix above was applied):
 * 10,904 raw `[NK-COPY-DSISR]` lines, exactly 2x every per-site count (5090,
 * 5090, 210, 210, 152, 152) confirming the double-print bug accounts for all
 * of it -- so 5,452 real fault deliveries across the 6 distinct sites that
 * boot reached. Grouping the two heaviest sites' real (DAR>>12-deduped)
 * deliveries by page: site 0x500f4e90 hit 98 distinct pages (2,545 real
 * faults total) with its single worst page alone taking 431 of them; site
 * 0x500f4e94 hit 53 distinct pages (2,545 real faults total) with its worst
 * page alone taking 1,415. That is the opposite of "no pair ever repeats" --
 * the SAME (site, page) pair was hit over a thousand times in a row with no
 * intervening success, which is exactly the non-informative retry storm this
 * stop condition exists to cut short: the NK's hash-miss recovery is not
 * establishing a persistent mapping the way the design assumes, and letting
 * the instrument keep recording every one of those is not "broader
 * coverage", it is re-observing the same fact (this pair still doesn't
 * resolve) with zero new information after the first repeat.
 *
 * "Same pair" is PAGE-ALIGNED (4KB, PPC page granularity), not exact-DAR: a
 * real HTAB entry covers a whole page, so two faults at different bytes of
 * the same page are the same mapping-production question (this is also why
 * the grouping above is by page, not by exact address -- grouping by exact
 * DAR instead would have undercounted the 0x500f4e90 worst-page figure,
 * since its faults land at more than one distinct byte offset within that
 * page). Comparing exact DAR would undercount: an lswx/stswx string op that
 * advances a few bytes between retries would look like "a different pair"
 * under exact-DAR comparison even though it is hammering the same unmapped
 * page.
 *
 * The "intervening successful non-faulting access to that site" release
 * condition is tracked per SITE (not per site+page): a success at the site,
 * on any page, is evidence the site's own force-admitted path is not stuck
 * looping on an unmapped page, so it clears the pending-fault memory and
 * lets the next fault (even on a previously-seen page) count as a fresh
 * observation rather than an immediate repeat-stop.
 */
struct NsNkCopyDsisrRepeatFaultState {
	bool repeat_fault_stop;
	uint32_t page;
};

static inline NsNkCopyDsisrRepeatFaultState NsNkCopyDsisrForceAdmitTrackRepeat(
		uint32_t pc, uint32_t dar, bool faulted) {
	static uint32_t pending_fault_page[ns_nk_copy_dsisr_site_count];
	static bool has_pending_fault[ns_nk_copy_dsisr_site_count] = {};

	NsNkCopyDsisrRepeatFaultState result = {};
	const NsNkCopyDsisrSite *site = NsNkCopyDsisrFindSite(pc);
	if (!site) /* caller only invokes this for a confirmed forced site; be safe anyway. */
		return result;
	const size_t idx = (size_t)(site - ns_nk_copy_dsisr_sites);
	const uint32_t page = dar & 0xfffff000u; /* PPC page = 4KB, low 12 bits are the offset. */
	result.page = page;

	if (!faulted) {
		has_pending_fault[idx] = false;
		return result;
	}
	if (has_pending_fault[idx] && pending_fault_page[idx] == page) {
		result.repeat_fault_stop = true;
		return result;
	}
	has_pending_fault[idx] = true;
	pending_fault_page[idx] = page;
	return result;
}

/* Bit-exact reproduction of the ROM's own `andis. r28,r31,0xc030; bne
 * 0x313768` test at 0x503135ac (design doc S9.1/S9.2). `andis.` ANDs its
 * 16-bit immediate SHIFTED LEFT 16 (into the upper halfword) against the
 * register -- the real test is `dsisr & 0xc0300000`, not `dsisr & 0xc030`.
 * A prior version of this function used the unshifted mask and silently
 * misclassified every DSISR whose only set bits are in 0xc030's own
 * position (bits 16/17/26/27) rather than the real bits 0/1/10/11 the ROM
 * comment names -- caught 2026-09-06 from a real captured observation
 * (dsisr=0x40000000, bit 1 "no valid PTE found" per MRInts.s's own "check
 * DSISR for simple HTAB miss" comment) that the unshifted mask classified
 * as OpTablePc4 when it is actually HashMissSamePc. DSISR bits 0/1/10/11
 * set => hash-miss/same-PC retry; clear => falls through to the per-
 * register op-table that resumes at original-PC+4 (S9.3). This is the
 * FULL split Task-1.0 asks for -- there is no third outcome on this
 * specific test. */
static inline NsNkCopyDsisrBranch NsNkCopyDsisrClassify(uint32_t dsisr) {
	return (dsisr & 0xc0300000u) != 0 ? NsNkCopyDsisrBranch::HashMissSamePc
	                                  : NsNkCopyDsisrBranch::OpTablePc4;
}

static inline const char *NsNkCopyDsisrBranchName(NsNkCopyDsisrBranch b) {
	return b == NsNkCopyDsisrBranch::HashMissSamePc ? "hash-miss-same-pc(0x313768)"
	                                                 : "optable-pc-plus-4(fallthrough-0x3135ac)";
}

/* Pure formatting, independent of any CPU/emulator state -- lets the micro
 * test exercise the exact wire format without booting anything. `site` may
 * be nullptr (a fault at a PC that is not one of the 57 sites, kept for
 * completeness/debuggability even though the caller is only expected to
 * invoke this after already confirming site membership). Returns the number
 * of bytes written (excluding the terminator), matching snprintf's contract. */
static inline int NsNkCopyDsisrFormatLine(char *buf, size_t bufsz,
                                           uint32_t origin_pc, uint32_t opcode_observed,
                                           const NsNkCopyDsisrSite *site,
                                           uint32_t dsisr, uint32_t dar,
                                           uint32_t handler_pc) {
	const NsNkCopyDsisrBranch branch = NsNkCopyDsisrClassify(dsisr);
	return snprintf(buf, bufsz,
	        "[NK-COPY-DSISR] pc=%08x op=%08x pinned_op=%08x width=%u write=%d update=%d "
	        "dsisr=%08x dsisr_c030_shifted=%08x dar=%08x handler_pc=%08x branch=%s(predicted)",
	        origin_pc, opcode_observed, site ? site->opcode : 0u,
	        site ? (unsigned)site->width : 0u, site ? (int)site->write : -1,
	        site ? (int)site->update : -1, dsisr, dsisr & 0xc0300000u, dar, handler_pc,
	        NsNkCopyDsisrBranchName(branch));
}

/* Emits one line to stderr for a first-level DSI landing on an admitted copy
 * site. No-op (single getenv-memoized branch) when the env var is unset, and
 * a no-op when the PC is not one of the 57 sites -- this instrument only ever
 * reports on the exact set Task-1.0 was asked to cover. Called from the one
 * existing DSI-delivery-plan consumption point
 * (PPC_CANONICAL_DR1_REQUIRE_COMPLETED in ppc-execute.cpp); does not invent a
 * new fault-delivery path. */
static inline void NsNkCopyDsisrTraceOnFault(uint32_t origin_pc, uint32_t opcode,
                                              uint32_t dsisr, uint32_t dar,
                                              uint32_t handler_pc) {
	if (!NsNkCopyDsisrTraceRequested())
		return;
	const NsNkCopyDsisrSite *site = NsNkCopyDsisrFindSite(origin_pc);
	if (!site)
		return;
	char line[256];
	NsNkCopyDsisrFormatLine(line, sizeof(line), origin_pc, opcode, site, dsisr, dar, handler_pc);
	fprintf(stderr, "%s\n", line);
}

#endif /* NS_NK_COPY_DSISR_TRACE_H */
