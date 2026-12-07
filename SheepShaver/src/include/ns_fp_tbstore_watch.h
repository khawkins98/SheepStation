/*
 *  ns_fp_tbstore_watch.h -- NS_FP_TBSTORE_WATCH: every 8-byte PPC FP store whose value is a
 *  25 MHz timebase reading held as a double, and whose target is in `low` (#1959 step 2).
 *
 *  WHY (technical).  #1959 step 1 (issuecomment-5809433107) decoded the corrupt 8 bytes in
 *  every locatable VM-on bomb victim -- four CFM `000b6e00` pool records at elem+0x18, one
 *  Memory Manager block header, the MM trash table -- as an integer-valued IEEE double that
 *  counts the 25 MHz timebase, 0.01-0.68 s before the bomb, bit-equal to the faulting thread's
 *  own f1 in three runs.  The writer is therefore PPC floating-point code storing a correctly
 *  computed "now" to the wrong place, and the exit dump cannot name its PC.  This watch logs
 *  each such store while the run is live, so the victim bytes can be matched to a store (PC,
 *  EA, base register, route) before the guest's first bomb-shaped DSErrCode.
 *
 *  WHY (plain).  Something writes the current time into memory that belongs to someone else,
 *  and the crash follows within a second.  This records every "current time" write that lands
 *  in low memory, and which instruction made it.
 *
 *  WHAT IT RECORDS.
 *    consulted  -- every stfd/stfdu/stfdx/stfdux the interpreter executes, split by route
 *                  (canonical DR=1 data transaction vs the flat accessor) and at the first
 *                  bomb-shaped DSErrCode.  This is the in-band witness.
 *    matched    -- those whose value has the TB-double shape (ns_fptb_is_tb_double).
 *    low        -- matched stores whose logical EA, or whose architectural PA when the paged
 *                  MMU can translate it, starts below 0x00eff000.  Each low store is one line
 *                  in the stream file (capped; the cap is reported, never silent).
 *    per-PC     -- a fixed table of the PCs that stored a TB double anywhere, with counts.
 *  Arming also sets ns_fptb_force_interp, which makes the AArch64 compiler DECLINE the four
 *  double-store forms (compile_one returns false before emitting), so every one of them runs
 *  through the interpreter handler this watch hooks.  jit_declined counts those declines.
 *
 *  WHAT IT DOES NOT SEE (blind_to).  stfs/stfsx (a single cannot hold this pattern); stvx and
 *  other vector stores; stmw/stw pairs that happen to write the same eight bytes; host code
 *  writing guest memory; stores before arming; a value whose shape is TB-like by accident
 *  (a double of 1.5 s is also e.g. the PPC words `4182000c 38000000`, so a match is a
 *  candidate, not proof of a timestamp).  A logged store is not proof of corruption: harm
 *  is judged offline against the same run's exit dump.
 *
 *  COST.  Off: a NULL-pointer test per interpreted FP store and one flag test per compiled
 *  word.  On: every double FP store is interpreted (timing-perturbing -- keep off any decision
 *  pair), a DSErrCode read per store, and per matched store a paged-MMU query and a table
 *  update; a buffered file line per low store.  Fixed static storage, CPU thread only.
 *
 *  ---- #1937 / #1959 step-3 EXTENSION: native mode, lanes, rings, crash-moment captures ----
 *
 *  WHY (technical).  #1959 step 2 (issuecomment-5814385657) ran this watch on 4 VM-on boots
 *  and got 0 bombs: none reached [SYSV] in 600 s, T1-T3 stalled near $FE06 call ~290k while
 *  the step-1 bombs happen near ~380k.  The decline above (every double store interpreted)
 *  plus host load kept the runs out of the window where the bombs occur, and #1937's leading
 *  hypothesis H1 is a wrong base or value ON THE NATIVE LANES, which a decline would remove
 *  from the run under test.  So a second mode keeps the JIT's own store:
 *    NS_FP_TBSTORE_MODE=native  compile_one does NOT decline.  Each of the eight 8-byte FP
 *        emitters (lfd/lfdu/lfdx/lfdux, stfd/stfdu/stfdx/stfdux) appends, AFTER its complete
 *        body, a call to a trampoline that saves and restores every host register, NZCV and
 *        FPSR and calls ns_fptb_hook_jit -- so the store under test is still the JIT's inline
 *        store, and the block's register cache and lazy CR0 are what they were.  Emitted only
 *        when armed at TRANSLATION time; unarmed codegen is byte-identical.
 *    NS_FP_TBSTORE_MODE unset / "decline"  the #1959 step-2 behaviour above, unchanged.
 *  In BOTH modes the extension adds, while armed:
 *    lanes   -- which engine executed each 8-byte FP access: cached (decode-cache
 *               interpreter; also the default when nothing tagged the access), interp
 *               (do_interpret), jit_bridge / ijit_bridge (a legacy / canonical block handed the
 *               word to the inline interpreter; in decline mode every stfd arrives this way),
 *               jit / ijit (native, native mode only).  Each lane counts every access it saw
 *               (its in-band witness); a lane with none prints NOT-LIVE (UNMEASURED).
 *    rings   -- the last NS_FPTB_XRING TB-shaped (ns_fptb_is_tb_double) stores, any target,
 *               and the last NS_FPTB_XRING TB-shaped lfd loads, each with lane, pc, guest LR,
 *               base register NUMBER (r1 flagged as the stack), base value, EA and bits.
 *    T1      -- #1937 CFM shape: prepared DSI at either observed fault instruction
 *               (0x500e4d08/0x500e02f8) with DAR beyond logical memory, excluding ROM.
 *               The first VM-on capture saw 589 CFM-PC DSIs and 600 high-DAR DSIs on a
 *               healthy boot, so neither broad predicate can spend the one-shot image.
 *    T2      -- #1959 vector-table CHK shape: in do_interpret's arena lane, r24 enters at
 *               0..4 and progresses monotonically to 0x10 (68k chk.w PC=0x0e).  The
 *               first VM-on capture saw 776696 r24-high-to-low edges on a healthy boot.
 *    At a trigger: all GPRs/FPRs/SPRs, 0x200 bytes at r1 (T1) or a7=r1 (T2), both rings;
 *    the FIRST trigger of each kind also writes one synchronous RAM image
 *    (NS_FP_TBSTORE_RAMDUMP=<prefix> -> <prefix>.t1.bin / .t2.bin, own once-guards), and the
 *    run CONTINUES so $AF0 and the alert still score.  The first NS_FPTB_TRIGGER_LOG of each
 *    kind are printed, later ones counted.
 *  WHY (plain).  The first version made every "store a double" run slowly, the runs never
 *  reached the crash, and the slow path may hide the bug.  This version watches the fast
 *  path itself, and takes a picture of memory the moment the guest trips over a bad pointer.
 *
 *  WHAT THE EXTENSION DOES NOT ESTABLISH.
 *    - Native mode still perturbs timing: every native 8-byte FP access pays a ~200-
 *      instruction trampoline call, and a trigger image stalls the CPU thread for a 256 MiB
 *      write.  Not a rate arm; not to be pooled with unarmed runs; off any decision pair.
 *    - A native store is observed AFTER it completed; an interpreter store is observed
 *      BEFORE it commits (an attempt, see ppc-execute.cpp).  A native access whose host
 *      access faulted and was backpatched to the MMIO thunk records whatever value register
 *      the thunk left.  Blocks compiled before arming carry no note (arming precedes the
 *      first compile).  For a native access r1 is reported only when rA == 1 (the JIT keeps
 *      GPRs in host registers, so the RSTATE copy may be stale): r1_ok=0 otherwise.
 *    - Blind, as above, to stw/stmw word pairs, stvx, dcbz, host writes; T1 sees only DSIs
 *      that reach the two interpreter FaultPrepared sites; T2 only arena instructions
 *      do_interpret executes (a T2 zero with t2_arena_insns_checked=0 is UNMEASURED).
 *    - Trigger memory reads use the flat NATMEM view (guest physical), not NATMEM_EMU.
 *    - Lane attribution rests on a (lane << 32 | pc) tag honoured only when its pc equals
 *      the accessing pc, so a tag left by a nonlocal exit cannot relabel another PC.
 */
