/*
 *  Operation NewSheep diagnostic tooling — trajectory extension of qemu-memwatch-plugin.c.
 *  Not stock SheepShaver.
 *
 *  qemu-memwatch-traj-plugin.c — multi-range memory TRAJECTORY oracle.
 *
 *  WHY: The original qemu-memwatch-plugin.c watches one address range per load.  The
 *  team works around the limit by spawning two plugin instances.  More critically it
 *  does not track OLD values, so you can only see individual stores, not transitions.
 *  This plugin fixes both:
 *    • Multiple watched ranges in one plugin load (up to MAX_RANGES).
 *    • Per-4-byte-cell "last seen" value table → on every store (or load) that changes
 *      a cell's value the plugin emits a TRAJECTORY line:
 *        [MEMWATCH-TRAJ] seq=N addr=0xAAAAAAAA old=0xOOOOOOOO new=0xNNNNNNNN pc=0xPPPPPPPP sz=S
 *      "old" is "?" on first observation.
 *
 *  ARGS (all optional, but at least `addrs` or `addr` should be supplied):
 *    addrs=0xA[:0xB][,0xC[:0xD],...]
 *                         — comma-separated watched ranges.  Each entry is either
 *                           a single address (4-byte cell) or LO:HI (inclusive byte
 *                           range, rounded to 4-byte aligned cells).  Up to MAX_RANGES
 *                           entries; cells across all ranges must fit in MAX_CELLS.
 *    addr=0xLO[:0xHI]     — single-range alias (backward-compat with the original plugin)
 *    access=w|r|rw        — watch stores (default), loads, or both.  Loads are useful
 *                           to capture the initial value of a cell before any store.
 *    stopn=N              — exit QEMU after N trajectory events (0 = run to quit)
 *    max=N                — stop logging after N events (default 1000000)
 *    size=N               — only accesses of exactly N bytes (0 = any; default 0)
 *    nochange=1           — also log accesses that do NOT change the cell value
 *                           (every matching hit, not just transitions); default 0
 *    callsite=0xA[:0xB:..] — PC-EXECUTION-anchored CALLER + ARG capture (colon-separated
 *                           single PCs; NOT comma).  On each execution of a listed PC the
 *                           plugin reads LR (return addr = the CALLER) plus r3..r7 and emits
 *                             [CALLSITE] seq=N pc_qemu=0xVVVV hits=K lr=0xLLLL r3=.. .. r7=.. first|hit
 *                           Purpose: name WHO dispatches to a TVector-only routine that has
 *                           no static ROM caller (e.g. P=0x500dd560, the #101 CFM producer).
 *                           Line: [CALLSITE] .. lr=.. sp=.. toc=.. r3..r7 ..  (sp/toc are
 *                           sanity anchors: sp must be 16-byte aligned).  NOTE: if lr=0 the
 *                           routine was entered WITHOUT a linked call (not bl/bctrl) -- e.g. a
 *                           MixedMode/context-establishing dispatch -- so the caller is on the
 *                           stack linkage area, not in LR.  The line also carries ret0/ret1/ret2:
 *                           the PowerOpen stack-linkage saved-return chain ([sp+8], then up the
 *                           back-chain [sp]->[..+8]), which names the call chain even when lr=0.
 *                           A ROM caller PC transfers cross-rig (SS 0x50xxxxxx <-> QEMU virt
 *                           0xffcXXXXX), so the LR captured on the oracle is checkable on
 *                           HEAVY.  [CALLSITE-ARM] announces the armed set; armed-but-silent =
 *                           ORACLE TRUE-NEG.  Independent of the mem-watch path.  The line also
 *                           carries r27 (the RTOC+0x438 RD jump-table selector index at the
 *                           0x500ecac0 root-closure dispatcher; #101 root-closure trigger).
 *    callsite_prev_tb=1 — retain the immediately preceding translated block
 *                           leader for each selected callsite.  This is a
 *                           bounded transfer receipt for a tail/non-linked
 *                           entry whose LR is zero; it names a producer block,
 *                           not a claimed exact branch instruction.  With
 *                           pcs_after it begins only at that anchor.
 *      NS_CALLSITE_MMWALK=1 — (env, not a plugin arg) additionally walk the MixedMode 68k->PPC
 *                           switch frame at each early callsite hit (capped): dumps r27, the full
 *                           GPR set, ROM-range GPRs (SS-mapped), and a 2 KB PPC-stack scan for
 *                           ROM-APERTURE candidate PCs (0xffc00000..0xffd00000), each mapped to
 *                           SS space (SS = virt - 0xafc00000) as [MMFRAME] rom-cand lines.  Used
 *                           to name the 68k trigger one caller above the RD dispatcher: a 68k ROM
 *                           caller (e.g. the 0x5001xxxx 68k-CFM neighborhood) surfaces on the
 *                           switch frame as a 0xffc1xxxx word that transfers to HEAVY (Rule 0).
 *                           SUPERSEDES the earlier 0xfe-tagged marker scan, which was a red
 *                           herring: the PowerOpen back-chain BREAKS at the MixedMode boundary
 *                           (bc becomes unaligned), so ret2=0xfe007efe was an UNALIGNED MISREAD,
 *                           not a genuine transition marker.
 *      NS_CALLSITE_MMDEPTH=N — (env, requires NS_CALLSITE_MMWALK=1) additionally back-chain-walk
 *                           N PowerOpen frames from sp, emitting each frame's saved return
 *                           ([bc+8]) with an aligned/UNALIGNED tag + SS mapping for ROM returns.
 *                           The frame where the back-chain first becomes UNALIGNED is the explicit
 *                           MixedMode boundary (default 0 = scan only).
 *      NS_CALLSITE_MMCAP=N  — (env) raise the walk emission cap from the default 24.  The default
 *                           is exhausted on early-boot generic MixedMode calls before the deep
 *                           pre-mount CFM connect; raise it (with the r25 filter) to reach deep.
 *      NS_CALLSITE_MMR25=0xLO:0xHI — (env) only walk when the immediate PPC return context r25
 *                           (at 0x500ecac0 = the ppc CFM code that invoked the MixedMode glue)
 *                           lies in [LO,HI].  E.g. 0xffcdc000:0xffce3000 targets the CFM
 *                           connect/worker/cascade region (SS 0x500dc000..0x500e3000), skipping
 *                           the thousands of unrelated dispatcher hits so a deep boot walks only
 *                           the root-closure neighborhood.
 *    pc=0xLO[:0xHI]      — only watch accesses issued by instructions in this PC
 *                           range (inclusive).  Without a colon, watches exactly one
 *                           PC.  Filtering happens at TB-translation time (no
 *                           per-access overhead for out-of-range instructions).
 *                           The install summary prints "pc_filter=active" and the
 *                           range when this is set; "pc_filter=none" otherwise.
 *                           NOTE: QEMU splits plugin args on commas before passing
 *                           them, so use a single pc= range — not a comma-separated
 *                           list.  For multiple disjoint ranges use stopn/max to
 *                           limit output, or load the plugin twice.
 *
 *  BUILD (macOS):
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-memwatch-traj-plugin.c \
 *       -o /tmp/qemu-memwatch-traj-plugin.so
 *
 *  IMPORTANT: do NOT pass $(pkg-config --libs glib-2.0) on the link line.
 *  Linking against an external libglib-2.0 causes two glib instances (QEMU's own + plugin's)
 *  which silently prevents the plugin from producing any output.  Use only
 *  -Wl,-undefined,dynamic_lookup so the plugin resolves glib symbols from QEMU at load time.
 *
 *  REGISTER READS (readregs=1): sampling r24/r23 is done via a vcpu_tb_exec_cb (block-entry),
 *  NOT inside the mem_cb.  Calling qemu_plugin_get_registers() from a mem callback is unsafe
 *  and causes crashes/stalls.  See qemu-memwatch-arm-plugin.c for the correct pattern.
 *  To add r19(A3): extend resolve_regs_vcpu() + read_reg32_vcpu() + tb_exec_cb similarly.
 *
 *  LOAD (via qemu-rig.sh):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-memwatch-traj-plugin.so,\
 *addrs=0x1da4,0x6fe00:0x6feff,0x68061074 -d plugin" \
 *      SheepShaver/tools/qemu-rig.sh --timeout 120
 *
 *  VALIDATION (expected [0x1da4] transitions in a 9.0.1 CD boot):
 *    old=?         -> new=0x00000000  (NK init zeroes the trap table entry)
 *    new=0xfff02564               (ROM default stub)
 *    new=0x68061414               (arena-resident NameReg install hook)
 *    new=0xffffffff               (cleared / uninstalled?)
 *    new=0x68061474 / 0x68061074  (NameReg lib worker installed)
 *
 *  CAVEATS (same as qemu-memwatch-plugin.c):
 *   - Guest virtual addresses transfer; QEMU MMIO addresses do NOT (we watch RAM cells).
 *   - OpenBIOS CD boot is flaky under QEMU 11.x (~1/3 stall before the 68k ROM).
 *     If [MEMWATCH-TRAJ] shows 0 events, retry the rig.
 *   - Attaching a mem callback to EVERY instruction is heavy.  Keep ranges tight and
 *     use stopn= or limit your run timeout.
 *   - #160 caveat: QEMU runs the 9.2.1 System (9.0.1 ROM).  System-RAM addresses differ
 *     from HEAVY's 9.0.1 system load; ROM addresses (0x5000xxxx) are shared.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* ---- configuration ---- */
#define MAX_RANGES  16
#define MAX_CELLS   8192   /* 4 bytes each = 32 KB max tracked memory */

struct range {
    uint64_t lo;       /* lowest byte address (4-byte aligned) */
    uint64_t hi;       /* highest byte address (inclusive, 4-byte aligned) */
    int      cell_base;/* index into g_cells[] for the first cell of this range */
    int      n_cells;
};

struct cell {
    uint64_t last_val;
    int      known;    /* 0 = never observed */
};

