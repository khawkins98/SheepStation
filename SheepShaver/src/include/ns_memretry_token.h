/*
 *  ns_memretry_token.h - #1621 Option 1: NK MemRetry routing keyed by an emulator-owned DAR token
 *  (NS_MEMRETRY_TOKEN_ROUTE, BEHAVIOUR gate; DEFAULT ON since #1883, =0 is a temporary opt-out;
 *  see ns_mrt_arm_decide below).
 *
 *  WHY (technical). With NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0 an arena DR=1 operand in
 *  [Bank0 top, RAM end) walks the HTAB and a miss is delivered as a DSI (handler 00f132c0).
 *  The NanoKernel's first-level DSI never pages: it re-executes the access inside an FDP
 *  "MemRetry" leaf (ROM 0x503158f8..0x50315edc, relocated to 00f158f8..00f15edc) with DR on,
 *  and `sc -3` resumes the arena at PC+4.  Paging happens only when that leaf access itself
 *  takes a NESTED DSI (MemRetryDSI, handler 00f135a0 -> 68k bus error -> ptch 420).  Our native
 *  lane serves non-arena DR=1 RAM flat (VM_DATA_NATMEM_DIRECT), so the retry always succeeds
 *  and the guest never pages (W2a / mini-M3 C: every band DSI resumes at pc+4, 0 completions).
 *  mini-M3 forced every leaf access with a band EA canonical; M3-band v1 showed that routing the
 *  NK's OWN reads of its KDP page (0fdfeecc from 00f15d34) the same way livelocks.  MSR[PR] and
 *  SPRG3 are identical for the two cases, so the emulator keeps its own record instead: when it
 *  delivers a DSI for an arena-PC scalar DR=1 operand it stores (DAR page, width, time), and a
 *  leaf access is routed only if its EA page equals that page.  The token is cleared the first
 *  time an arena instruction runs again (the rfi / `sc -3` return, or the 68k exception entry
 *  after a nested fault), with a bounded fallback (age and route count).
 *
 *  WHY (plain). The kernel retries the guest's failed memory access in a helper routine.  We
 *  make exactly that retry able to fault, and leave the kernel's other reads of its own data
 *  alone, by remembering which page the guest just faulted on.
 *
 *  Precedence (a matching token never overrides): live DBAT covering the span, then the
 *  #1620 EDP redirect window, then the token.  Only a NATMEM_DIRECT verdict is changed; a
 *  matched access that the classifier already sends CANONICAL_SLOW is counted, not changed.
 *
 *  Deliberate limits (do not widen without a new pre-registration):
 *   - Leaf PCs: exactly the 64 r19-relative load/store instructions of the MemRetry leaf table
 *     of ROM 9.0.1 v02.27 (decoded word by word by mini-M3, diag/1621-mini-m3 744e2ca07; evidence
 *     /Users/Shared/macemu/dumps/i1621-mini-m3-20260917/leaf-pcs.txt).  Another ROM places other
 *     code there; the ROM version is not checked.
 *   - Scalar only: the token is set only for a DSI whose access width is 1..8, and a leaf access
 *     matches only if its whole span lies in the token page (a page-straddling access is counted
 *     as straddle and keeps its verdict).
 *   - One token: a second arena DSI before the arena resumes replaces the first (superseded).
 *   - The token says nothing about WHICH instruction retries; any leaf access to that page while
 *     the token is live is routed.  It does not establish that the retry is the guest's access.
 */
#ifndef NS_MEMRETRY_TOKEN_H
#define NS_MEMRETRY_TOKEN_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "ns_apr_ext_bound.h"   /* #1883: ns_default_on_parse, shared with the past-RAM gates */

enum {
	NS_MRT_LEAF_LO = 0x00f158f8u,
	NS_MRT_LEAF_HI = 0x00f15edcu,                 /* inclusive: last leaf instruction */
	NS_MRT_ARENA_LO = 0x68000000u,
	NS_MRT_ARENA_HI = 0x68100000u,
	/* Bounded fallback.  WHY: if the arena never runs again (a wedge inside the NK) a live
	 * token would route every later leaf access to that page for the rest of the run.  The
	 * W2 trace measured ~78 non-arena instructions between the DSI and the arena resume, so
	 * one second and 32 routes are generous; an expiry is counted and first-printed. */
	NS_MRT_MAX_AGE_MS = 1000u,
	NS_MRT_MAX_ROUTES = 32u,
};