#ifndef NS_FP_TBSTORE_WATCH_H
#define NS_FP_TBSTORE_WATCH_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NS_FPTB_LOW_END      0x00eff000u  /* same `low` as NS_LOWMEM_WRITE_OBS */
#define NS_FPTB_TB_HZ        25000000.0   /* [VCLK] tb_freq on this arm */
#define NS_FPTB_MIN_TICKS    12500000ull  /* 0.5 s at 25 MHz */
#define NS_FPTB_MAX_TICKS    30000000000ull /* 1200 s at 25 MHz: past every capped run */
#define NS_FPTB_PC_SLOTS     4096
#define NS_FPTB_RING         1024
#define NS_FPTB_FILE_CAP     1000000u     /* low-store lines written to the stream file */

/* route: how the store reached memory.  NATIVE (native mode only) = the JIT's inline store. */
enum { NS_FPTB_ROUTE_FLAT = 0, NS_FPTB_ROUTE_CANONICAL = 1, NS_FPTB_ROUTE_NATIVE = 2,
       NS_FPTB_ROUTES = 3 };

/* Extension constants (see the header comment). */
#define NS_FPTB_XRING        64            /* last-N TB-shaped stores and loads, any target */
#define NS_FPTB_CFM_FAULT_A  0x500e4d08u   /* #1937 Q1c */
#define NS_FPTB_CFM_FAULT_B  0x500e02f8u   /* #1937 O1 */
#define NS_FPTB_LOGICAL_END  0x3fef9000u   /* VM-on logical space end (#1653) */
/* #2027 saw 75 benign BlockMove DSIs reading ROM.  #2040's first VM-on healthy boot saw
 * 589 CFM-PC DSIs, so T1 needs BOTH the known consumer PC and a non-ROM high DAR. */