static struct range g_ranges[MAX_RANGES];
static int          g_n_ranges = 0;

static struct cell  g_cells[MAX_CELLS];
static int          g_n_cells = 0;

static int      g_access   = 1;     /* 1=stores, 2=loads, 3=both */
static uint64_t g_stopn    = 0;
static uint64_t g_max      = 1000000;
static unsigned g_size     = 0;     /* 0 = any */
static int      g_nochange = 0;     /* 1 = log every match, not just transitions */

/* `mem_history=N` retains only the final N matching accesses before a
 * pcs_after anchor, then emits them when that occurrence becomes live.  It is
 * for causal producer/consumer work: pre-anchor events are not normal
 * trajectory hits and never contaminate the post-anchor cell state. */
#define MAX_MEM_HISTORY 64
struct mem_history_event {
    uint64_t addr, pc, value;
    unsigned size;
    int is_store;
};
static struct mem_history_event g_mem_history[MAX_MEM_HISTORY];
static unsigned g_mem_history_cap = 0;
static unsigned g_mem_history_next = 0;
static unsigned g_mem_history_count = 0;
static void mem_history_emit(void);

static void mem_history_append(uint64_t addr, uint64_t pc, uint64_t value,
                               unsigned size, int is_store)
{
    if (!g_mem_history_cap)
        return;
    struct mem_history_event *event = &g_mem_history[g_mem_history_next];
    event->addr = addr;
    event->pc = pc;
    event->value = value;
    event->size = size;
    event->is_store = is_store;
    g_mem_history_next = (g_mem_history_next + 1) % g_mem_history_cap;
    if (g_mem_history_count < g_mem_history_cap)
        ++g_mem_history_count;
}

/* PC filter: when g_pc_filter is set, only instructions whose PC falls in
 * [g_pc_lo, g_pc_hi] get a mem callback registered.  This filtering happens
 * at TB-translation time so there is no per-access overhead for out-of-range
 * instructions.  Parse with: pc=0xLO  or  pc=0xLO:0xHI */
static int      g_pc_filter = 0;
static int      g_pc_range_filter = 0;
static uint64_t g_pc_lo    = 0;
static uint64_t g_pc_hi    = 0;
#define MAX_PC_FILTERS 32
static uint64_t g_pc_set[MAX_PC_FILTERS];
static int      g_n_pc_set = 0;

static int pc_filter_matches(uint64_t pc)
{
    if (g_pc_range_filter && pc >= g_pc_lo && pc <= g_pc_hi)
        return 1;
    for (int i = 0; i < g_n_pc_set; ++i)
        if (pc == g_pc_set[i])
            return 1;
    return 0;
}

static void parse_pcset_arg(const char *arg)
{
    char *copy = strdup(arg);
    char *tok = strtok(copy, ":");
    while (tok) {
        if (g_n_pc_set < MAX_PC_FILTERS)
            g_pc_set[g_n_pc_set++] = (uint64_t)strtoull(tok, NULL, 0);
        else
            fprintf(stderr, "[MEMWATCH-TRAJ] WARNING: MAX_PC_FILTERS (%d) exceeded, ignoring %s\n",
                    MAX_PC_FILTERS, tok);
        tok = strtok(NULL, ":");
    }
    free(copy);
    g_pc_filter = 1;
}

/* VALUE filter (val=LO[:HI]): watch by STORED/LOADED VALUE across ALL addresses,
 * not a fixed cell.  This is the base memwatch plugin's val= filter, but kept in
 * the traj plugin so it composes with readregs=1 (r24 = live 68k PC).  Use to name
 * the 68k writer of a distinctive pointer value (S40.0g enumerator-entry capture)
 * without knowing the destination address a priori.  When active, mem_cb bypasses
 * find_cell and emits a [MEMWATCH-VAL] line with r24. */
static int      g_val_active = 0;
static uint64_t g_val_lo    = 0;
static uint64_t g_val_hi    = 0;

static uint64_t g_hits     = 0;     /* trajectory events emitted */

/* ---- optional register capture (readregs=1) ----
 * When enabled, each trajectory event also captures the DR emulator's key GPRs:
 *   r24 = 68k prefetch PC (prefetch+2 of the current 68k instruction)
 *   r23 = A7 (68k stack pointer)
 *
 * NOTE: register resolution MUST be done from a vcpu_tb_exec callback (block-entry),
 * not from the mem_cb itself — qemu_plugin_get_registers() is not safe in mem context.
 * The arm plugin (qemu-memwatch-arm-plugin.c) demonstrates the correct pattern.
 * The compiled .so at /tmp/qemu-memwatch-traj-plugin.so (built 2026-07-01 09:52)
 * implements this correctly; this source is the baseline to extend from.
 *
 * To add r19(A3) capture: follow the arm plugin pattern — resolve in a vcpu_tb_exec
 * callback registered in tb_trans_cb, latch the value to a global, read in mem_cb.
 */
static int g_readregs = 0;   /* 0 = off (default), 1 = capture r24/r23 */

/* ---- PC LANDMARK mode (pcs=...) --------------------------------------------
 * ss-trajdiff oracle capture (design 2026-07-02-trajdiff-design.md §4).
 *
 * Independent of the memory-watch path: when `pcs=0xA:0xB:0xC` is supplied, the
 * plugin registers a per-INSTRUCTION exec callback on every instruction whose
 * virtual PC matches a listed landmark, and on execution emits an ordered line:
 *
 *   [LANDMARK] seq=N pc_qemu=0xVVVVVVVV hits=K first        (on the FIRST hit)
 *   [LANDMARK] seq=N pc_qemu=0xVVVVVVVV hits=K hit          (log2-decade samples)
 *
 * `seq` is a GLOBAL monotonic counter across all landmarks, so the first-hit
 * lines appear in true execution order (the trajectory).  At install time each
 * armed landmark is announced:
 *
 *   [LANDMARK-ARM] idx=I pc_qemu=0xVVVVVVVV
 *
 * so the fold step (ss-trajdiff.py) knows the ARMED set — a landmark ARMED but
 * never emitted is an ORACLE TRUE-NEG (reached-not), not "unmeasured".  This is
 * the symmetric truth-protocol guard: absence-with-arming is a real negative.
 *
 * Landmark PCs are guest VIRTUAL addresses.  ROM landmarks rebase SS 0x50xxxxxx
 * -> QEMU virt 0xffcXXXXX (ROMBase 0xffc00000); arena landmarks 0x6806xxxx are
 * the SAME VA on both rigs.  Precise per-instruction granularity (not TB-leader)
 * — landmark PCs are routine entries and fire exactly when executed. */
#define MAX_LANDMARKS 32
static uint64_t g_lm_pc[MAX_LANDMARKS];
static uint64_t g_lm_hits[MAX_LANDMARKS];
static int      g_n_landmarks = 0;
static uint64_t g_lm_seq = 0;   /* global monotonic emission counter */

/* `pcs_after=0xPC` makes `pcs=` an occurrence-scoped ladder. Target callbacks stay
 * silent until this exact instruction fires, so an earlier scheduler visit
 * cannot be mistaken for the continuation of a later authenticated producer. */
static int      g_lm_after_enabled = 0;
static int      g_lm_after_fired = 0;
static uint64_t g_lm_after_pc = 0;

/* Optional callsite transfer receipt state; its callback is defined with the
 * callsite machinery below. */
static int      g_cs_prev_tb_enabled = 0;
static uint64_t g_cs_prev_tb = 0;
static int      g_cs_prev_tb_valid = 0;

/* One bounded conditional-branch receipt. `pcs_branch=from:fallthrough:taken`
 * reports the first immediate successor after `from`; it is gated by pcs_after
 * when present, so boot-global scheduler traffic cannot answer this question. */
static int      g_lm_branch_enabled = 0;
static int      g_lm_branch_pending = 0;
static int      g_lm_branch_done = 0;
static uint64_t g_lm_branch_from, g_lm_branch_fallthrough, g_lm_branch_taken;

/* The authenticated anchor makes callsite observations live at the same
 * instant as PC landmarks.  Delay their arm records too, so an earlier
 * scheduler visit cannot be misread as an oracle negative. */
static void cs_announce_armed(void);
static void cs_history_emit(void);

static void lm_announce_armed(void)
{
	char lbuf[128];
	snprintf(lbuf, sizeof(lbuf), "[LANDMARK-ARM] count=%d\n", g_n_landmarks);
	qemu_plugin_outs(lbuf);
	for (int i = 0; i < g_n_landmarks; i++) {
		snprintf(lbuf, sizeof(lbuf),
		         "[LANDMARK-ARM] idx=%d pc_qemu=0x%08" PRIx64 "\n", i, g_lm_pc[i]);
		qemu_plugin_outs(lbuf);
	}
}

static void parse_pcs_arg(const char *arg)
{
    /* colon-separated list of single PCs (colon, NOT comma: QEMU splits args on
     * commas before the plugin sees them, so a colon list survives as one arg). */
    char *copy = strdup(arg);
    char *tok  = strtok(copy, ":");
    while (tok) {
        if (g_n_landmarks < MAX_LANDMARKS) {
            g_lm_pc[g_n_landmarks]   = (uint64_t)strtoull(tok, NULL, 0);
            g_lm_hits[g_n_landmarks] = 0;
            g_n_landmarks++;
        } else {
            fprintf(stderr, "[LANDMARK] WARNING: MAX_LANDMARKS (%d) exceeded, ignoring %s\n",
                    MAX_LANDMARKS, tok);
        }
        tok = strtok(NULL, ":");
    }
    free(copy);
}

static int is_pow10(uint64_t h)
{
    while (h >= 10 && (h % 10) == 0) h /= 10;
    return h == 1;
}

