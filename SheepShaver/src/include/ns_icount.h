/*
 *  ns_icount.h -- NS_ICOUNT_EXACT: an exact per-lane count of executed PPC instructions
 *                 (#1951, #1938 Stage C, first increment)
 *
 *  WHY (technical): the #1950/#1981 work counter (ns_virt_tick.h) counts one unit per JIT
 *  block BODY, per cached-interpreter BLOCK, per ijit SESSION and per do_interpret
 *  INSTRUCTION.  Those units are deterministic but not equal amounts of guest work, so guest
 *  time paced on them runs at a different rate in each lane.  QEMU's icount and Dolphin's
 *  block-exact timing (dolphin#3601) pace on instructions instead.  This header adds that
 *  quantity beside the work units, counted in every lane, without changing what any clock
 *  reads.  Pacing on it is the NEXT increment; nothing here re-paces anything.
 *  WHY (plain): before time can be charged per instruction, every engine has to agree on how
 *  many instructions ran.  This makes them count, and checks that they agree.
 *
 *  THE UNIT.  One unit = one PPC instruction whose semantics were carried out, in any lane:
 *    lane 0 legacy JIT   native code reached the instruction's exit (or ran past it), or the
 *                        inline interpreter bridge (ppc_jit_interp_one) executed it.  Charged
 *                        at every BLOCK EXIT with a compile-time constant (see below).
 *    lane 1 cached       one decode-cache handler call in the skip_jit loop.
 *    lane 2 ijit         the canonical immediate-use A64 blocks; same exit charging as lane 0.
 *    lane 3 interp       one do_interpret handler call (ii->execute).
 *  NOT counted, in any lane: an instruction handed back without being executed, so that the
 *  lane which does execute it counts it once -- the JIT entry-poll return, the Mixed Mode LR
 *  bit-0 bail in blr/bclr, the arena EmulOp bridge exit (taken before the raise stub runs),
 *  chain-break / NK-gap splits, the zero-word stop, an ISI at fetch, the interpreter's own
 *  EmulOp bridge `continue`.
 *  An instruction whose handler raised an exception IS counted (the handler ran); on the JIT
 *  that only happens inside the inline interpreter bridge, which is charged the same way.
 *
 *  JIT CHARGING (ppc-jit.cpp emit_icount_exit).  A legacy or canonical block is STRAIGHT-LINE:
 *  every branch that is taken leaves the block (backward targets always did; the forward
 *  lookup find_forward_code_for_pc() only knows words already compiled, so it never finds a
 *  forward target -- the #1938 "forward intra-block branch" gap does not occur in this JIT,
 *  and armed the lookup is also forced empty so it cannot start to).  Then the number of
 *  instructions executed on reaching any exit is known when that exit is emitted, and the
 *  exit adds it to `total` and to its lane.  Nothing is charged
 *  at entry, so DR/arena blocks -- which skip the entry spcflags poll on purpose -- are
 *  charged exactly like every other block, and a chained entry needs no charge of its own.
 *  Host SIGSEGV service (MMIO, NK-window split, EDP fastmem) resumes INSIDE the block, so it
 *  is not an exit.  The canonical scalar terminator's fast arm jumps FORWARD to a
 *  continuation (never over an instruction), so the block stays straight-line.
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *    - It does not re-pace any clock; TB/DEC/tick still follow their current switches.
 *    - `total` equals the sum of the lanes by construction at every site (each site adds to
 *      both); the sum check catches a site that bypasses one of them, not a wrong charge.
 *      The charge itself is checked by the verify oracle below and by the JIT harness lane
 *      (make test-jit-icount), which requires the interpreter and the JIT to report the same
 *      count for every vector.
 *    - Verify mode turns block chaining and the jump-cache probes OFF, so the oracle sees one
 *      block per dispatch.  Those exits share the charging code of the ordinary exits but
 *      are not themselves oracle-checked.
 *    - The oracle only checks blocks it can replay safely (see NS_ICOUNT_EXACT=verify below);
 *      stores, FP, system and I/O instructions make a block ineligible, and those counts
 *      stand on the harness lane and on construction.
 *
 *  NS_ICOUNT_EXACT=verify.  Counting as above, plus, every NS_ICOUNT_VERIFY_STRIDE-th legacy
 *  JIT dispatch (default 256; at most NS_ICOUNT_VERIFY_N checks, 0 = no cap) whose block is
 *  replay-safe (ppc-cpu.cpp ns_icount_replay_safe_op), the dispatcher
 *  snapshots the registers, runs the block, snapshots again, restores the pre-state and
 *  single-steps the interpreter over the same words.  The oracle count is the step at which
 *  the interpreter's registers equal the JIT's post-state.  A different count is a MISMATCH;
 *  no matching step at all is DIVERGED (a semantic difference or an unreplayable block, not a
 *  count error).  The JIT's post-state is always what the run continues with.
 *
 *  Unarmed, nothing is emitted in generated code and every C site pays one predicted
 *  not-taken load and branch.  The switch is read before the first JIT compile
 *  (ppc_jit_aarch64_init and execute() depth 1).  An arming after compiles began would leave
 *  blocks without exit charges; it is not refused, but every receipt then says LATE-ARM so
 *  the undercount cannot be read as a result.
 */