#define NS_FPTB_ROM_LO       0x50000000u
#define NS_FPTB_ROM_HI       0x51000000u
#define NS_FPTB_R24_LOW      0x1002u       /* r24 = 68k PC + 2 while a 68k word executes */
#define NS_FPTB_STACK_BYTES  0x200u
#define NS_FPTB_R24_HIST     32
#define NS_FPTB_TRIGGER_LOG  16            /* full trigger records printed per kind */

enum {
	NS_FPTB_LANE_CACHED = 0,
	NS_FPTB_LANE_INTERP = 1,
	NS_FPTB_LANE_JIT_BRIDGE = 2,
	NS_FPTB_LANE_IJIT_BRIDGE = 3,
	NS_FPTB_LANE_JIT = 4,
	NS_FPTB_LANE_IJIT = 5,
	NS_FPTB_LANES = 6
};
enum { NS_FPTB_STORE = 0, NS_FPTB_LOAD = 1, NS_FPTB_KINDS = 2 };
enum { NS_FPTB_T1 = 0, NS_FPTB_T2 = 1, NS_FPTB_TRIGGERS = 2 };
#define NS_FPTB_T1_BY_PC  1u
#define NS_FPTB_T1_BY_DAR 2u

/* NS_FP_TBSTORE_MODE: 0 = decline (unset, empty or "decline"), 1 = native, -1 = refused
 * (anything else; the watch then does not arm, loudly).  Pure; exported for the unit test. */
static inline int ns_fptb_mode_parse(const char *v)
{
	if (!v || !*v)
		return 0;
	const char *d = "decline", *n = "native";
	int i = 0;
	while (v[i] && v[i] == d[i]) ++i;
	if (!v[i] && !d[i])
		return 0;
	i = 0;
	while (v[i] && v[i] == n[i]) ++i;
	if (!v[i] && !n[i])
		return 1;
	return -1;
}

/* T1 captures only the two exact #1937 CFM load sites with an out-of-range address.
 * A healthy VM-on boot has hundreds of CFM-PC and high-DAR DSIs separately; their overlap
 * at another site does not justify a one-shot RAM image.  This misses other CFM faults. */