/* per-instruction exec callback for a landmark PC (udata = landmark index) */
static void lm_exec_cb(unsigned int vcpu, void *udata)
{
	(void)vcpu;
	if (g_lm_after_enabled && !g_lm_after_fired)
		return;
	int idx = (int)(intptr_t)udata;
    if (idx < 0 || idx >= g_n_landmarks) return;
    uint64_t h = ++g_lm_hits[idx];
    if (h == 1 || is_pow10(h)) {
        uint64_t seq = ++g_lm_seq;
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "[LANDMARK] seq=%" PRIu64 " pc_qemu=0x%08" PRIx64 " hits=%" PRIu64 " %s\n",
                 seq, g_lm_pc[idx], h, (h == 1) ? "first" : "hit");
        qemu_plugin_outs(buf);
    }
}

static void lm_after_exec_cb(unsigned int vcpu, void *udata)
{
	(void)vcpu;
	(void)udata;
	if (g_lm_after_fired)
		return;
	g_lm_after_fired = 1;
	g_cs_prev_tb = 0;
	g_cs_prev_tb_valid = 0;
	char buf[128];
	snprintf(buf, sizeof(buf), "[LANDMARK-SCOPE] state=LIVE anchor_qemu=0x%08" PRIx64 "\n",
	         g_lm_after_pc);
	qemu_plugin_outs(buf);
	lm_announce_armed();
	cs_announce_armed();
	cs_history_emit();
	mem_history_emit();
}

static void lm_branch_from_cb(unsigned int vcpu, void *udata)
{
	(void)vcpu;
	(void)udata;
	if ((!g_lm_after_enabled || g_lm_after_fired) && !g_lm_branch_done)
		g_lm_branch_pending = 1;
}

static void lm_branch_to_cb(unsigned int vcpu, void *udata)
{
	(void)vcpu;
	uint64_t pc = (uint64_t)(uintptr_t)udata;
	if (!g_lm_branch_pending || g_lm_branch_done)
		return;
	g_lm_branch_pending = 0;
	g_lm_branch_done = 1;
	char buf[160];
	snprintf(buf, sizeof(buf),
	         "[LANDMARK-BRANCH] source=0x%08" PRIx64 " next=0x%08" PRIx64 "\n",
	         g_lm_branch_from, pc);
	qemu_plugin_outs(buf);
}

static int parse_branch_arg(const char *arg)
{
	char *copy = strdup(arg), *tok = strtok(copy, ":");
	uint64_t pcs[3];
	int n = 0;
	while (tok && n < 3) { pcs[n++] = (uint64_t)strtoull(tok, NULL, 0); tok = strtok(NULL, ":"); }
	free(copy);
	if (n != 3 || tok != NULL) return 0;
	g_lm_branch_from = pcs[0];
	g_lm_branch_fallthrough = pcs[1];
	g_lm_branch_taken = pcs[2];
	g_lm_branch_enabled = 1;
	return 1;
}

static struct qemu_plugin_register *g_reg_r24 = NULL;
static struct qemu_plugin_register *g_reg_r23 = NULL;
static int g_regs_resolved = 0;

/* Last-sampled register values, latched by the tb_exec_cb (block-entry callback).
 * The mem_cb reads these; they reflect the block entry state (not the exact instruction). */
static volatile uint32_t g_last_r24 = 0;
static volatile uint32_t g_last_r23 = 0;
/* Full GPR latch for A7-hunt (2026-07-05): identify which PPC GPR holds the 68k
 * A7 in QEMU's Apple-DR emulator by dumping all 32 at the first watched write. */
static volatile uint32_t g_last_allgpr[32] = {0};
static struct qemu_plugin_register *g_reg_allgpr[32] = {0};

static GByteArray *g_regbuf = NULL;

static void resolve_regs_vcpu(void)
{
    /* Called once from a vcpu context (tb_exec_cb) — safe to call get_registers here */
    if (g_regs_resolved) return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (d->name && strcmp(d->name, "r24") == 0) g_reg_r24 = d->handle;
        if (d->name && strcmp(d->name, "r23") == 0) g_reg_r23 = d->handle;
        if (d->name && d->name[0] == 'r') {
            char *end = NULL; long n = strtol(d->name + 1, &end, 10);
            if (end && *end == '\0' && n >= 0 && n < 32) g_reg_allgpr[n] = d->handle;
        }
    }
    g_array_free(regs, TRUE);
}

static uint32_t read_reg32_vcpu(struct qemu_plugin_register *h)
{
    if (!h) return 0;
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf)) return 0;
    guint n = g_regbuf->len;
    if (n < 4) return 0;
    /* qemu_plugin_read_register returns the register TARGET-endian (big-endian for PPC).
     * The low 32 bits are the LAST 4 bytes; assemble big-endian.  This matches the
     * validated qemu-memwatch-arm-plugin.c read_r24() (the r24-ring reference); the prior
     * memcpy-first-4-bytes-LE method returned garbage for GPRs (bug fix 2026-07-03:
     * unaligned SP / shared-byte bleed across registers proved the wrong extraction). */
    const guint8 *p = g_regbuf->data + (n - 4);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- CALLSITE mode (callsite=...) -----------------------------------------
 * PC-execution-anchored CALLER + ARG capture (#101 P-trigger differential,
 * 2026-07-03).  When `callsite=0xA:0xB` is supplied, on each execution of a
 * listed PC the plugin reads LR (the return address = the CALLER) plus the PPC
 * arg regs r3..r7 and emits an ordered line:
 *
 *   [CALLSITE] seq=N pc_qemu=0xVVVV hits=K lr=0xLLLL r3=.. r4=.. r5=.. r6=.. r7=.. first|hit
 *
 * This is the rig-shareable half of the forward lens: unlike a store address
 * (heap-allocated, machine-layout-dependent), a ROM caller PC transfers
 * SS 0x50xxxxxx <-> QEMU virt 0xffcXXXXX (delta 0xafc00000).  So the LR captured
 * here on the ORACLE names, in SS space, WHO dispatches to a TVector-only routine
 * (e.g. P=0x500dd560, which has no static ROM caller) — the trigger to then check
 * on HEAVY.  Registers are read from a vcpu insn_exec cb (CB_R_REGS), resolved
 * lazily on first hit.  Shares the global g_lm_seq so [LANDMARK]+[CALLSITE] lines
 * interleave in true execution order.  [CALLSITE-ARM] is emitted at install so an
 * armed-but-silent PC is an ORACLE TRUE-NEG (reached-not), not "unmeasured". */
#define MAX_CALLSITES 16
static uint64_t g_cs_pc[MAX_CALLSITES];
static uint64_t g_cs_hits[MAX_CALLSITES];
static int      g_n_callsites = 0;

/* A zero LR means the ABI cannot name the producer.  This optional oracle-only
 * receipt retains the prior post-anchor TB leader.  It deliberately identifies
 * a block boundary rather than inventing an instruction-level caller. */
static int cs_is_target(uint64_t pc)
{
    for (int i = 0; i < g_n_callsites; ++i)
        if (g_cs_pc[i] == pc)
            return 1;
    return 0;
}

static void cs_prev_tb_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    if (g_lm_after_enabled && !g_lm_after_fired)
        return;
    g_cs_prev_tb = (uint64_t)(uintptr_t)udata;
    g_cs_prev_tb_valid = 1;
}

/* The callsite counterpart to mem_history: retain register context before an
 * occurrence anchor and emit it only once that anchor has authenticated the
 * question.  This avoids using a boot-global first dispatcher call as cause. */
#define MAX_CALLSITE_HISTORY 64
struct callsite_history_event {
    uint64_t pc;
    uint32_t lr, sp, r8, r15, r16, r17, r18, r26, r29, r31;
};
static struct callsite_history_event g_cs_history[MAX_CALLSITE_HISTORY];
static unsigned g_cs_history_cap = 0, g_cs_history_next = 0, g_cs_history_count = 0;

static struct qemu_plugin_register *g_reg_lr = NULL;
static struct qemu_plugin_register *g_reg_sp = NULL;   /* r1  */
static struct qemu_plugin_register *g_reg_toc = NULL;  /* r2  */
static struct qemu_plugin_register *g_reg_cr = NULL;
static struct qemu_plugin_register *g_reg_arg[5] = { NULL, NULL, NULL, NULL, NULL }; /* r3..r7 */
/* Full GPR set (r0..r31) for the MixedMode-frame walk / RD dispatch context (#101
 * root-closure trigger, 2026-07-04). r27 = the RTOC+0x438 jump-table selector index
 * at the 0x500ecac0 RD dispatcher; the rest expose the dispatch/switch-frame context. */
static struct qemu_plugin_register *g_reg_gpr[32] = { NULL };
static int g_cs_regs_resolved = 0;
/* MixedMode-frame walk (#101 root-closure trigger): cap total emissions so the walk
 * covers the dispatcher hits (where the root-closure connect lives) without flooding
 * the log on the hot dispatcher.  The default cap (24) is exhausted on EARLY-boot
 * generic MixedMode calls before the deep pre-mount CFM connect; to reach the deep
 * connect, raise the cap (NS_CALLSITE_MMCAP=N) AND filter the walk to the CFM code
 * region by the immediate PPC return context r25 (NS_CALLSITE_MMR25=0xLO:0xHI). */
#define MMWALK_CAP 24
static int g_mmwalk_emitted = 0;

static void parse_callsite_arg(const char *arg)
{
    /* colon-separated single PCs (colon, NOT comma: QEMU splits args on commas). */
    char *copy = strdup(arg);
    char *tok  = strtok(copy, ":");
    while (tok) {
        if (g_n_callsites < MAX_CALLSITES) {
            g_cs_pc[g_n_callsites]   = (uint64_t)strtoull(tok, NULL, 0);
            g_cs_hits[g_n_callsites] = 0;
            g_n_callsites++;
        } else {
            fprintf(stderr, "[CALLSITE] WARNING: MAX_CALLSITES (%d) exceeded, ignoring %s\n",
                    MAX_CALLSITES, tok);
        }
        tok = strtok(NULL, ":");
    }
    free(copy);
}