static inline bool ns_mrt_leaf_pc(uint32_t pc)
{
	if (pc - (uint32_t)NS_MRT_LEAF_LO > (uint32_t)(NS_MRT_LEAF_HI - NS_MRT_LEAF_LO) || (pc & 3u) != 0)
		return false;
	static const uint32_t leaves[64] = {
		0x00f158f8, 0x00f15900, 0x00f15908, 0x00f15914,
		0x00f15bec, 0x00f15bf8, 0x00f15c08, 0x00f15c14, 0x00f15c28, 0x00f15c34,
		0x00f15c48, 0x00f15c54, 0x00f15c68, 0x00f15c74, 0x00f15c84, 0x00f15c90,
		0x00f15c9c, 0x00f15cac, 0x00f15cb8, 0x00f15ccc, 0x00f15cdc, 0x00f15cec,
		0x00f15cf4, 0x00f15cfc, 0x00f15d08, 0x00f15d14, 0x00f15d1c, 0x00f15d28,
		0x00f15d34, 0x00f15d40, 0x00f15d48, 0x00f15d4c,
		0x00f15d74, 0x00f15d80, 0x00f15d90, 0x00f15da0, 0x00f15da8, 0x00f15db4,
		0x00f15dc4, 0x00f15dd4, 0x00f15de4, 0x00f15df4, 0x00f15e00, 0x00f15e08,
		0x00f15e14, 0x00f15e1c, 0x00f15e28, 0x00f15e38, 0x00f15e48, 0x00f15e50,
		0x00f15e58, 0x00f15e68, 0x00f15e70, 0x00f15e78, 0x00f15e80, 0x00f15e8c,
		0x00f15e94, 0x00f15e9c, 0x00f15ea4, 0x00f15eac, 0x00f15eb8, 0x00f15ec4,
		0x00f15ed8, 0x00f15edc,
	};
	for (unsigned i = 0; i < 64; ++i)
		if (leaves[i] == pc)
			return true;
	return false;
}

static inline bool ns_mrt_arena_pc(uint32_t pc)
{
	return pc >= (uint32_t)NS_MRT_ARENA_LO && pc < (uint32_t)NS_MRT_ARENA_HI;
}

typedef struct NsMrtToken {
	bool live;
	uint32_t page;       /* DAR & ~0xfff */
	uint32_t dar;
	uint32_t width;
	uint32_t fault_pc;   /* arena PC of the faulting operand */
	uint64_t set_ms;
	uint32_t routes;     /* leaf accesses routed under this token */
} NsMrtToken;

/* ---- token set (DSI delivery) --------------------------------------------------------- */
typedef enum NsMrtSet {
	NS_MRT_SET_IGNORED_NOT_ARENA = 0,   /* the faulting PC is not an arena PC (e.g. a nested leaf DSI) */
	NS_MRT_SET_IGNORED_DR0,
	NS_MRT_SET_IGNORED_WIDTH,           /* width 0 or > 8: not a scalar operand */
	NS_MRT_SET_NEW,
	NS_MRT_SET_SUPERSEDED,              /* a live token was replaced before the arena resumed */
	NS_MRT_SET_KINDS
} NsMrtSet;

static inline NsMrtSet ns_mrt_on_dsi(NsMrtToken *t, uint32_t fault_pc, uint32_t msr, uint32_t width,
                                     uint32_t dar, uint64_t now_ms)
{
	if (!ns_mrt_arena_pc(fault_pc)) return NS_MRT_SET_IGNORED_NOT_ARENA;
	if ((msr & 0x10u) == 0) return NS_MRT_SET_IGNORED_DR0;
	if (width == 0 || width > 8) return NS_MRT_SET_IGNORED_WIDTH;
	const NsMrtSet kind = t->live ? NS_MRT_SET_SUPERSEDED : NS_MRT_SET_NEW;
	t->live = true;
	t->page = dar & ~0xfffu;
	t->dar = dar;
	t->width = width;
	t->fault_pc = fault_pc;
	t->set_ms = now_ms;
	t->routes = 0;
	return kind;
}