#ifndef NS_ICOUNT_H
#define NS_ICOUNT_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "ns_virt_tick.h"   /* the lane numbering (NS_VIRT_TICK_LANE_*) is shared */

enum ns_icount_mode {
	NS_ICOUNT_OFF     = 0,
	NS_ICOUNT_COUNT   = 1,
	NS_ICOUNT_VERIFY  = 2,
	NS_ICOUNT_INVALID = 3   /* present but not recognised: the caller refuses */
};

/* NS_ICOUNT_EXACT: "1"/"on" count, "verify" count + oracle; unset, empty, "0" and "off" are
 * off.  Anything else is INVALID rather than silently off, so a typo cannot run an unarmed
 * boot that its operator believes was counted. */
static inline enum ns_icount_mode ns_icount_parse_mode(const char *s)
{
	if (!s || !*s || strcmp(s, "0") == 0 || strcmp(s, "off") == 0)
		return NS_ICOUNT_OFF;
	if (strcmp(s, "1") == 0 || strcmp(s, "on") == 0)
		return NS_ICOUNT_COUNT;
	if (strcmp(s, "verify") == 0)
		return NS_ICOUNT_VERIFY;
	return NS_ICOUNT_INVALID;
}

/* Decimal in [lo, hi].  Returns 0 when unset/empty (out untouched), 1 when parsed, -1 when
 * malformed or out of range. */
static inline int ns_icount_parse_u64(const char *s, uint64_t lo, uint64_t hi, uint64_t *out)
{
	if (!s || !*s)
		return 0;
	if (!(s[0] >= '0' && s[0] <= '9'))
		return -1;
	char *end = NULL;
	errno = 0;
	const unsigned long long v = strtoull(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v < lo || v > hi)
		return -1;
	*out = (uint64_t)v;
	return 1;
}

#ifdef __cplusplus
/* Runtime state, CPU-thread-owned.  The JIT captures the addresses of `total` and `lane[]` at
 * compile time and emits loads/stores against them, so these two fields must keep their
 * offsets: append new fields after them only.  Other threads may read for reports, and then
 * only approximately.  A function-local static in an `inline` (external-linkage) accessor
 * gives one instance across translation units -- ns_virt_tick.h records the first-build bug a
 * `static inline` accessor caused (each TU armed its own copy). */
struct ns_icount_rt {
	uint64_t total;
	uint64_t lane[NS_VIRT_TICK_LANE_N];
	int      armed;           /* counting (count or verify) */
	int      verify;          /* verify-mode oracle on */
	int      late_arm;        /* armed after JIT compiles had begun: counts are incomplete */
	uint64_t v_stride;        /* check every Nth eligible dispatch */
	uint64_t v_budget;        /* at most this many checks (0 = no cap) */
	uint64_t v_eligible;      /* sampled dispatches (every v_stride-th), before the checks below */
	uint64_t v_checked;       /* oracle runs */
	uint64_t v_matched;       /* JIT count equals a replay step count */
	uint64_t v_ambiguous;     /* ...of which more than one step matched (e.g. `b .`) */
	uint64_t v_mismatch;      /* replay matched at a different step count */
	uint64_t v_diverged;      /* no replay step reproduced the JIT post-state */
	uint64_t v_unsafe;        /* replay stopped before a load it may not repeat */
	uint64_t v_skip_words;    /* dispatches refused: a word outside the replay whitelist */
	uint64_t v_skip_scope;    /* dispatches refused: VM shadow live / unknown block length */
	uint64_t v_insns;         /* instructions covered by matched checks */
};

inline ns_icount_rt *ns_icount_state(void)
{
	static ns_icount_rt s;
	return &s;
}

static inline bool ns_icount_armed(void)
{
	return __builtin_expect(ns_icount_state()->armed != 0, 0);
}

static inline bool ns_icount_verify(void)
{
	return __builtin_expect(ns_icount_state()->verify != 0, 0);
}

/* Add n executed instructions on `lane` (CPU thread; call only when armed). */
static inline void ns_icount_add(int lane, uint64_t n)
{
	ns_icount_rt *s = ns_icount_state();
	s->lane[lane] += n;
	s->total += n;
}

static inline uint64_t ns_icount_lane_sum(const ns_icount_rt *s)
{
	uint64_t t = 0;
	for (int i = 0; i < NS_VIRT_TICK_LANE_N; i++)
		t += s->lane[i];
	return t;
}