static void cs_announce_armed(void)
{
    char cbuf[128];
    snprintf(cbuf, sizeof(cbuf), "[CALLSITE-ARM] count=%d\n", g_n_callsites);
    qemu_plugin_outs(cbuf);
    for (int i = 0; i < g_n_callsites; i++) {
        snprintf(cbuf, sizeof(cbuf),
                 "[CALLSITE-ARM] idx=%d pc_qemu=0x%08" PRIx64 "\n", i, g_cs_pc[i]);
        qemu_plugin_outs(cbuf);
    }
}

static void cs_history_append(uint64_t pc, uint32_t lr, uint32_t sp,
                              uint32_t r8, uint32_t r15, uint32_t r16,
                              uint32_t r17, uint32_t r18, uint32_t r26,
                              uint32_t r29, uint32_t r31)
{
    if (!g_cs_history_cap) return;
    struct callsite_history_event *event = &g_cs_history[g_cs_history_next];
    event->pc = pc; event->lr = lr; event->sp = sp;
    event->r8 = r8; event->r15 = r15; event->r16 = r16;
    event->r17 = r17; event->r18 = r18;
    event->r26 = r26; event->r29 = r29; event->r31 = r31;
    g_cs_history_next = (g_cs_history_next + 1) % g_cs_history_cap;
    if (g_cs_history_count < g_cs_history_cap) ++g_cs_history_count;
}

static void cs_history_emit(void)
{
    for (unsigned n = 0; n < g_cs_history_count; ++n) {
        unsigned i = (g_cs_history_next + g_cs_history_cap - g_cs_history_count + n) %
                     g_cs_history_cap;
        const struct callsite_history_event *event = &g_cs_history[i];
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[CALLSITE-HISTORY] pc_qemu=0x%08" PRIx64 " lr=0x%08x sp=0x%08x r8=0x%08x r15=0x%08x r16=0x%08x r17=0x%08x r18=0x%08x r26=0x%08x r29=0x%08x r31=0x%08x\n",
                 event->pc, event->lr, event->sp, event->r8, event->r15,
                 event->r16, event->r17, event->r18, event->r26, event->r29, event->r31);
        qemu_plugin_outs(buf);
    }
}

static void resolve_callsite_regs(void)
{
    /* Called from a vcpu insn_exec cb (CB_R_REGS) — safe to call get_registers. */
    if (g_cs_regs_resolved) return;
    g_cs_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        if (getenv("NS_CALLSITE_REGDUMP")) {
            char nb[96];
            snprintf(nb, sizeof(nb), "[CALLSITE-REGNAME] %s\n", d->name);
            qemu_plugin_outs(nb);
        }
        if (strcmp(d->name, "lr") == 0) g_reg_lr = d->handle;
        else if (strcmp(d->name, "r1") == 0) g_reg_sp = d->handle;
        else if (strcmp(d->name, "r2") == 0) g_reg_toc = d->handle;
        else if (strcmp(d->name, "cr") == 0) g_reg_cr = d->handle;
        else if (strcmp(d->name, "r3") == 0) g_reg_arg[0] = d->handle;
        else if (strcmp(d->name, "r4") == 0) g_reg_arg[1] = d->handle;
        else if (strcmp(d->name, "r5") == 0) g_reg_arg[2] = d->handle;
        else if (strcmp(d->name, "r6") == 0) g_reg_arg[3] = d->handle;
        else if (strcmp(d->name, "r7") == 0) g_reg_arg[4] = d->handle;
        /* full GPR set "rN" (N=0..31) for the MixedMode-frame walk (#101). Match only
         * an exact "r" + decimal-digits name so "lr"/"ctr"/"rN.hi" etc. never alias. */
        if (d->name[0] == 'r' && d->name[1] >= '0' && d->name[1] <= '9') {
            char *endp = NULL;
            long n = strtol(d->name + 1, &endp, 10);
            if (endp && *endp == '\0' && n >= 0 && n < 32)
                g_reg_gpr[n] = d->handle;
        }
    }
    g_array_free(regs, TRUE);
}

/* Read a 32-bit BIG-ENDIAN guest word at a virtual address (PPC target is BE).
 * Returns 0 on failure (and *ok=0 if provided). Used to walk the stack linkage. */
static GByteArray *g_membuf = NULL;
static uint32_t read_guest32(uint64_t vaddr, int *ok)
{
    if (ok) *ok = 0;
    if (!vaddr) return 0;
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0);
    if (!qemu_plugin_read_memory_vaddr(vaddr, g_membuf, 4)) return 0;
    if (g_membuf->len < 4) return 0;
    const guint8 *p = g_membuf->data;
    if (ok) *ok = 1;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- MEMDUMP mode (memdump=...) -------------------------------------------
 * Read-only guest MEMORY DUMP at a trigger point (#101 P-dispatcher signature,
 * 2026-07-03).  The callsite= mode names WHO dispatches P by SS-space return
 * addresses (e.g. 0x001d25f0 <- 0x00ea9954 <- 0x00eaa338), but those are
 * System-RAM (identity-mapped) 9.2.1 addresses that do NOT transfer to HEAVY's
 * 9.0.1.  To find HEAVY's equivalents by SIGNATURE we must read the CODE BYTES
 * at those oracle addresses, disassemble, and match by content.  memdump= reads
 * N 32-bit BIG-ENDIAN words at each listed virtual address and emits:
 *
 *   [MEMDUMP] why=<trigger> tag=<i> vaddr=0xVVVVVVVV words=N
 *   [MEMDUMP] 0xVVVVVVVV: w0 w1 w2 w3
 *   ...  (4 words per line; a word that fails to read is printed as "XXXXXXXX"
 *         and a [MEMDUMP] read-fail line names the first failing vaddr)
 *
 * The dump fires ONCE, at a trigger:
 *   - the FIRST callsite hit (automatic when callsite= is also armed), or
 *   - the first execution of memdump_pc=0xVADDR (a block-entry trigger), or
 *   - if neither is set, at the first translated block AFTER g_md_warm blocks
 *     (memdump_warm=N, default 4000000) so System code is resident.
 * Firing at the callsite hit is preferred: the dispatcher code (ret0/ret1/ret2)
 * is guaranteed live/mapped at that instant.  These are CODE addresses, so dump
 * enough (e.g. 0x40+ words) to disassemble and to scan back for the mflr/mfcr
 * prologue.  ADDR/WORDS entries are COLON-separated (QEMU splits on commas);
 * WORDS is optional (default 0x40).  Truth protocol: a failed read is reported,
 * never faked. */
#define MAX_MEMDUMPS 16
static uint64_t g_md_addr[MAX_MEMDUMPS];
static int      g_md_words[MAX_MEMDUMPS];
static int      g_n_memdumps = 0;
static int      g_md_done    = 0;          /* fires exactly once */
static uint64_t g_md_pc      = 0;          /* memdump_pc= block-entry trigger (0=none) */
static int      g_md_has_pc  = 0;
static uint64_t g_md_warm    = 4000000;    /* fallback: dump after this many blocks */
static uint64_t g_md_blocks  = 0;

static void parse_memdump_arg(const char *arg)
{
    /* colon-separated entries "ADDR" or "ADDR/WORDS" (default 0x40 words). */
    char *copy = strdup(arg);
    char *tok  = strtok(copy, ":");
    while (tok) {
        if (g_n_memdumps >= MAX_MEMDUMPS) {
            fprintf(stderr, "[MEMDUMP] WARNING: MAX_MEMDUMPS (%d) exceeded, ignoring %s\n",
                    MAX_MEMDUMPS, tok);
            tok = strtok(NULL, ":");
            continue;
        }
        char *slash = strchr(tok, '/');
        uint64_t a = (uint64_t)strtoull(tok, NULL, 0);
        int words  = slash ? (int)strtoul(slash + 1, NULL, 0) : 0x40;
        if (words <= 0)   words = 0x40;
        if (words > 4096) words = 4096;   /* bound one dump to 16 KB */
        g_md_addr[g_n_memdumps]  = a & ~(uint64_t)3;
        g_md_words[g_n_memdumps] = words;
        g_n_memdumps++;
        tok = strtok(NULL, ":");
    }
    free(copy);
}

/* Emit the configured memory dumps once. `why` names the trigger for the log. */
static void do_memdump(const char *why)
{
    if (g_md_done || g_n_memdumps == 0) return;
    g_md_done = 1;
    for (int i = 0; i < g_n_memdumps; i++) {
        uint64_t base = g_md_addr[i];
        int words = g_md_words[i];
        char hdr[160];
        snprintf(hdr, sizeof(hdr),
                 "[MEMDUMP] why=%s tag=%d vaddr=0x%08" PRIx64 " words=%d\n",
                 why, i, base, words);
        qemu_plugin_outs(hdr);
        int first_fail = -1;
        for (int w = 0; w < words; w += 4) {
            char line[160];
            int pos = snprintf(line, sizeof(line), "[MEMDUMP] 0x%08" PRIx64 ":",
                               base + (uint64_t)w * 4);
            for (int k = 0; k < 4 && (w + k) < words; k++) {
                int ok = 0;
                uint32_t v = read_guest32(base + (uint64_t)(w + k) * 4, &ok);
                if (ok) {
                    pos += snprintf(line + pos, sizeof(line) - pos, " %08x", v);
                } else {
                    pos += snprintf(line + pos, sizeof(line) - pos, " XXXXXXXX");
                    if (first_fail < 0) first_fail = w + k;
                }
            }
            pos += snprintf(line + pos, sizeof(line) - pos, "\n");
            qemu_plugin_outs(line);
        }
        if (first_fail >= 0) {
            char fb[128];
            snprintf(fb, sizeof(fb),
                     "[MEMDUMP] read-fail tag=%d first-fail-vaddr=0x%08" PRIx64
                     " (unmapped/not-resident)\n",
                     i, base + (uint64_t)first_fail * 4);
            qemu_plugin_outs(fb);
        }
    }
}