/* ---- token clear (first arena instruction after delivery) ------------------------------ */
typedef enum NsMrtResume {
	NS_MRT_RESUME_NONE = 0,       /* no live token */
	NS_MRT_RESUME_SAME_PC,        /* rfi retried the faulting instruction */
	NS_MRT_RESUME_PC_PLUS4,       /* `sc -3` skipped it: the MemRetry leaf completed flat */
	NS_MRT_RESUME_OTHER_PC,       /* e.g. the emulator exception entry after a nested fault */
	NS_MRT_RESUME_KINDS
} NsMrtResume;

static inline NsMrtResume ns_mrt_on_arena_insn(NsMrtToken *t, uint32_t pc)
{
	if (!t->live) return NS_MRT_RESUME_NONE;
	t->live = false;
	if (pc == t->fault_pc) return NS_MRT_RESUME_SAME_PC;
	if (pc == t->fault_pc + 4u) return NS_MRT_RESUME_PC_PLUS4;
	return NS_MRT_RESUME_OTHER_PC;
}

/* ---- routing decision (interpreter classifier and ijit scalar realm) ------------------- */
typedef enum NsMrtVerdict {
	NS_MRT_VERDICT_NATMEM_DIRECT = 0,
	NS_MRT_VERDICT_CANONICAL_SLOW,
	NS_MRT_VERDICT_OTHER
} NsMrtVerdict;

typedef enum NsMrtDecision {
	NS_MRT_NOT_CANDIDATE = 0,     /* gate off, not a leaf PC, pre-publish, DR=0, width 0 or > 8 */
	NS_MRT_NO_TOKEN,              /* leaf access with no live token: keeps its verdict */
	NS_MRT_EXPIRED,               /* token was live but past the bounded fallback: cleared, not routed */
	NS_MRT_EXCLUDED_DBAT,         /* a live DBAT covers the span */
	NS_MRT_EXCLUDED_EDP,          /* the #1620 EDP redirect owns the span */
	NS_MRT_UNMATCHED,             /* EA page differs from the token page (e.g. the NK's KDP reads) */
	NS_MRT_STRADDLE,              /* starts in the token page, ends outside it */
	NS_MRT_MATCHED_ALREADY_SLOW,  /* matched, but the classifier already walks it */
	NS_MRT_MATCHED_OTHER_REALM,   /* matched, verdict neither NATMEM_DIRECT nor CANONICAL_SLOW */
	NS_MRT_ROUTE,                 /* matched NATMEM_DIRECT -> CANONICAL_SLOW */
	NS_MRT_DECISIONS
} NsMrtDecision;

typedef struct NsMrtQuery {
	bool armed;
	bool shadow_published;
	bool dbat_covered;     /* caller: pml_live_span_dbat_translate(ea, width, msr) */
	bool edp_redirect;     /* caller: ns_edp_redirect_offset(ea, width) != -1 */
	uint32_t pc, msr, ea, width;
	NsMrtVerdict verdict;
	uint64_t now_ms;
} NsMrtQuery;

/* Cheap part: everything a caller must know before computing dbat_covered/edp_redirect. */
static inline bool ns_mrt_candidate(const NsMrtQuery *q)
{
	return q->armed && q->shadow_published && (q->msr & 0x10u) != 0 &&
	       q->width != 0 && q->width <= 8 && ns_mrt_leaf_pc(q->pc);
}