static inline unsigned ns_fptb_t1_match(uint32_t fault_pc, uint32_t dar)
{
	if (fault_pc != NS_FPTB_CFM_FAULT_A && fault_pc != NS_FPTB_CFM_FAULT_B)
		return 0;
	if (dar < NS_FPTB_LOGICAL_END || (dar >= NS_FPTB_ROM_LO && dar < NS_FPTB_ROM_HI))
		return 0;
	return NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR;
}

/* T2 captures the known vector-table CHK path.  Normal VM-on startup repeatedly publishes
 * r24=0 and jumps back to high code.  Require a monotonic walk from r24<=4 through 0x10,
 * which is 68k chk.w at PC=0x0e (#1959).  This misses a direct jump to a later vector,
 * a non-monotonic route, or a wild transfer elsewhere in low memory. */
static inline int ns_fptb_t2_match(uint32_t prev_r24, uint32_t r24,
                                   uint32_t *entry_r24)
{
	const uint32_t no_entry = NS_FPTB_R24_LOW;
	if (r24 >= NS_FPTB_R24_LOW) {
		*entry_r24 = no_entry;
		return 0;
	}
	if (prev_r24 >= NS_FPTB_R24_LOW) {
		*entry_r24 = r24 <= 4u ? r24 : no_entry;
		return 0;
	}
	if (*entry_r24 < no_entry) {
		if (r24 <= *entry_r24 || r24 > 0x10u) {
			*entry_r24 = no_entry;
			return 0;
		}
		*entry_r24 = r24;
		if (r24 == 0x10u) {
			*entry_r24 = no_entry;
			return 1;
		}
	}
	return 0;
}

/* The eight 8-byte FP access forms: lfd 50, lfdu 51, stfd 54, stfdu 55, and XO31 lfdx 599,
 * lfdux 631, stfdx 727, stfdux 759.  Returns 0 for anything else. */
static inline int ns_fptb_op_is_fp8(uint32_t op, int *is_store, int *is_update, int *is_xform)
{
	const uint32_t opc = op >> 26;
	int st = 0, up = 0, x = 0;
	if (opc == 50u) { }
	else if (opc == 51u) up = 1;
	else if (opc == 54u) st = 1;
	else if (opc == 55u) { st = 1; up = 1; }
	else if (opc == 31u) {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		x = 1;
		if (xo == 599u) { }
		else if (xo == 631u) up = 1;
		else if (xo == 727u) st = 1;
		else if (xo == 759u) { st = 1; up = 1; }
		else return 0;
	} else
		return 0;
	if (is_store) *is_store = st;
	if (is_update) *is_update = up;
	if (is_xform) *is_xform = x;
	return 1;
}

/* The TB-double shape.  Sign clear; value an integer in [MIN_TICKS, MAX_TICKS].  Integer-valued
 * means every mantissa bit below the binary point is zero.  Pure; exported for the unit test
 * and its mutation check. */
static inline int ns_fptb_is_tb_double(uint64_t bits)
{
	if (bits >> 63)
		return 0;
	const uint32_t bexp = (uint32_t)(bits >> 52) & 0x7ffu;
	/* [2^23, 2^35) covers [1.25e7, 3e10]; everything else is out of range or not finite. */
	if (bexp < 1023u + 23u || bexp > 1023u + 34u)
		return 0;
	const uint32_t e = bexp - 1023u;                 /* 23..34 */
	const uint64_t frac = bits & ((1ull << 52) - 1ull);
	if (frac & ((1ull << (52u - e)) - 1ull))
		return 0;                                    /* has a fractional part */
	const uint64_t ival = ((1ull << 52) | frac) >> (52u - e);
	return ival >= NS_FPTB_MIN_TICKS && ival <= NS_FPTB_MAX_TICKS;
}

/* The integer the double holds (valid only when ns_fptb_is_tb_double(bits)). */
static inline uint64_t ns_fptb_ticks(uint64_t bits)
{
	const uint32_t e = (((uint32_t)(bits >> 52)) & 0x7ffu) - 1023u;
	return ((1ull << 52) | (bits & ((1ull << 52) - 1ull))) >> (52u - e);
}