/* ---- ROM address-space correspondence (QEMU mac99 9.0.1 oracle) --------------
 * On the oracle, ROMBase maps SS 0x50000000 -> QEMU virt 0xffc00000, so any ROM
 * word (PPC code, 68k code, or a saved ROM return PC) sits at 0xffcXXXXX and maps
 * back with SS = virt - 0xafc00000.  ROM PCs (and only ROM PCs) transfer to HEAVY
 * (Rule 0); RAM VAs do not.  We treat [ROM_LO, ROM_HI) as the ROM aperture. */
#define ROM_LO   0xffc00000u
#define ROM_HI   0xffd00000u          /* 1 MB executable ROM window (9.0.1) */
#define SS_DELTA 0xafc00000u          /* SS = virt - SS_DELTA */
static inline int is_rom_virt(uint32_t v) { return v >= ROM_LO && v < ROM_HI; }

/* ---- MixedMode 68k->PPC transition-frame walk (#101 root-closure trigger, 2026-07-04) --
 * At the RD dispatcher `0x500ecac0` (RD selector index r27, table@RTOC+0x438) the oracle's
 * root-closure CFM boot-connect is dispatched from the 68k side via MixedMode; HEAVY never
 * issues this connect, so naming the 68k trigger PC one caller above `0x500ecac0` needs r27
 * plus a walk of that switch frame.
 *
 * WHAT THE ORIGINAL WALK GOT WRONG (measured 2026-07-04): the PowerOpen back-chain BREAKS at
 * the MixedMode boundary (bc2 becomes odd/unaligned), so ret2=0xfe007efe is an UNALIGNED
 * MISREAD of a stack word, not a genuine transition marker.  Scanning for 0xfe-tagged words
 * is therefore a red herring.  THE ROBUST APPROACH (this extension): a 68k CALLER that lives
 * in ROM (the 0x5001xxxx 68k-CFM neighborhood the immediate PPC return context r25=0xffc10f0a
 * already pointed at) sits on the switch frame as a ROM-range word 0xffc1xxxx.  So we scan the
 * whole PPC stack window for ROM-aperture candidates and emit each mapped to SS space; the
 * 68k-CFM caller surfaces directly (transferable to HEAVY).  We also flag any GPR that is a
 * ROM address (r25/r26 class often carry the return context) with its SS mapping.
 *
 * NS_CALLSITE_MMDEPTH=N (optional): additionally back-chain-walk N frames from sp, emitting
 * each frame's saved return ([bc+8]) with an aligned/UNALIGNED tag so the break at the
 * MixedMode boundary is EXPLICIT rather than silently misread as a 0xfe marker.
 *
 * Dumps r27, the full GPR set, ROM-range GPRs (SS-mapped), the ROM-candidate stack scan
 * (SS-mapped), and (optionally) the back-chain.  SS = virt - 0xafc00000 for ROM addrs.
 * Gated NS_CALLSITE_MMWALK=1.  Read-only w.r.t. the guest. */
static void walk_mixedmode_frame(uint64_t sp, uint64_t pc, uint64_t seq)
{
    char gl[256];
    snprintf(gl, sizeof(gl),
             "[MMFRAME] seq=%" PRIu64 " pc=0x%08" PRIx64 " r27=0x%08x sp=0x%08" PRIx64 "\n",
             seq, pc, read_reg32_vcpu(g_reg_gpr[27]), sp);
    qemu_plugin_outs(gl);
    for (int base = 0; base < 32; base += 8) {
        char rl[256]; int p = 0;
        p += snprintf(rl + p, sizeof(rl) - p, "[MMFRAME] r%02d..r%02d:", base, base + 7);
        for (int k = 0; k < 8; k++)
            p += snprintf(rl + p, sizeof(rl) - p, " %08x",
                          read_reg32_vcpu(g_reg_gpr[base + k]));
        p += snprintf(rl + p, sizeof(rl) - p, "\n");
        qemu_plugin_outs(rl);
    }
    /* Flag ROM-range GPRs with their SS mapping (r25/r26 class carry the ppc return
     * context that entered MixedMode; a ROM value here IS a transferable caller anchor). */
    for (int n = 0; n < 32; n++) {
        uint32_t v = read_reg32_vcpu(g_reg_gpr[n]);
        if (is_rom_virt(v)) {
            char rg[128];
            snprintf(rg, sizeof(rg),
                     "[MMFRAME] rom-gpr r%02d=0x%08x -> SS 0x%08x\n",
                     n, v, v - SS_DELTA);
            qemu_plugin_outs(rg);
        }
    }
    /* Scan the PPC stack window (2 KB) for ROM-aperture candidate PCs. A 68k ROM caller
     * (or any ROM return saved by the switch glue) appears here; map each to SS space.
     * These are the names that transfer to HEAVY.  Cap so a stack full of ROM pointers
     * cannot flood the log. */
    int rom_cands = 0;
    for (int i = 0; i < 512; i++) {
        int ok; uint64_t a = sp + (uint64_t)i * 4;
        uint32_t w = read_guest32(a, &ok);
        if (!ok) break;
        if (is_rom_virt(w)) {
            rom_cands++;
            char cl[160];
            snprintf(cl, sizeof(cl),
                     "[MMFRAME] rom-cand#%d @sp+0x%03x virt=0x%08x -> SS 0x%08x\n",
                     rom_cands, i * 4, w, w - SS_DELTA);
            qemu_plugin_outs(cl);
            if (rom_cands >= 32) {
                qemu_plugin_outs("[MMFRAME] rom-cand scan capped at 32\n");
                break;
            }
        }
    }
    if (!rom_cands)
        qemu_plugin_outs("[MMFRAME] no ROM-aperture candidate in 2KB stack window "
                         "(caller is a non-transferable RAM closure)\n");

    /* Optional deep back-chain walk (NS_CALLSITE_MMDEPTH=N). Emit each frame's saved
     * return ([bc+8]) with an alignment tag; the frame where the back-chain becomes
     * unaligned IS the MixedMode boundary (the break the original walk misread). */
    {
        const char *ds = getenv("NS_CALLSITE_MMDEPTH");
        int depth = ds ? atoi(ds) : 0;
        if (depth > 0) {
            if (depth > 32) depth = 32;
            uint64_t frame = sp;
            for (int d = 0; d < depth; d++) {
                int ok;
                uint32_t bc  = read_guest32(frame, &ok);
                if (!ok) { qemu_plugin_outs("[MMFRAME] bc: read-fail\n"); break; }
                uint32_t ret = read_guest32((uint64_t)bc + 8, &ok);
                int aligned  = ((bc & 3u) == 0);
                char bl[192];
                snprintf(bl, sizeof(bl),
                         "[MMFRAME] bc[%d] frame=0x%08" PRIx64 " next=0x%08x %s ret=0x%08x\n",
                         d, frame, bc,
                         aligned ? "aligned" : "UNALIGNED(MM-boundary)", ret);
                qemu_plugin_outs(bl);
                if (is_rom_virt(ret)) {
                    char sl[96];
                    snprintf(sl, sizeof(sl), "[MMFRAME]   bc[%d] ret -> SS 0x%08x\n",
                             d, ret - SS_DELTA);
                    qemu_plugin_outs(sl);
                }
                if (!aligned || !bc) break;   /* stop at the boundary or top of chain */
                frame = bc;
            }
        }
    }
}

/* block-ENTRY exec callback for a callsite PC (udata = callsite index).
 * Register reads MUST come from a tb_exec cb, not an insn_exec cb (the insn-level
 * path returned stale/garbage GPRs + lr=0; the block-entry path is the same trusted
 * mechanism the r24/r23 sampling uses). A callsite PC is a routine ENTRY = a block
 * leader, so the block-entry state IS the pre-execution register state at that PC. */