/* Pure: does not change the token. */
static inline NsMrtDecision ns_mrt_decide(const NsMrtToken *t, const NsMrtQuery *q)
{
	if (!ns_mrt_candidate(q)) return NS_MRT_NOT_CANDIDATE;
	if (!t->live) return NS_MRT_NO_TOKEN;
	if (q->now_ms - t->set_ms > (uint64_t)NS_MRT_MAX_AGE_MS || t->routes >= (uint32_t)NS_MRT_MAX_ROUTES)
		return NS_MRT_EXPIRED;
	if (q->dbat_covered) return NS_MRT_EXCLUDED_DBAT;
	if (q->edp_redirect) return NS_MRT_EXCLUDED_EDP;
	if ((q->ea & ~0xfffu) != t->page) return NS_MRT_UNMATCHED;
	if (((q->ea + q->width - 1u) & ~0xfffu) != t->page) return NS_MRT_STRADDLE;
	if (q->verdict == NS_MRT_VERDICT_CANONICAL_SLOW) return NS_MRT_MATCHED_ALREADY_SLOW;
	if (q->verdict != NS_MRT_VERDICT_NATMEM_DIRECT) return NS_MRT_MATCHED_OTHER_REALM;
	return NS_MRT_ROUTE;
}

/* Side effects of a decision on the token: expiry clears it, a route is counted against the cap. */
static inline void ns_mrt_apply(NsMrtToken *t, NsMrtDecision d)
{
	if (d == NS_MRT_EXPIRED) t->live = false;
	else if (d == NS_MRT_ROUTE) ++t->routes;
}

/* True when the decision is a token match whose canonical transaction may take the unbacked
 * conversion (see ppc-execute.cpp): the routed case and the already-canonical case. */
static inline bool ns_mrt_matched(NsMrtDecision d)
{
	return d == NS_MRT_ROUTE || d == NS_MRT_MATCHED_ALREADY_SLOW;
}

/* NS_MINI_M3 / NS_M3_BAND refusal: any non-empty value other than "0". */
static inline bool ns_mrt_conflicting_env(const char *v)
{
	return v && *v && strcmp(v, "0") != 0;
}

/* ---- #1883: arming decision (default ON; table in ns_apr_ext_bound.h) ---------------------
 * NS_MEMRETRY_TOKEN_ROUTE resolves by ns_default_on_parse(e, "1", ...): unset -> ON (default),
 * "1" -> ON (env), "0" -> OFF (temporary opt-out), anything else -> ON (default-unrecognised-env).
 *
 * The NS_MINI_M3 / NS_M3_BAND refusal (exit 2) is KEPT for an explicit NS_MEMRETRY_TOKEN_ROUTE=1,
 * exactly as before.  Under the default it YIELDS instead (routing off, tracker per the floor):
 * those two envs have no reader on main (branch-only mini-M3 / M3-band), so a default must not
 * turn a branch arm that sets one of them into an exit(2) its author never asked for.  WHAT THE
 * YIELD DOES NOT ESTABLISH: that the combination is safe -- it is still one arm, one rule; the
 * branch rule wins because it was the one asked for. */
typedef enum NsMrtArm {
	NS_MRT_ARM_OFF = 0,     /* =0 opt-out: no routing */
	NS_MRT_ARM_ROUTE,       /* routing armed */
	NS_MRT_ARM_REFUSE,      /* explicit =1 with a conflicting env: exit 2 (unchanged contract) */
	NS_MRT_ARM_YIELD        /* default ON with a conflicting env: no routing, printed */
} NsMrtArm;

static inline NsMrtArm ns_mrt_arm_decide(const char *route_env, bool conflicting, const char **source)
{
	if (!ns_default_on_parse(route_env, "1", source)) return NS_MRT_ARM_OFF;
	if (!conflicting) return NS_MRT_ARM_ROUTE;
	return strcmp(*source, "env") == 0 ? NS_MRT_ARM_REFUSE : NS_MRT_ARM_YIELD;
}

static inline const char *ns_mrt_decision_name(unsigned d)
{
	static const char *const n[NS_MRT_DECISIONS] = {
		"not_candidate", "no_token", "expired", "excluded_dbat", "excluded_edp", "unmatched",
		"straddle", "matched_already_slow", "matched_other_realm", "routed" };
	return d < NS_MRT_DECISIONS ? n[d] : "?";
}

/* ijit counters (ppc-jit.cpp), indexed by NsMrtDecision; they overlap the interpreter's because a
 * CANONICAL_SLOW ijit verdict re-executes in the interpreter. */
enum { NS_MRT_IJIT_SLOTS = NS_MRT_DECISIONS };

#endif