/* The four double FP store forms: stfd (54), stfdu (55), stfdx (31/727), stfdux (31/759). */
static inline int ns_fptb_is_double_store_op(uint32_t op)
{
	const uint32_t opc = op >> 26;
	if (opc == 54u || opc == 55u)
		return 1;
	if (opc == 31u) {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		return xo == 727u || xo == 759u;
	}
	return 0;
}

/* The `low` test: the logical EA, or the architectural PA when one was obtained. */
static inline int ns_fptb_in_low(uint32_t ea, int pa_ok, uint32_t pa)
{
	return ea < NS_FPTB_LOW_END || (pa_ok && pa < NS_FPTB_LOW_END);
}

/* A DSErrCode value that latches the pre/post split (as NS_LOWMEM_WRITE_OBS). */
static inline int ns_fptb_af0_is_bomb(uint16_t v)
{
	return v != 0x0000u && v != 0xffffu;
}

/* One double FP access.  base = GPR(rA) or 0 for rA=0; pa/pa_ok only for matched stores.
 * The extension fields are zero for the step-2 interpreter store (memset by every caller):
 * kind STORE, lane CACHED unless tagged, base_ok/r1_ok set by the caller that knows them. */
typedef struct {
	uint32_t pc, op, ea, pa;
	uint64_t bits;
	uint32_t msr, r1, lr, base;
	int pa_ok;
	int route;
	int lane;      /* NS_FPTB_LANE_* */
	int kind;      /* NS_FPTB_STORE / NS_FPTB_LOAD */
	int base_ok;   /* 0 = the base value could not be recovered (native X-form update, rA==rB) */
	int r1_ok;     /* 0 = r1 not known at this site (native access with rA != 1) */
} ns_fptb_store_t;

/* The hook the interpreter calls for a double STORE (defined NULL in ppc-execute.cpp; set by
 * arming).  ns_fptb_hook_load: the same for a completed double LOAD (lfd forms). */
typedef void (*ns_fptb_hook_fn)(const ns_fptb_store_t *s);
extern ns_fptb_hook_fn ns_fptb_hook_ppc;
extern ns_fptb_hook_fn ns_fptb_hook_load;
/* Set by arming; the AArch64 compiler declines double FP stores while it is nonzero, and counts
 * each decline in ns_fptb_jit_declined (both defined in ppc-jit.cpp).  Native mode leaves it 0. */
extern int ns_fptb_force_interp;
extern unsigned long long ns_fptb_jit_declined;

/* ---- extension hooks.  Each hooked translation unit DEFINES its own pointer, so a binary
 * linking one of them without the recorder still links; the pointer stays NULL (= off). ---- */

/* ppc-jit.cpp: non-NULL at TRANSLATION time = native mode: emit the post-access note after each
 * 8-byte FP emitter.  ns_fptb_jit_native_sites counts the notes emitted (translation-time
 * witness that native mode actually instrumented code). */
extern ns_fptb_hook_fn ns_fptb_hook_jit;
extern unsigned long long ns_fptb_jit_native_sites;
/* ppc-jit.cpp: non-zero at TRANSLATION time = tag the inline-interpreter bridge's 8-byte FP
 * words with their lane (both modes). */
extern int ns_fptb_tag_bridge;

/* A CPU snapshot for a trigger, filled by the CPU-side caller. */
typedef struct {
	uint32_t gpr[32];
	uint64_t fpr[32];
	uint32_t pc, lr, ctr, cr, xer, msr, srr0, srr1, dar, dsisr;
} ns_fptb_cpu_snap;

typedef void (*ns_fptb_dsi_fn)(uint32_t dar, uint32_t dsisr, uint32_t fault_pc,
                               const ns_fptb_cpu_snap *snap);
/* hist: the last hist_n DISTINCT r24 values before this one, oldest first. */
typedef void (*ns_fptb_t2_fn)(uint32_t r24, uint32_t prev_r24, const uint32_t *hist,
                              unsigned hist_n, const ns_fptb_cpu_snap *snap);