static void cs_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    int idx = (int)(intptr_t)udata;
    if (idx < 0 || idx >= g_n_callsites) return;
	if (g_lm_after_enabled && !g_lm_after_fired) {
        if (g_cs_history_cap) {
            resolve_callsite_regs();
            cs_history_append(g_cs_pc[idx], read_reg32_vcpu(g_reg_lr),
                              read_reg32_vcpu(g_reg_sp), read_reg32_vcpu(g_reg_gpr[8]),
                              read_reg32_vcpu(g_reg_gpr[15]), read_reg32_vcpu(g_reg_gpr[16]),
                              read_reg32_vcpu(g_reg_gpr[17]), read_reg32_vcpu(g_reg_gpr[18]),
                              read_reg32_vcpu(g_reg_gpr[26]), read_reg32_vcpu(g_reg_gpr[29]),
                              read_reg32_vcpu(g_reg_gpr[31]));
        }
		return;
    }
    resolve_callsite_regs();
    uint64_t h = ++g_cs_hits[idx];
    if (h == 1 || is_pow10(h)) {
        uint64_t seq = ++g_lm_seq;   /* share the global execution-order counter */
        uint32_t lr = read_reg32_vcpu(g_reg_lr);
        uint32_t sp = read_reg32_vcpu(g_reg_sp);
        uint32_t toc = read_reg32_vcpu(g_reg_toc);
        uint32_t cr = read_reg32_vcpu(g_reg_cr);
        uint32_t a0 = read_reg32_vcpu(g_reg_arg[0]);
        uint32_t a1 = read_reg32_vcpu(g_reg_arg[1]);
        uint32_t a2 = read_reg32_vcpu(g_reg_arg[2]);
        uint32_t a3 = read_reg32_vcpu(g_reg_arg[3]);
        uint32_t a4 = read_reg32_vcpu(g_reg_arg[4]);
		/* MakeUnready/MakeReady use r8 for the target TCB.  Retain it in
		 * the ordinary scoped callsite line as well as the pre-anchor history,
		 * so an authenticated postpublication consumer is not reduced to LR. */
		uint32_t r8 = read_reg32_vcpu(g_reg_gpr[8]);
		/* The f1b5 scheduler producer chooses its ready continuation from r16
		 * and then copies r31 to r8.  Keep these raw entry operands alongside
		 * r8: this identifies a real predicate/task pair without making the
		 * oracle infer that every selected callsite shares that ABI. */
		uint32_t r16 = read_reg32_vcpu(g_reg_gpr[16]);
		uint32_t r17 = read_reg32_vcpu(g_reg_gpr[17]);
		uint32_t r31 = read_reg32_vcpu(g_reg_gpr[31]);
        /* Walk the PowerOpen stack linkage to expose the call chain even when lr=0
         * (a non-linked / MixedMode-style entry): back-chain at [sp], saved return
         * address at [frame_sp + 8]. ret0 = the return addr saved in P's incoming
         * frame (names P's dispatcher's context); bc1/bc2 climb the back-chain and
         * read each frame's saved return. Map these SS-side in ss-callsite.py. */
        int ok;
        uint32_t bc1  = read_guest32(sp, &ok);              /* back-chain -> frame 1 sp */
        uint32_t ret0 = read_guest32((uint64_t)sp + 8, &ok);
        uint32_t ret1 = bc1 ? read_guest32((uint64_t)bc1 + 8, &ok) : 0;
        uint32_t bc2  = bc1 ? read_guest32(bc1, &ok) : 0;
        uint32_t ret2 = bc2 ? read_guest32((uint64_t)bc2 + 8, &ok) : 0;
        uint32_t r27 = read_reg32_vcpu(g_reg_gpr[27]);   /* RD jump-table selector index (#101) */
        /* The post-VM scheduler branch at 00f242bc consumes the byte at
         * r1-0x118.  Sampling it with the same exact callsite transaction
         * names the predicate without creating guest state or a global watch. */
        uint32_t guard_word = read_guest32((uint64_t)sp - 0x118u, &ok);
        uint32_t guard_byte = ok ? (guard_word >> 24) : 0xffffffffu;
		/* Pair the exact scheduler entry with the timer producer's live KDP
		 * counters.  r1 is the documented live KDP ABI here; failed reads stay
		 * visible as ? rather than becoming synthetic timer evidence. */
		int tick_ok = 0, seen_ok = 0;
		uint32_t tick = read_guest32((uint64_t)sp + 0xe80u, &tick_ok);
		uint32_t seen = read_guest32((uint64_t)sp - 0x8e4u, &seen_ok);
        char buf[440];
        snprintf(buf, sizeof(buf),
                 "[CALLSITE] seq=%" PRIu64 " pc_qemu=0x%08" PRIx64 " hits=%" PRIu64
                 " lr=0x%08x sp=0x%08x toc=0x%08x r3=0x%08x r4=0x%08x r5=0x%08x r6=0x%08x r7=0x%08x r8=0x%08x"
                 " r16=0x%08x r17=0x%08x r31=0x%08x cr=0x%08x guard_b=0x%08x tick=%08x/%u seen=%08x/%u prev_tb=%08" PRIx64 "/%u ret0=0x%08x ret1=0x%08x ret2=0x%08x r27=0x%08x %s\n",
                 seq, g_cs_pc[idx], h, lr, sp, toc, a0, a1, a2, a3, a4, r8,
				 r16, r17, r31, cr, guard_byte, tick, tick_ok, seen, seen_ok, g_cs_prev_tb,
				 g_cs_prev_tb_enabled && g_cs_prev_tb_valid, ret0, ret1, ret2, r27,
				 (h == 1) ? "first" : "hit");
        qemu_plugin_outs(buf);
    }
    /* #101: at the RD dispatcher, walk the MixedMode switch frame to name the 68k
     * trigger PC one caller above 0x500ecac0 (the connect HEAVY never issues). The
     * dispatcher fires for BOTH the ctx-build (clean PPC chain) and root-closure
     * (MixedMode 0xfe marker) paths, so walk EVERY early hit (capped) rather than only
     * the pow10-sampled ones, or the root-connect hit could be missed. Gated. */
    if (getenv("NS_CALLSITE_MMWALK")) {
        const char *caps = getenv("NS_CALLSITE_MMCAP");
        int cap = caps ? atoi(caps) : MMWALK_CAP;
        if (cap <= 0) cap = MMWALK_CAP;
        /* Optional r25-range filter: only walk when the immediate PPC return context
         * (r25 at 0x500ecac0 = the ppc CFM code that invoked the MixedMode glue) lies
         * in [lo,hi].  Lets a deep boot skip the thousands of generic dispatcher hits
         * and walk only the CFM-region calls (the root-closure connect neighborhood). */
        int pass = 1;
        const char *r25f = getenv("NS_CALLSITE_MMR25");
        if (r25f) {
            uint64_t lo = strtoull(r25f, NULL, 0);
            const char *cl = strchr(r25f, ':');
            uint64_t hi = cl ? strtoull(cl + 1, NULL, 0) : lo;
            uint32_t r25 = read_reg32_vcpu(g_reg_gpr[25]);
            pass = (r25 >= lo && r25 <= hi);
        }
        if (pass && g_mmwalk_emitted < cap) {
            g_mmwalk_emitted++;
            uint64_t sp2 = read_reg32_vcpu(g_reg_sp);
            walk_mixedmode_frame(sp2, g_cs_pc[idx], h);
        }
    }
    /* On the FIRST callsite hit, dump configured memory windows: the dispatcher
     * code (ret0/ret1/ret2) is guaranteed live/mapped at P's entry instant. */
    if (h == 1) do_memdump("callsite-first-hit");
}

/* block-entry trigger for a standalone memdump_pc= (dump once when PC executes). */
static void md_pc_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    do_memdump("memdump_pc");
}

/* block-entry warm-fallback: dump once after g_md_warm blocks (System resident). */
static void md_warm_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (g_md_done) return;
    if (++g_md_blocks >= g_md_warm) do_memdump("warm-fallback");
}

/* Block-entry callback: sample r24/r23 once per block (before any mem access in block) */
static void tb_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (!g_readregs) return;
    resolve_regs_vcpu();
    g_last_r24 = read_reg32_vcpu(g_reg_r24);
    g_last_r23 = read_reg32_vcpu(g_reg_r23);
    /* A7-hunt: only pay the 32-register latch when r24 is in the copy band
     * (0xffca8xxx) — keeps the rest of the boot at the cheap 2-register latch. */
    if ((g_last_r24 & 0xfffff000) == 0xffca8000)
        for (int i = 0; i < 32; i++)
            g_last_allgpr[i] = read_reg32_vcpu(g_reg_allgpr[i]);
}

/* ---- range parsing ---- */
static void add_range(const char *spec)
{
    if (g_n_ranges >= MAX_RANGES) {
        fprintf(stderr, "[MEMWATCH-TRAJ] WARNING: MAX_RANGES (%d) exceeded, ignoring: %s\n",
                MAX_RANGES, spec);
        return;
    }

    uint64_t lo, hi;
    const char *colon = strchr(spec, ':');
    lo = (uint64_t)strtoull(spec, NULL, 0);
    if (colon)
        hi = (uint64_t)strtoull(colon + 1, NULL, 0);
    else
        hi = lo + 3;   /* single 4-byte cell */

    /* align to 4-byte boundaries */
    lo &= ~(uint64_t)3;
    hi = (hi + 3) & ~(uint64_t)3;   /* round hi UP to next 4-byte boundary, then -4 */
    if (hi > lo + 3) hi -= 4;        /* now hi is the BASE of the last 4-byte cell */

    int n = (int)((hi - lo) / 4) + 1;
    if (g_n_cells + n > MAX_CELLS) {
        fprintf(stderr, "[MEMWATCH-TRAJ] WARNING: MAX_CELLS (%d) would be exceeded by range"
                " 0x%" PRIx64 ":0x%" PRIx64 " (%d cells) — clamping\n",
                MAX_CELLS, lo, hi, n);
        n = MAX_CELLS - g_n_cells;
        if (n <= 0) return;
        hi = lo + (uint64_t)(n - 1) * 4;
    }

    struct range *r = &g_ranges[g_n_ranges++];
    r->lo        = lo;
    r->hi        = hi;
    r->cell_base = g_n_cells;
    r->n_cells   = n;
    g_n_cells   += n;
    /* cells are zero-initialized (static storage), known=0 */
}

static void parse_addrs_arg(const char *arg)
{
    /* comma-separated list of range specs */
    char *copy = strdup(arg);
    char *tok  = strtok(copy, ",");
    while (tok) {
        add_range(tok);
        tok = strtok(NULL, ",");
    }
    free(copy);
}

/* ---- hot path: find the cell for a given address ---- */
/* Returns pointer to the cell, or NULL if address is not watched. */
static struct cell *find_cell(uint64_t addr)
{
    /* align addr to 4-byte boundary */
    uint64_t aligned = addr & ~(uint64_t)3;
    for (int i = 0; i < g_n_ranges; i++) {
        const struct range *r = &g_ranges[i];
        if (aligned >= r->lo && aligned <= r->hi) {
            int idx = r->cell_base + (int)((aligned - r->lo) / 4);
            return &g_cells[idx];
        }
    }
    return NULL;
}

static void mem_history_emit(void)
{
    for (unsigned n = 0; n < g_mem_history_count; ++n) {
        unsigned i = (g_mem_history_next + g_mem_history_cap - g_mem_history_count + n) %
                     g_mem_history_cap;
        const struct mem_history_event *event = &g_mem_history[i];
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[MEMWATCH-HISTORY] %s addr=0x%08" PRIx64 " val=0x%08" PRIx64
                 " pc=0x%08" PRIx64 " sz=%u\n",
                 event->is_store ? "st" : "ld", event->addr, event->value,
                 event->pc, event->size);
        qemu_plugin_outs(buf);
    }
}