/* [ICOUNT] receipt.  `mismatches=` is a number only when the oracle ran at least once;
 * count-only prints `unverified`, and verify with zero checks prints `VOID(checked=0)`,
 * because a zero with no check behind it is not a result. */
inline void ns_icount_report(const char *when)
{
	const ns_icount_rt *s = ns_icount_state();
	if (!s->armed)
		return;
	const uint64_t sum = ns_icount_lane_sum(s);
	char mm[48];
	if (!s->verify)
		snprintf(mm, sizeof mm, "unverified");
	else if (s->v_checked == 0)
		snprintf(mm, sizeof mm, "VOID(checked=0)");
	else
		snprintf(mm, sizeof mm, "%llu", (unsigned long long)s->v_mismatch);
	fprintf(stderr, "[ICOUNT] when=%s total=%llu per_lane=jit:%llu,cached:%llu,ijit:%llu,"
	        "interp:%llu sum=%s mismatches=%s",
	        when, (unsigned long long)s->total,
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_JIT],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_CACHED],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_IJIT],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_INTERP],
	        sum == s->total ? "OK" : "MISMATCH", mm);
	if (s->verify)
		fprintf(stderr, " checked=%llu matched=%llu ambiguous=%llu diverged=%llu unsafe=%llu "
		        "eligible=%llu skip_words=%llu skip_scope=%llu insns_checked=%llu stride=%llu",
		        (unsigned long long)s->v_checked, (unsigned long long)s->v_matched,
		        (unsigned long long)s->v_ambiguous, (unsigned long long)s->v_diverged,
		        (unsigned long long)s->v_unsafe, (unsigned long long)s->v_eligible,
		        (unsigned long long)s->v_skip_words, (unsigned long long)s->v_skip_scope,
		        (unsigned long long)s->v_insns, (unsigned long long)s->v_stride);
	if (s->late_arm)
		fprintf(stderr, " LATE-ARM(counts incomplete)");
	fprintf(stderr, "\n");
	fflush(stderr);
}

inline void ns_icount_report_at_exit(void)
{
	ns_icount_report("exit");
}

/* Read NS_ICOUNT_EXACT once.  `compiles_so_far` is the number of JIT blocks already compiled
 * (0 from the JIT's own init); arming with a nonzero value is reported LATE-ARM because those
 * blocks were emitted without exit charges.  Idempotent. */
inline void ns_icount_arm_once(uint64_t compiles_so_far)
{
	static int done = 0;
	if (done)
		return;
	done = 1;
	const char *mode = getenv("NS_ICOUNT_EXACT");
	const enum ns_icount_mode m = ns_icount_parse_mode(mode);
	if (m == NS_ICOUNT_INVALID) {
		fprintf(stderr, "[ICOUNT] FATAL NS_ICOUNT_EXACT=%s is not recognised (1, on, verify; "
		        "unset, 0 or off mean off) -- refusing to guess\n", mode);
		exit(2);
	}
	if (m == NS_ICOUNT_OFF)
		return;
	ns_icount_rt *s = ns_icount_state();
	s->v_stride = 256;
	s->v_budget = 0;
	if (m == NS_ICOUNT_VERIFY) {
		const char *st = getenv("NS_ICOUNT_VERIFY_STRIDE");
		const char *bu = getenv("NS_ICOUNT_VERIFY_N");
		if (ns_icount_parse_u64(st, 1, 1000000000ull, &s->v_stride) < 0 ||
		    ns_icount_parse_u64(bu, 0, 1000000000000ull, &s->v_budget) < 0) {
			fprintf(stderr, "[ICOUNT] FATAL NS_ICOUNT_VERIFY_STRIDE=%s / NS_ICOUNT_VERIFY_N=%s "
			        "must be decimal (stride >= 1; N >= 0, 0 = no cap)\n",
			        st ? st : "(unset)", bu ? bu : "(unset)");
			exit(2);
		}
		s->verify = 1;
	}
	s->late_arm = compiles_so_far != 0;
	s->armed = 1;
	atexit(ns_icount_report_at_exit);
	fprintf(stderr, "[ICOUNT] ARMED mode=%s unit=executed-PPC-instruction lanes=jit,cached,ijit,"
	        "interp jit_charge=per-exit-constant%s%s\n",
	        m == NS_ICOUNT_VERIFY ? "verify" : "count",
	        m == NS_ICOUNT_VERIFY ? " chaining=off btb=off" : "",
	        s->late_arm ? " LATE-ARM(blocks compiled before arming carry no charge)" : "");
	if (m == NS_ICOUNT_VERIFY)
		fprintf(stderr, "[ICOUNT] verify stride=%llu budget=%llu%s (single-step interpreter "
		        "oracle on replay-safe legacy JIT blocks)\n",
		        (unsigned long long)s->v_stride, (unsigned long long)s->v_budget,
		        s->v_budget ? "" : "(no cap)");
	fflush(stderr);
}
#endif /* __cplusplus */

#endif /* NS_ICOUNT_H */