typedef void (*ns_fptb_fatal_fn)(const char *site);
/* ppc-execute.cpp: the T1 hook (called only when the predicate matches), the abort-path report,
 * and the (lane << 32 | pc) tag that do_interpret and the JIT bridge set before the handler. */
extern ns_fptb_dsi_fn ns_fptb_hook_dsi;
extern ns_fptb_fatal_fn ns_fptb_hook_fatal;
extern volatile uint64_t ns_fptb_lane_tag;
/* ppc-cpu.cpp (do_interpret): the T2 hook.  Non-NULL is also do_interpret's armed flag for
 * its per-instruction lane tag; ns_fptb_t2_arena_insns counts the arena instructions the T2
 * predicate was evaluated on (T2's in-band witness). */
extern ns_fptb_t2_fn ns_fptb_hook_t2;
extern uint64_t ns_fptb_t2_arena_insns;

/* Host services for a trigger, supplied by the arming site (any member may be NULL). */
typedef struct {
	int (*read_guest)(uint32_t pa, void *dst, uint32_t n);   /* flat NATMEM view; 0 = ok */
	/* Write the whole guest RAM image to `path` synchronously; prints its own result line
	 * under `tag`. */
	void (*write_ram_image)(const char *path, const char *tag);
} ns_fptb_host_ops;

/* Reads NS_FP_TBSTORE_WATCH once.  Unset/empty/"0": disarmed, prints NOT-ARMED.  "1": armed,
 * stderr report only.  Anything else: armed, and the value is the stream-file path.  af0 reads
 * guest [$0AF0] (NULL = no bomb split, reported); tb reads the guest timebase (NULL = 0).
 * Also reads NS_FP_TBSTORE_MODE (decline|native; anything else refuses to arm) and
 * NS_FP_TBSTORE_RAMDUMP (trigger-image prefix); ops may be NULL (no trigger memory/images). */
int  ns_fptb_arm_from_env(uint16_t (*af0)(void), uint64_t (*tb)(void),
                          const ns_fptb_host_ops *ops);

void ns_fptb_note(const ns_fptb_store_t *s);
void ns_fptb_dsi(uint32_t dar, uint32_t dsisr, uint32_t fault_pc, const ns_fptb_cpu_snap *snap);
void ns_fptb_t2(uint32_t r24, uint32_t prev_r24, const uint32_t *hist, unsigned hist_n,
                const ns_fptb_cpu_snap *snap);
void ns_fptb_report(void);
void ns_fptb_fatal_report(const char *site);

/* Test seams. */
int      ns_fptb_arm_explicit(const char *path, uint16_t (*af0)(void), uint64_t (*tb)(void),
                              uint64_t (*clock_ms)(void));
void     ns_fptb_reset_for_test(void);
uint64_t ns_fptb_count(int what, int route, int pre_bomb_only); /* what: 0 consulted 1 matched 2 low */
uint64_t ns_fptb_file_lines(void);
uint64_t ns_fptb_file_dropped(void);
uint32_t ns_fptb_pc_count(uint32_t pc, uint32_t *low_count);
int      ns_fptb_bomb_latched(uint16_t *value, uint64_t *t_ms);
/* Extension seams: arm the lanes/rings/triggers (after ns_fptb_arm_explicit), and read back. */
void     ns_fptb_arm_ext_explicit(int native, const char *ram_prefix, const ns_fptb_host_ops *ops);
uint64_t ns_fptb_lane_seen(int lane, int kind);
uint64_t ns_fptb_lane_matched(int lane, int kind);
unsigned ns_fptb_xring_count(int kind);                  /* records held, <= NS_FPTB_XRING */
int      ns_fptb_xring_get(int kind, unsigned i_from_oldest, uint32_t *pc, uint32_t *ea,
                           uint64_t *bits, int *lane, uint32_t *base, int *ra);
uint64_t ns_fptb_trigger_count(int trig);
int      ns_fptb_image_written(int trig);
const char *ns_fptb_lane_name(int lane);

#ifdef __cplusplus
}
#endif

#endif /* NS_FP_TBSTORE_WATCH_H */