/* ---- mem callback ---- */
static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info,
                   uint64_t vaddr, void *udata)
{
    (void)vcpu;

    int is_store = qemu_plugin_mem_is_store(info);
    int want = is_store ? 1 : 2;
    if (!(g_access & want))
        return;

    unsigned sz = 1u << qemu_plugin_mem_size_shift(info);
    if (g_size && sz != g_size)
        return;

    /* Read the accessed value (needed by both the cell path and the val path) */
    qemu_plugin_mem_value v = qemu_plugin_mem_get_value(info);
    uint64_t new_val = 0;
    switch (v.type) {
    case QEMU_PLUGIN_MEM_VALUE_U8:  new_val = v.data.u8;  break;
    case QEMU_PLUGIN_MEM_VALUE_U16: new_val = v.data.u16; break;
    case QEMU_PLUGIN_MEM_VALUE_U32: new_val = v.data.u32; break;
    case QEMU_PLUGIN_MEM_VALUE_U64: new_val = v.data.u64; break;
    default: return;
    }

    if (g_lm_after_enabled && !g_lm_after_fired) {
        if (find_cell(vaddr))
            mem_history_append(vaddr, (uint64_t)(uintptr_t)udata, new_val, sz, is_store);
        return;
    }

    /* VALUE-filter path: watch any address whose stored/loaded value matches
     * [g_val_lo,g_val_hi], emitting r24 (the live 68k PC when the writer is the
     * DR store handler pc=0x6806xxxx).  This is the S40.0g enumerator-entry
     * capture.  Independent of the cell/find_cell trajectory path below. */
    if (g_val_active) {
        if (new_val < g_val_lo || new_val > g_val_hi)
            return;
        g_hits++;
        if (g_hits <= g_max) {
            char vbuf[220];
            char vregs[64] = "";
            if (g_readregs)
                snprintf(vregs, sizeof(vregs),
                         " r24=0x%08x r23(A7)=0x%08x", g_last_r24, g_last_r23);
            snprintf(vbuf, sizeof(vbuf),
                     "[MEMWATCH-VAL] seq=%" PRIu64 " %s addr=0x%08" PRIx64
                     " val=0x%08" PRIx32 " pc=0x%08" PRIx64 " sz=%u%s\n",
                     g_hits, is_store ? "st" : "ld", vaddr,
                     (uint32_t)new_val, (uint64_t)(uintptr_t)udata, sz, vregs);
            qemu_plugin_outs(vbuf);
        }
        if (g_stopn && g_hits >= g_stopn) {
            char sbuf[80];
            snprintf(sbuf, sizeof(sbuf),
                     "[MEMWATCH-VAL] stopn=%" PRIu64 " reached — exiting\n",
                     g_stopn);
            qemu_plugin_outs(sbuf);
            exit(0);
        }
        return;
    }

    struct cell *c = find_cell(vaddr);
    if (!c)
        return;

    /* Only emit on value change (or nochange mode) */
    int changed = !c->known || (c->last_val != new_val);
    if (!changed && !g_nochange)
        return;

    g_hits++;

    if (g_hits <= g_max) {
        uint64_t pc = (uint64_t)(uintptr_t)udata;
        uint64_t aligned = vaddr & ~(uint64_t)3;

        /* optionally include last-sampled DR register state (latched at block entry) */
        char buf[300];
        char regs_buf[64] = "";
        if (g_readregs)
            snprintf(regs_buf, sizeof(regs_buf),
                     " r24=0x%08x r23(A7)=0x%08x", g_last_r24, g_last_r23);
        /* A7-hunt: on the first watched write, emit all 32 GPRs on a separate line
         * so the 68k-A7 GPR (a 68k-stack-band pointer) can be identified. */
        if (g_readregs && g_hits <= 2) {
            /* print the block-entry-latched GPRs (latched in tb_exec_cb when
             * r24 was in the copy band; mem_cb register reads return 0 - unsafe). */
            char gbuf[600]; int off = 0;
            off += snprintf(gbuf+off, sizeof(gbuf)-off,
                            "[TRAJ-ALLGPR] seq=%" PRIu64, g_hits);
            for (int i = 0; i < 32 && off < (int)sizeof(gbuf)-16; i++)
                off += snprintf(gbuf+off, sizeof(gbuf)-off, " r%d=0x%08x",
                                i, g_last_allgpr[i]);
            snprintf(gbuf+off, sizeof(gbuf)-off, "\n");
            qemu_plugin_outs(gbuf);
        }

        if (c->known) {
            snprintf(buf, sizeof(buf),
                     "[MEMWATCH-TRAJ] seq=%" PRIu64 " %s addr=0x%08" PRIx64
                     " old=0x%08" PRIx32 " new=0x%08" PRIx32
                     " pc=0x%08" PRIx64 " sz=%u%s%s\n",
                     g_hits,
                     is_store ? "st" : "ld",
                     aligned,
                     (uint32_t)c->last_val,
                     (uint32_t)new_val,
                     pc, sz,
                     changed ? "" : " [nochange]",
                     regs_buf);
        } else {
            snprintf(buf, sizeof(buf),
                     "[MEMWATCH-TRAJ] seq=%" PRIu64 " %s addr=0x%08" PRIx64
                     " old=? new=0x%08" PRIx32
                     " pc=0x%08" PRIx64 " sz=%u%s\n",
                     g_hits,
                     is_store ? "st" : "ld",
                     aligned,
                     (uint32_t)new_val,
                     pc, sz,
                     regs_buf);
        }
        qemu_plugin_outs(buf);
    }

    /* Update cell */
    c->last_val = new_val;
    c->known    = 1;

    if (g_stopn && g_hits >= g_stopn) {
        char buf[96];
        snprintf(buf, sizeof(buf),
                 "[MEMWATCH-TRAJ] stopn=%" PRIu64 " reached — exiting\n", g_stopn);
        qemu_plugin_outs(buf);
        exit(0);
    }
}

/* ---- translate: attach mem cb to matching instructions ---- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    enum qemu_plugin_mem_rw rw =
        (g_access == 1) ? QEMU_PLUGIN_MEM_W :
        (g_access == 2) ? QEMU_PLUGIN_MEM_R : QEMU_PLUGIN_MEM_RW;
    uint64_t lead = qemu_plugin_insn_vaddr(qemu_plugin_tb_get_insn(tb, 0));

    /* When readregs=1, attach a block-entry callback to sample r24/r23 before
     * any mem access in this block.  This avoids calling get_registers() inside
     * a mem callback (which is unsafe).  Pattern from qemu-memwatch-arm-plugin.c. */
    if (g_readregs) {
        struct qemu_plugin_insn *first = qemu_plugin_tb_get_insn(tb, 0);
        qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_exec_cb,
                                             QEMU_PLUGIN_CB_R_REGS, NULL);
        (void)first;
    }

    /* Skip selected targets so their callback sees the preceding transfer TB,
     * not its own entry.  The observer is default-off and cannot affect guest
     * state; a TB leader remains deliberately weaker than a branch-PC claim. */
    if (g_cs_prev_tb_enabled && !cs_is_target(lead))
        qemu_plugin_register_vcpu_tb_exec_cb(tb, cs_prev_tb_exec_cb,
                                             QEMU_PLUGIN_CB_NO_REGS,
                                             (void *)(uintptr_t)lead);

    /* CALLSITE mode: if this block's LEADER is an armed callsite PC, register a
     * block-ENTRY exec cb WITH register access (LR + r3..r7).  Block-entry is the
     * trusted register-read path (per-instruction reads returned garbage). A callsite
     * PC is a routine entry = block leader, so its block-entry state is the pre-exec
     * state at that PC. */
    if (g_n_callsites) {
        for (int ci = 0; ci < g_n_callsites; ci++) {
            if (lead == g_cs_pc[ci]) {
                qemu_plugin_register_vcpu_tb_exec_cb(
                    tb, cs_exec_cb, QEMU_PLUGIN_CB_R_REGS,
                    (void *)(intptr_t)ci);
                break;
            }
        }
    }

    /* MEMDUMP triggers (independent of callsite/mem paths).  Only when a memdump
     * is configured and not yet fired.  Preference: callsite-first-hit (wired in
     * cs_exec_cb) > memdump_pc block-entry > warm-block fallback. */
    if (g_n_memdumps && !g_md_done) {
        if (g_md_has_pc) {
            if (lead == g_md_pc)
                qemu_plugin_register_vcpu_tb_exec_cb(tb, md_pc_exec_cb,
                                                     QEMU_PLUGIN_CB_R_REGS, NULL);
        } else if (g_n_callsites == 0) {
            /* no explicit trigger: fall back to a warm-block counter so System
             * code is resident before we read. */
            qemu_plugin_register_vcpu_tb_exec_cb(tb, md_warm_exec_cb,
                                                 QEMU_PLUGIN_CB_R_REGS, NULL);
        }
    }

    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);

        /* PC LANDMARK mode: if this instruction is an armed landmark, register a
         * per-instruction exec callback.  Independent of the mem-watch path. */
        if (g_n_landmarks) {
            for (int li = 0; li < g_n_landmarks; li++) {
                if (pc == g_lm_pc[li]) {
                    qemu_plugin_register_vcpu_insn_exec_cb(
                        insn, lm_exec_cb, QEMU_PLUGIN_CB_NO_REGS,
                        (void *)(intptr_t)li);
                    break;
                }
            }
        }
        if (g_lm_after_enabled && pc == g_lm_after_pc)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, lm_after_exec_cb, QEMU_PLUGIN_CB_NO_REGS, NULL);
        if (g_lm_branch_enabled && pc == g_lm_branch_from)
            qemu_plugin_register_vcpu_insn_exec_cb(insn, lm_branch_from_cb,
                                                    QEMU_PLUGIN_CB_NO_REGS, NULL);
        if (g_lm_branch_enabled && (pc == g_lm_branch_fallthrough || pc == g_lm_branch_taken))
            qemu_plugin_register_vcpu_insn_exec_cb(insn, lm_branch_to_cb,
                                                    QEMU_PLUGIN_CB_NO_REGS,
                                                    (void *)(uintptr_t)pc);

        /* Mem-watch path only when at least one range is armed OR a value filter
         * is active (avoids attaching a mem callback to every instruction on a
         * PC-only landmark capture).  The val= filter watches ALL addresses. */
        if (g_n_ranges == 0 && !g_val_active)
            continue;
        /* PC filter: skip instructions outside the requested range.
         * Filtering here (translation time) avoids per-access overhead. */
        if (g_pc_filter && !pc_filter_matches(pc))
            continue;
        qemu_plugin_register_vcpu_mem_cb(insn, mem_cb,
                                         QEMU_PLUGIN_CB_NO_REGS,
                                         rw,
                                         (void *)(uintptr_t)pc);
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                            const qemu_info_t *info,
                                            int argc, char **argv)
{
    (void)info;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "addrs=", 6) == 0) {
            parse_addrs_arg(argv[i] + 6);
        } else if (strncmp(argv[i], "addr=", 5) == 0) {
            /* backward-compat: single range */
            add_range(argv[i] + 5);
        } else if (strncmp(argv[i], "access=", 7) == 0) {
            const char *a = argv[i] + 7;
            if (strcmp(a, "r") == 0)       g_access = 2;
            else if (strcmp(a, "rw") == 0) g_access = 3;
            else                           g_access = 1;
        } else if (strncmp(argv[i], "stopn=", 6) == 0) {
            g_stopn = (uint64_t)strtoull(argv[i] + 6, NULL, 0);
        } else if (strncmp(argv[i], "max=", 4) == 0) {
            g_max = (uint64_t)strtoull(argv[i] + 4, NULL, 0);
        } else if (strncmp(argv[i], "size=", 5) == 0) {
            g_size = (unsigned)strtoul(argv[i] + 5, NULL, 0);
        } else if (strncmp(argv[i], "nochange=", 9) == 0) {
            g_nochange = (int)strtol(argv[i] + 9, NULL, 0);
        } else if (strncmp(argv[i], "mem_history=", 12) == 0) {
            g_mem_history_cap = (unsigned)strtoul(argv[i] + 12, NULL, 0);
            if (g_mem_history_cap > MAX_MEM_HISTORY)
                g_mem_history_cap = MAX_MEM_HISTORY;
        } else if (strncmp(argv[i], "val=", 4) == 0) {
            /* val=LO[:HI] — watch by stored/loaded VALUE across all addresses. */
            const char *spec  = argv[i] + 4;
            const char *colon = strchr(spec, ':');
            g_val_lo = (uint64_t)strtoull(spec, NULL, 0);
            g_val_hi = colon ? (uint64_t)strtoull(colon + 1, NULL, 0) : g_val_lo;
            g_val_active = 1;
        } else if (strncmp(argv[i], "readregs=", 9) == 0) {
            g_readregs = (int)strtol(argv[i] + 9, NULL, 0);
        } else if (strncmp(argv[i], "callsite=", 9) == 0) {
            /* CALLSITE list (LR + r3..r7 capture at a target PC): colon-separated. */
            parse_callsite_arg(argv[i] + 9);
        } else if (strncmp(argv[i], "callsite_history=", 17) == 0) {
            g_cs_history_cap = (unsigned)strtoul(argv[i] + 17, NULL, 0);
            if (g_cs_history_cap > MAX_CALLSITE_HISTORY)
                g_cs_history_cap = MAX_CALLSITE_HISTORY;
        } else if (strncmp(argv[i], "callsite_prev_tb=", 17) == 0) {
            g_cs_prev_tb_enabled = strtol(argv[i] + 17, NULL, 0) != 0;
        } else if (strncmp(argv[i], "memdump=", 8) == 0) {
            /* MEMDUMP list (guest memory read at a trigger): colon-separated
             * ADDR[/WORDS] entries. */
            parse_memdump_arg(argv[i] + 8);
        } else if (strncmp(argv[i], "memdump_pc=", 11) == 0) {
            g_md_pc = (uint64_t)strtoull(argv[i] + 11, NULL, 0);
            g_md_has_pc = 1;
        } else if (strncmp(argv[i], "memdump_warm=", 13) == 0) {
            g_md_warm = (uint64_t)strtoull(argv[i] + 13, NULL, 0);
        } else if (strncmp(argv[i], "pcs=", 4) == 0) {
            /* PC LANDMARK list (ss-trajdiff oracle capture): colon-separated. */
            parse_pcs_arg(argv[i] + 4);
        } else if (strncmp(argv[i], "pcs_after=", 10) == 0) {
            g_lm_after_pc = (uint64_t)strtoull(argv[i] + 10, NULL, 0);
            g_lm_after_enabled = 1;
        } else if (strncmp(argv[i], "pcs_branch=", 11) == 0) {
            if (!parse_branch_arg(argv[i] + 11)) {
                fprintf(stderr, "[LANDMARK-BRANCH] ERROR: expected from:fallthrough:taken\n");
                return -1;
            }
        } else if (strncmp(argv[i], "pcset=", 6) == 0) {
            /* Disjoint exact PC list for a bounded group of static store sites. */
            parse_pcset_arg(argv[i] + 6);
        } else if (strncmp(argv[i], "pc=", 3) == 0) {
            /* PC filter: pc=0xLO  or  pc=0xLO:0xHI
             * When active, only instructions in [g_pc_lo, g_pc_hi] get a
             * mem callback registered.  A single address (no colon) watches
             * exactly that one instruction PC. */
            const char *spec  = argv[i] + 3;
            const char *colon = strchr(spec, ':');
            g_pc_lo = (uint64_t)strtoull(spec, NULL, 0);
            g_pc_hi = colon ? (uint64_t)strtoull(colon + 1, NULL, 0) : g_pc_lo;
            g_pc_filter = 1;
            g_pc_range_filter = 1;
        }
    }

    if (g_lm_after_enabled && g_n_landmarks == 0) {
        fprintf(stderr, "[LANDMARK-SCOPE] ERROR: pcs_after requires pcs=targets\n");
        return -1;
    }
    if (g_mem_history_cap && (!g_lm_after_enabled || g_val_active || g_n_ranges == 0)) {
        fprintf(stderr, "[MEMWATCH-HISTORY] ERROR: requires pcs_after plus fixed addr(s), not val=\n");
        return -1;
    }
    if (g_cs_history_cap && (!g_lm_after_enabled || g_n_callsites == 0)) {
        fprintf(stderr, "[CALLSITE-HISTORY] ERROR: requires pcs_after plus callsite=\n");
        return -1;
    }
    if (g_lm_after_enabled) {
        for (int i = 0; i < g_n_landmarks; i++) {
            if (g_lm_pc[i] == g_lm_after_pc) {
                fprintf(stderr, "[LANDMARK-SCOPE] ERROR: pcs_after must not also be a target\n");
                return -1;
            }
        }
    }

    /* Emit install summary */
    {
        char buf[640];
        int pos = snprintf(buf, sizeof(buf),
                 "[MEMWATCH-TRAJ] install: access=%s size=%u stopn=%" PRIu64
                 " max=%" PRIu64 " nochange=%d readregs=%d"
                 " pc_filter=%s ranges=%d:\n",
                 g_access == 1 ? "w" : g_access == 2 ? "r" : "rw",
                 g_size, g_stopn, g_max, g_nochange, g_readregs,
                 g_pc_filter ? "active" : "none",
                 g_n_ranges);
        if (g_pc_range_filter && pos < (int)sizeof(buf) - 60) {
            pos += snprintf(buf + pos, sizeof(buf) - pos,
                            "  pc_range: 0x%08" PRIx64 ":0x%08" PRIx64 "\n",
                            g_pc_lo, g_pc_hi);
        }
        for (int i = 0; i < g_n_pc_set && pos < (int)sizeof(buf) - 48; ++i)
            pos += snprintf(buf + pos, sizeof(buf) - pos,
                            "  pcset[%d]: 0x%08" PRIx64 "\n", i, g_pc_set[i]);
        for (int i = 0; i < g_n_ranges && pos < (int)sizeof(buf) - 80; i++) {
            pos += snprintf(buf + pos, sizeof(buf) - pos,
                            "  range[%d]: 0x%08" PRIx64 ":0x%08" PRIx64
                            " (%d cells, cell_base=%d)\n",
                            i, g_ranges[i].lo, g_ranges[i].hi,
                            g_ranges[i].n_cells, g_ranges[i].cell_base);
        }
        qemu_plugin_outs(buf);
    }

    /* Announce armed PC landmarks so the fold step knows the ARMED set (a landmark
     * armed but never emitted = ORACLE TRUE-NEG, not unmeasured). */
    if (g_n_landmarks && !g_lm_after_enabled) {
        lm_announce_armed();
    } else if (g_lm_after_enabled) {
        char lbuf[128];
        snprintf(lbuf, sizeof(lbuf),
                 "[LANDMARK-SCOPE] state=WAIT anchor_qemu=0x%08" PRIx64 "\n",
                 g_lm_after_pc);
        qemu_plugin_outs(lbuf);
    }

    /* Without a scope, an armed-but-silent callsite is a real oracle negative.
     * With one, lm_after_exec_cb announces it only after the occurrence exists. */
    if (g_n_callsites && !g_lm_after_enabled)
        cs_announce_armed();

    /* Announce armed memdumps (armed-but-never-emitted = trigger never fired =
     * ORACLE TRUE-NEG, not unmeasured — same discipline as landmarks/callsites). */
    if (g_n_memdumps) {
        char mbuf[160];
        snprintf(mbuf, sizeof(mbuf),
                 "[MEMDUMP-ARM] count=%d trigger=%s\n", g_n_memdumps,
                 g_n_callsites ? "callsite-first-hit" :
                 g_md_has_pc   ? "memdump_pc" : "warm-fallback");
        qemu_plugin_outs(mbuf);
        for (int i = 0; i < g_n_memdumps; i++) {
            snprintf(mbuf, sizeof(mbuf),
                     "[MEMDUMP-ARM] tag=%d vaddr=0x%08" PRIx64 " words=%d\n",
                     i, g_md_addr[i], g_md_words[i]);
            qemu_plugin_outs(mbuf);
        }
    }

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    return 0;
}
