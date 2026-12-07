/*
 *  Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop).
 *  Not stock SheepShaver / QEMU.  Env knobs are MMTRACK_-prefixed; QEMU plugin
 *  args are plain (not env vars).
 *
 *  qemu-mmtrack-plugin.c — MixedMode-aware CALLER-CHAIN tracker.
 *
 *  WHY (the tool that replaces "we need DingusPPC"):
 *    Naive back-chaining into a target PC dies at the Mac's 68k<->PPC MixedMode
 *    boundary: the switch installs a SYNTHETIC return marker (0xffXXXXXX-class,
 *    the CFM/MixedMode return glue) on the stack, so walking saved LR/return
 *    addresses backward hits the glue and loses the REAL caller.  This plugin
 *    instead reconstructs the caller chain FORWARD: it maintains a SHADOW CALL
 *    STACK by observing calls/returns as they execute, so it records the true
 *    call SOURCE (native PPC PC, or the 68k PC in r24) — not the synthetic
 *    return.  When execution reaches a configured target PC it dumps the shadow
 *    stack = the reconstructed caller chain, crossing every MixedMode switch.
 *
 *  ORACLE MODEL (QEMU mac99, 9.0.1 ROM; Rule 0: SS-virt = QEMU-virt - 0xafc00000):
 *    - Native PPC (ROM/NK/CFM) runs directly; its 68k PCs live in r24 while the
 *      DR/Apple 68LC040 emulator interprets 68k.  The emulator DISPATCH ARENA is
 *      a PPC-PC band (default 0x68060000..0x68070000, per qemu-r24-plugin.c).
 *    - "In 68k world" == the executing block PC (nip) is inside that band.  The
 *      68k PC being interpreted is r24 (genuine bands: ROM 0xffc0xxxx, RAM
 *      System 0x00exxxxx).
 *    - A MixedMode OUTBOUND call = execution LEAVES the dispatch arena for a
 *      native PPC target: at that instant r24 holds the 68k PC that issued the
 *      call (the "68k caller"), and the native target is the CFM/ROM worker.
 *      That transition is pushed as a frame so the chain stays continuous; the
 *      synthetic 0xffXXXXXX return marker is IGNORED (we recorded the source).
 *
 *  WHAT IT TRACKS
 *    1. NATIVE PPC shadow stack (per-insn exec cbs on call/return insns):
 *         CALL   = bl / bla / bcl / bctrl / bclrl / bcctrl (LK=1 branches)
 *         RETURN = blr / bclr (XL bclr, LK=0)
 *       push {src_pc, target} on call; pop on return.
 *    2. MixedMode frames: entering the dispatch arena pushes a MM_ENTER frame
 *       (native src -> 68k), leaving it for a native target pushes a
 *       MM_68K_CALL frame {r24 = 68k caller, native target}.
 *    3. Fallback RING of the last N (block_pc, r24) transitions — dumped too, so
 *       even if shadow-stack discipline slips on odd control flow, the raw
 *       recent-execution trail (which contains the enumerator's 68k PC just
 *       before the target) is preserved.
 *
 *  CAVEAT — r24 at blob-exit can be a DATA pointer, NOT a code PC.  When the
 *    emulator blob exits, r24 holds whatever the DR handler last loaded; on a
 *    data-fetch path that is a data ADDRESS (an RD/parcel-table pointer or
 *    CallUniversalProc glue), not the interpreted 68k PC.  The S40 capture read
 *    blob-exit r24=0x0006fee2 as "the 68k enumerator PC" — it is NOT: it
 *    disassembles to garbage; 0x0006fee2 is a data pointer into a MixedMode
 *    RoutineDescriptor / parcel-table entry in the section directory 0x0006fee0
 *    (parcel image 0x0006e210, ncod "ProcessMgrSupport").  ALWAYS disasm-validate
 *    a reported "PC" before citing it (corrected S40 wallbreaker residual
 *    ce6bc3934).  NB: the raw 0x00f12xxx/0x00f14xxx frame values on the connect
 *    caller-chain are EMPTY/unmapped at connect time — NOT CFM-in-RAM; the
 *    connect machinery is entirely ROM (0x500e2544 <- 0x500dcc5c <- 0x500ecac0).
 *
 *  CAVEAT — the arena band MUST span the whole emulator blob (0x68000000..
 *    0x68100000), not just the ~0x6806x dispatcher core.  With the narrow
 *    default, every 68k opcode's semantic routine reads as "native" and the
 *    plugin emits a spurious MixedMode frame per instruction (observed depth
 *    ~6.95M/insn).  Set MMTRACK_ARENA_LO=0x68000000 MMTRACK_ARENA_HI=0x68100000.
 *
 *  TARGET / OUTPUT
 *    MMTRACK_TARGET=0xADDR      native PPC PC to trigger a dump.  If < 0x80000000
 *                              it is treated as an SS-virt address and rebased to
 *                              QEMU-virt by +0xafc00000 (Rule 0).  e.g.
 *                              0x500e2544 -> 0xffce2544.
 *    MMTRACK_TARGET_RAW=0xADDR  exact QEMU-virt target (no rebase).
 *    MMTRACK_TARGET_WORDS=W,... exact PPC instruction words at a translated
 *                              block entry (up to 8). The first matching block
 *                              becomes the native target; useful for relocated
 *                              PEF exports whose runtime address is unknown.
 *    MMTRACK_TARGET_WORDS_FOLLOW=DELTA
 *                              after TARGET_WORDS resolves, also trigger at the
 *                              signed byte DELTA from that relocated match. This
 *                              keeps two routines in one PEF comparable without
 *                              baking a launch-specific heap address into a run.
 *    MMTRACK_TARGET_WORDS_FOLLOW_R4=VALUE
 *                              qualify the relative target by exact entry r4;
 *                              useful when the follower is a shared import stub.
 *    MMTRACK_TARGET_R24=0xADDR  trigger when the interpreted 68k PC (r24) reaches
 *                              this value (a 68k-PC target instead of native).
 *    MMTRACK_AFTER_R24=N        with TARGET_R24, wait for N subsequent translated
 *                              blocks before dumping (default 0 = dump at target).
 *                              This preserves the forward PPC boundary after an
 *                              exact 68k anchor instead of showing only its lead-in.
 *    MMTRACK_OUT=/path          also write the dump to this file (default: only
 *                              qemu_plugin_outs, which needs QEMU `-d plugin`).
 *    MMTRACK_RING=N             fallback ring depth (default 512, max 65536).
 *    MMTRACK_DEC_RING=N         retain the last N guest mtspr-DEC writes and
 *                              dump {site,value,r24} at the target (default 0,
 *                              max 65536). This is read-only and lets a QEMU
 *                              oracle run be compared with SheepShaver's VCLK
 *                              DEC-write census at the same execution anchor.
 *    MMTRACK_PC_EVENTS=P[@W],... emit a live, line-ordered register snapshot when
 *                              any exact PPC instruction PC executes. Optional
 *                              W is the required raw instruction word and is the
 *                              positive control for virtual-address reuse. Values
 *                              below 0x80000000 are SS-space and rebased by Rule
 *                              0; QEMU-virtual values are accepted unchanged.
 *                              This is intended for sparse device-lifecycle
 *                              landmarks so QEMU `-trace` device events and ROM
 *                              IACK/EOI sites share one chronological qemu.log.
 *    MMTRACK_PC_EVENTS_RAW=P[@W],...
 *                              same instrument with exact QEMU guest PCs (no
 *                              Rule-0 rebase), for relocated/identity-mapped RAM.
 *    MMTRACK_PC_EVENTS_MAX=N    cap live snapshots (default 256, max 65536).
 *    MMTRACK_ARENA_LO/HI=0xADDR dispatch-arena band (default 0x68060000/0x68070000).
 *    MMTRACK_MAXHITS=N          dump on the first N target hits then stop (default 1).
 *    MMTRACK_NOEXIT=1           dump but keep running (default: exit after last hit).
 *
 *  BUILD (installed plugin header + glib; macOS needs dynamic_lookup so the
 *  qemu_plugin_* symbols resolve at dlopen):
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-mmtrack-plugin.c $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-mmtrack-plugin.so
 *  (On Linux the flag is the default and harmless.)
 *
 *  RUN (via the rig so the mac99 cmdline + assets are supplied; -d plugin routes
 *  qemu_plugin_outs to qemu.log):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-mmtrack-plugin.so -d plugin" \
 *      MMTRACK_TARGET=0x500e2544 MMTRACK_OUT=/tmp/mmtrack.txt \
 *      SheepShaver/tools/qemu-rig.sh --timeout 25
 *
 *  CAVEATS
 *   - Behavioral/PC oracle only (same as qemu-r24-plugin.c): 68k PCs (r24) and
 *     ROM PPC PCs transfer under Rule 0; QEMU device-MMIO addresses do NOT.
 *   - The dispatch-arena band is a heuristic (from qemu-r24-plugin.c).  If a run
 *     shows no MM frames but the ring clearly crosses into 68k r24 values, widen
 *     MMTRACK_ARENA_LO/HI or trust the ring trail (dumped regardless).
 *   - Shadow-stack discipline can slip on longjmp/exception unwinds; the ring is
 *     the honest fallback and is always dumped.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* ---------------- PPC branch classification ---------------- */
#define PPC_PRIMARY(raw)  (((raw) >> 26) & 0x3f)
#define PPC_XO(raw)       (((raw) >> 1) & 0x3ff)
#define PPC_LK(raw)       ((raw) & 1u)
#define PPC_AA(raw)       (((raw) >> 1) & 1u)

/* branch kinds */
enum { BR_NONE = 0, BR_CALL_REL, BR_CALL_CTR, BR_CALL_LR, BR_RET };

/* classify a raw (host-endian-corrected) PPC instruction word.
 * out_target set for BR_CALL_REL (static); 0 otherwise. */
static int classify_branch(uint32_t raw, uint64_t pc, uint64_t *out_target)
{
    *out_target = 0;
    uint32_t op = PPC_PRIMARY(raw);
    if (op == 18) {                 /* b / bl / ba / bla */
        if (!PPC_LK(raw)) return BR_NONE;      /* plain jump (tail) */
        int32_t li = (int32_t)(raw & 0x03fffffc);
        li = (li << 6) >> 6;                   /* sign-extend 26-bit */
        *out_target = PPC_AA(raw) ? (uint64_t)(uint32_t)li : (pc + li);
        return BR_CALL_REL;                    /* bl / bla */
    }
    if (op == 16) {                 /* bc / bcl */
        if (!PPC_LK(raw)) return BR_NONE;
        int32_t bd = (int32_t)(raw & 0x0000fffc);
        bd = (bd << 16) >> 16;                 /* sign-extend 16-bit */
        *out_target = PPC_AA(raw) ? (uint64_t)(uint32_t)bd : (pc + bd);
        return BR_CALL_REL;                    /* bcl */
    }
    if (op == 19) {                 /* XL-form: bclr / bcctr */
        uint32_t xo = PPC_XO(raw);
        if (xo == 16) {                        /* bclr / bclrl */
            return PPC_LK(raw) ? BR_CALL_LR : BR_RET;  /* bclrl=call, blr=return */
        }
        if (xo == 528) {                       /* bcctr / bcctrl */
            return PPC_LK(raw) ? BR_CALL_CTR : BR_NONE; /* bctr=computed jump */
        }
    }
    return BR_NONE;
}

/* ---------------- register handles ---------------- */
static struct qemu_plugin_register *g_reg_r24 = NULL;
static struct qemu_plugin_register *g_reg_lr  = NULL;
static struct qemu_plugin_register *g_reg_ctr = NULL;
static struct qemu_plugin_register *g_reg_sp  = NULL;   /* r1 */
static struct qemu_plugin_register *g_reg_gpr[32];
static int        g_regs_resolved = 0;
static GByteArray *g_regbuf = NULL;

static void resolve_regs(void)
{
    if (g_regs_resolved) return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        if (strcmp(d->name, "r24") == 0) g_reg_r24 = d->handle;
        else if (strcmp(d->name, "r1") == 0) g_reg_sp = d->handle;
        else if (strcmp(d->name, "lr") == 0) g_reg_lr = d->handle;
        else if (strcmp(d->name, "ctr") == 0) g_reg_ctr = d->handle;
        if (d->name[0] == 'r') {
            char *end = NULL;
            long r = strtol(d->name + 1, &end, 10);
            if (end && *end == '\0' && r >= 0 && r < 32)
                g_reg_gpr[r] = d->handle;
        }
    }
    g_array_free(regs, TRUE);
}

static uint32_t read_reg32(struct qemu_plugin_register *h)
{
    if (!h) return 0;
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf)) return 0;
    guint n = g_regbuf->len;
    if (n < 4) return 0;
    const guint8 *p = g_regbuf->data + (n - 4);   /* target big-endian; low 32 = last 4 */
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---------------- shadow call stack ---------------- */
enum { FR_PPC = 0, FR_MM_ENTER, FR_MM_68K_CALL };
#define STK_MAX 256
typedef struct {
    int      kind;      /* FR_* */
    uint32_t src;       /* native call-site PC, or 68k r24 for FR_MM_68K_CALL */
    uint32_t target;    /* callee entry (native PC), best-effort */
    uint32_t r24;       /* interpreted 68k PC at the time (context) */
} frame_t;
static frame_t g_stk[STK_MAX];
static int     g_sp = 0;

static void stk_push(int kind, uint32_t src, uint32_t target, uint32_t r24)
{
    if (g_sp < STK_MAX) {
        g_stk[g_sp].kind = kind;
        g_stk[g_sp].src = src;
        g_stk[g_sp].target = target;
        g_stk[g_sp].r24 = r24;
    }
    g_sp++;   /* still count overflow so pops re-balance */
}
static void stk_pop(void)
{
    if (g_sp > 0) g_sp--;
}

/* ---------------- fallback transition ring ---------------- */
static uint32_t  g_ring_n = 512;
static uint32_t *g_ring_pc  = NULL;   /* block_pc */
static uint32_t *g_ring_r24 = NULL;
static uint32_t  g_ring_idx = 0;      /* monotonic count */
static void ring_put(uint32_t pc, uint32_t r24)
{
    if (!g_ring_pc) return;
    uint32_t s = g_ring_idx % g_ring_n;
    g_ring_pc[s]  = pc;
    g_ring_r24[s] = r24;
    g_ring_idx++;
}

/* ---------------- optional guest mtdec ring ----------------
 * PPC mtspr encodes SPR halves swapped; DEC is SPR 22. The callback reads the
 * source GPR at execution time, so this records the value the unmodified guest
 * actually programs rather than inferring it from exception cadence. */
typedef struct {
    uint32_t pc;
    uint32_t value;
    uint32_t r24;
} dec_event_t;
static uint32_t     g_dec_ring_n = 0;
static dec_event_t *g_dec_ring = NULL;
static uint64_t     g_dec_count = 0;

typedef struct { uint32_t pc; uint8_t rs; } dec_site_t;

static void dec_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    dec_site_t *s = (dec_site_t *)udata;
    resolve_regs();
    uint64_t ordinal = g_dec_count++;
    if (!g_dec_ring_n || !g_dec_ring) return;
    uint32_t slot = (uint32_t)(ordinal % g_dec_ring_n);
    g_dec_ring[slot].pc = s->pc;
    g_dec_ring[slot].value = read_reg32(g_reg_gpr[s->rs]);
    g_dec_ring[slot].r24 = read_reg32(g_reg_r24);
}

/* ---------------- config ---------------- */
static uint32_t g_target = 0;          /* native PPC target (QEMU-virt) */
static uint32_t g_target_r24 = 0;      /* 68k-PC target */
#define TARGET_WORDS_MAX 8
static uint32_t g_target_words[TARGET_WORDS_MAX];
static uint32_t g_target_words_n = 0;
static uint32_t g_target_words_match = 0;
static int32_t  g_target_words_follow_delta = 0;
static uint32_t g_target_words_follow = 0;
static uint32_t g_target_words_follow_r4 = 0;
static int      g_target_words_follow_r4_set = 0;
static uint32_t g_arena_lo = 0x68060000u;
static uint32_t g_arena_hi = 0x68070000u;
static int      g_maxhits = 1;
static int      g_noexit = 0;
static int      g_hits = 0;
static uint32_t g_after_r24 = 0;      /* translated blocks to retain after r24 hit */
static uint32_t g_after_left = 0;
static int      g_after_armed = 0;
static FILE    *g_out = NULL;

#define PC_EVENTS_MAX 64
typedef struct {
    uint32_t pc;
    uint32_t word;
    int has_word;
} pc_event_spec_t;
static pc_event_spec_t g_pc_events[PC_EVENTS_MAX];
static uint32_t g_pc_events_n = 0;
static uint32_t g_pc_events_max = 256;
static uint64_t g_pc_events_count = 0;
static int64_t g_pc_events_first_us = 0;
static int64_t g_pc_events_last_us = 0;
static int g_pc_events_count_only = 0;

/* world tracking */
static int      g_in_arena = 0;        /* was last block inside the dispatch arena */
static uint32_t g_last_r24 = 0;

static void outln(const char *s)
{
    qemu_plugin_outs(s);
    if (g_out) { fputs(s, g_out); }
}

/* Sparse, LIVE output is deliberate: unlike the rings dumped at exit, these
 * lines retain ordering relative to QEMU's device trace lines in qemu.log. */
static void pc_event_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    const pc_event_spec_t *s = (const pc_event_spec_t *)udata;
    uint64_t seq = g_pc_events_count++;
    int64_t now_us = g_get_monotonic_time();
    if (seq == 0) g_pc_events_first_us = now_us;
    g_pc_events_last_us = now_us;
    if (seq >= g_pc_events_max) return;
    uint32_t ss = s->pc >= 0xffc00000u ? s->pc - 0xafc00000u : s->pc;
    char b[512];

    /* Some QEMU builds reject register reads from an instruction callback
     * (api.c's current_cpu assertion).  Frequency/timing censuses do not need
     * registers, so keep that host limitation from becoming a false guest
     * MISS by offering an exact guarded-PC-only path. */
    if (g_pc_events_count_only) {
        snprintf(b, sizeof(b),
                 "[MMTRACK-PC] seq=%" PRIu64 " pc=%08x ss=%08x "
                 "host_us=%" PRId64 " count-only\n",
                 seq + 1, s->pc, ss, now_us);
        outln(b);
        return;
    }

    resolve_regs();
    snprintf(b, sizeof(b),
             "[MMTRACK-PC] seq=%" PRIu64 " pc=%08x ss=%08x "
             "r1=%08x r11=%08x r20=%08x r22=%08x r23=%08x r24=%08x "
             "r26=%08x r27=%08x r28=%08x r29=%08x r30=%08x\n",
             seq + 1, s->pc, ss,
             read_reg32(g_reg_gpr[1]), read_reg32(g_reg_gpr[11]),
             read_reg32(g_reg_gpr[20]), read_reg32(g_reg_gpr[22]),
             read_reg32(g_reg_gpr[23]), read_reg32(g_reg_gpr[24]),
             read_reg32(g_reg_gpr[26]), read_reg32(g_reg_gpr[27]),
             read_reg32(g_reg_gpr[28]), read_reg32(g_reg_gpr[29]),
             read_reg32(g_reg_gpr[30]));
    outln(b);
}

static void dump_chain(const char *reason, uint32_t hitval)
{
    char b[320];
    snprintf(b, sizeof(b),
             "[MMTRACK] ==== caller chain dump (reason=%s hit=0x%08x "
             "host_us=%" PRId64 " depth=%d ring=%u) ====\n",
             reason, hitval, g_get_monotonic_time(), g_sp, g_ring_idx);
    outln(b);
    snprintf(b, sizeof(b),
             "[MMTRACK] hit regs r1=%08x r3=%08x r4=%08x r5=%08x r6=%08x "
             "r8=%08x r11=%08x r16=%08x "
             "r17=%08x r18=%08x r22=%08x r24=%08x lr=%08x ctr=%08x\n",
             read_reg32(g_reg_gpr[1]), read_reg32(g_reg_gpr[3]),
             read_reg32(g_reg_gpr[4]), read_reg32(g_reg_gpr[5]),
             read_reg32(g_reg_gpr[6]), read_reg32(g_reg_gpr[8]),
             read_reg32(g_reg_gpr[11]), read_reg32(g_reg_gpr[16]),
             read_reg32(g_reg_gpr[17]), read_reg32(g_reg_gpr[18]),
             read_reg32(g_reg_gpr[22]), read_reg32(g_reg_gpr[24]),
             read_reg32(g_reg_lr), read_reg32(g_reg_ctr));
    outln(b);
    outln("[MMTRACK] shadow stack (innermost first; SS-virt = QEMU-virt - 0xafc00000):\n");
    int shown = g_sp > STK_MAX ? STK_MAX : g_sp;
    if (g_sp > STK_MAX) {
        snprintf(b, sizeof(b),
                 "[MMTRACK]   (stack overflowed: %d frames, showing top %d)\n",
                 g_sp, STK_MAX);
        outln(b);
    }
    for (int i = shown - 1; i >= 0; i--) {
        frame_t *f = &g_stk[i];
        const char *k = f->kind == FR_PPC ? "PPC-call"
                      : f->kind == FR_MM_ENTER ? "MM-enter(native->68k)"
                      : "MM-68k-call(68k->native)";
        if (f->kind == FR_MM_68K_CALL)
            snprintf(b, sizeof(b),
                     "[MMTRACK]   #%02d %-24s 68k_caller_r24=0x%08x -> native=0x%08x\n",
                     shown - 1 - i, k, f->src, f->target);
        else
            snprintf(b, sizeof(b),
                     "[MMTRACK]   #%02d %-24s src=0x%08x -> target=0x%08x (r24=0x%08x)\n",
                     shown - 1 - i, k, f->src, f->target, f->r24);
        outln(b);
    }
    if (g_dec_ring_n) {
        snprintf(b, sizeof(b),
                 "[MMTRACK] guest mtdec writes: count=%" PRIu64 " retained=%u\n",
                 g_dec_count,
                 g_dec_count < g_dec_ring_n ? (uint32_t)g_dec_count : g_dec_ring_n);
        outln(b);
    } else {
        outln("[MMTRACK] guest mtdec ring: disabled\n");
    }
    if (g_dec_ring_n && g_dec_ring) {
        uint32_t have = g_dec_count < g_dec_ring_n ? (uint32_t)g_dec_count : g_dec_ring_n;
        uint32_t start = g_dec_count < g_dec_ring_n ? 0
                       : (uint32_t)(g_dec_count % g_dec_ring_n);
        uint64_t first_ordinal = g_dec_count - have + 1;
        for (uint32_t k = 0; k < have; ++k) {
            uint32_t s = (start + k) % g_dec_ring_n;
            snprintf(b, sizeof(b),
                     "[MMTRACK]   mtdec #%-6" PRIu64 " pc=%08x value=%08x r24=%08x\n",
                     first_ordinal + k, g_dec_ring[s].pc,
                     g_dec_ring[s].value, g_dec_ring[s].r24);
            outln(b);
        }
    }
    /* fallback ring: last min(ring_n, ring_idx) transitions, oldest first */
    outln("[MMTRACK] fallback transition ring (oldest first; block_pc r24):\n");
    uint32_t have = g_ring_idx < g_ring_n ? g_ring_idx : g_ring_n;
    uint32_t start = g_ring_idx < g_ring_n ? 0 : (g_ring_idx % g_ring_n);
    for (uint32_t k = 0; k < have; k++) {
        uint32_t s = (start + k) % g_ring_n;
        snprintf(b, sizeof(b), "[MMTRACK]   %08x  r24=%08x\n",
                 g_ring_pc[s], g_ring_r24[s]);
        outln(b);
    }
    outln("[MMTRACK] ==== end chain ====\n");
    if (g_out) fflush(g_out);
}

static void maybe_hit(const char *reason, uint32_t hitval)
{
    g_hits++;
    dump_chain(reason, hitval);
    if (g_hits >= g_maxhits && !g_noexit)
        exit(0);   /* fires atexit; dump is already flushed */
}

/* ---------------- per-insn call/return callback ---------------- */
/* udata packs {pc, kind}: we allocate a small struct per classified insn. */
typedef struct { uint32_t pc; uint32_t target; int kind; } site_t;

static void call_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    site_t *s = (site_t *)udata;
    resolve_regs();
    uint32_t r24 = read_reg32(g_reg_r24);
    if (s->kind == BR_RET) {
        stk_pop();
        return;
    }
    uint32_t tgt = s->target;
    if (s->kind == BR_CALL_CTR) tgt = read_reg32(g_reg_ctr);
    else if (s->kind == BR_CALL_LR) tgt = read_reg32(g_reg_lr);
    stk_push(FR_PPC, s->pc, tgt, r24);
}

/* ---------------- per-block callback: world tracking + target ---------------- */
static void block_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    uint32_t block_pc = (uint32_t)(uintptr_t)udata;
    resolve_regs();
    uint32_t r24 = read_reg32(g_reg_r24);
    g_last_r24 = r24;

    int in_arena = (block_pc >= g_arena_lo && block_pc <= g_arena_hi);

    /* MixedMode world transitions */
    if (in_arena && !g_in_arena) {
        /* native -> 68k: entering the DR dispatch arena */
        stk_push(FR_MM_ENTER, block_pc, block_pc, r24);
    } else if (!in_arena && g_in_arena) {
        /* 68k -> native: the interpreted 68k code (r24) issued a native call.
         * Record the 68k caller (r24) -> native target (this block). The
         * synthetic 0xffXXXXXX return glue is intentionally NOT consulted. */
        stk_push(FR_MM_68K_CALL, r24, block_pc, r24);
    }
    g_in_arena = in_arena;

    ring_put(block_pc, r24);

    /* An exact r24 target normally dumps at the block where it is first seen,
     * which is ideal for caller reconstruction but cannot show where the ROM
     * goes next. AFTER_R24 delays that same read-only dump by a bounded number
     * of translated blocks. Count only callbacks AFTER the arming callback so
     * N has the literal meaning documented above. */
    if (g_after_armed) {
        if (--g_after_left == 0) {
            g_after_armed = 0;
            maybe_hit("r24-after", g_target_r24);
        }
        return;
    }

    if (g_target && block_pc == g_target)
        maybe_hit("native-target", block_pc);
    else if (g_target_words_follow && block_pc == g_target_words_follow) {
        /* A fragment can route many operations through one import stub. Apply
         * the optional ABI-argument guard at execution, after relocation, so a
         * shared helper cannot masquerade as the operation under study. */
        if (!g_target_words_follow_r4_set ||
            read_reg32(g_reg_gpr[4]) == g_target_words_follow_r4)
            maybe_hit("signature-relative-target", block_pc);
    }
    else if (g_target_r24 && r24 == g_target_r24) {
        if (g_after_r24) {
            g_after_armed = 1;
            g_after_left = g_after_r24;
        } else {
            maybe_hit("r24-target", r24);
        }
    }
}

/* ---------------- translate callback ---------------- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    if (n == 0) return;
    struct qemu_plugin_insn *first = qemu_plugin_tb_get_insn(tb, 0);
    uint32_t block_pc = (uint32_t)qemu_plugin_insn_vaddr(first);

    /* Relocation-independent native target. PEF code words are compared only
     * at a translated block entry and only until the first exact match. The
     * eventual execution still goes through the ordinary native-target path,
     * so its ring/caller-chain semantics are identical to MMTRACK_TARGET_RAW. */
    if (g_target_words_n && !g_target_words_match && n >= g_target_words_n) {
        uint32_t i;
        for (i = 0; i < g_target_words_n; ++i) {
            struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
            uint32_t raw = 0;
            qemu_plugin_insn_data(insn, &raw, sizeof(raw));
            raw = __builtin_bswap32(raw);      /* target is big-endian PPC */
            if (raw != g_target_words[i]) break;
        }
        if (i == g_target_words_n) {
            char b[192];
            g_target_words_match = block_pc;
            g_target = block_pc;
            /* The delta is meaningful only after the signature has supplied
             * this launch's relocation base. A zero delta means "no follower"
             * because the signature target itself is already observed. */
            if (g_target_words_follow_delta)
                g_target_words_follow =
                    block_pc + (uint32_t)g_target_words_follow_delta;
            snprintf(b, sizeof(b),
                     "[MMTRACK] target words matched at native=0x%08x (%u words)"
                     " follow=0x%08x delta=%" PRId32 "\n",
                     block_pc, g_target_words_n, g_target_words_follow,
                     g_target_words_follow_delta);
            outln(b);
        }
    }

    /* world-tracking + target detection: every block */
    qemu_plugin_register_vcpu_tb_exec_cb(tb, block_exec_cb, QEMU_PLUGIN_CB_R_REGS,
                                         (void *)(uintptr_t)block_pc);

    /* per-insn call/return classification */
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint32_t raw = 0;
        qemu_plugin_insn_data(insn, &raw, sizeof(raw));
        raw = __builtin_bswap32(raw);      /* target is big-endian PPC */
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        uint64_t tgt = 0;
        int kind = classify_branch(raw, pc, &tgt);
        if (kind != BR_NONE) {
            site_t *s = (site_t *)malloc(sizeof(site_t));  /* bounded by code size */
            s->pc = (uint32_t)pc;
            s->target = (uint32_t)tgt;
            s->kind = kind;
            qemu_plugin_register_vcpu_insn_exec_cb(insn, call_exec_cb,
                                                   QEMU_PLUGIN_CB_R_REGS, s);
        }

        if (g_dec_ring_n && PPC_PRIMARY(raw) == 31 && PPC_XO(raw) == 467) {
            uint32_t spr = ((raw >> 16) & 0x1fu) | ((raw >> 6) & 0x3e0u);
            if (spr == 22) {
                dec_site_t *s = (dec_site_t *)malloc(sizeof(dec_site_t));
                s->pc = (uint32_t)pc;
                s->rs = (uint8_t)((raw >> 21) & 0x1fu);
                qemu_plugin_register_vcpu_insn_exec_cb(insn, dec_exec_cb,
                                                       QEMU_PLUGIN_CB_R_REGS, s);
            }
        }

        for (uint32_t j = 0; j < g_pc_events_n; ++j) {
            if ((uint32_t)pc == g_pc_events[j].pc &&
                (!g_pc_events[j].has_word || raw == g_pc_events[j].word)) {
                qemu_plugin_register_vcpu_insn_exec_cb(insn, pc_event_exec_cb,
                                                       QEMU_PLUGIN_CB_R_REGS,
                                                       &g_pc_events[j]);
                break;
            }
        }
    }
}

static void atexit_cb(qemu_plugin_id_t id, void *udata)
{
    (void)id; (void)udata;
    if (g_pc_events_n) {
        char b[256];
        int64_t span_us = g_pc_events_count > 1
            ? g_pc_events_last_us - g_pc_events_first_us : 0;
        snprintf(b, sizeof(b),
                 "[MMTRACK-PC-SUM] count=%" PRIu64 " emitted=%" PRIu64
                 " first_us=%" PRId64 " last_us=%" PRId64
                 " span_us=%" PRId64 " count_only=%d\n",
                 g_pc_events_count,
                 g_pc_events_count < g_pc_events_max
                     ? g_pc_events_count : (uint64_t)g_pc_events_max,
                 g_pc_events_first_us, g_pc_events_last_us, span_us,
                 g_pc_events_count_only);
        outln(b);
    }
    /* There is no current vCPU in QEMU's atexit callback.  dump_chain() reads
     * registers, so using it for a no-hit target turns an honest negative
     * result into a QEMU abort.  Emit a self-contained negative summary here;
     * actual hits still dump registers synchronously from block_exec_cb(). */
    if (g_hits == 0 && (g_target || g_target_r24 || g_target_words_n)) {
        char b[256];
        snprintf(b, sizeof(b),
                 "[MMTRACK] no hit: target=0x%08x target_r24=0x%08x "
                 "target_words=%u matched=0x%08x follow=0x%08x\n",
                 g_target, g_target_r24, g_target_words_n,
                 g_target_words_match, g_target_words_follow);
        outln(b);
    }
    if (g_out) { fclose(g_out); g_out = NULL; }
}

static void parse_pc_events(const char *e, int rebase)
{
    const char *p = e;
    while (*p && g_pc_events_n < PC_EVENTS_MAX) {
        char *end = NULL;
        while (*p == ',' || *p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        uint32_t v = (uint32_t)strtoul(p, &end, 0);
        if (end == p) break;
        pc_event_spec_t *s = &g_pc_events[g_pc_events_n++];
        s->pc = rebase && v < 0x80000000u ? v + 0xafc00000u : v;
        p = end;
        if (*p == '@') {
            s->word = (uint32_t)strtoul(p + 1, &end, 0);
            if (end == p + 1) break;
            s->has_word = 1;
            p = end;
        }
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info; (void)argc; (void)argv;
    const char *e;

    if ((e = getenv("MMTRACK_TARGET_RAW")) && *e)
        g_target = (uint32_t)strtoull(e, NULL, 0);
    else if ((e = getenv("MMTRACK_TARGET")) && *e) {
        uint32_t t = (uint32_t)strtoull(e, NULL, 0);
        g_target = (t < 0x80000000u) ? (t + 0xafc00000u) : t;   /* Rule 0 rebase */
    }
    if ((e = getenv("MMTRACK_TARGET_R24")) && *e)
        g_target_r24 = (uint32_t)strtoull(e, NULL, 0);
    if ((e = getenv("MMTRACK_TARGET_WORDS")) && *e) {
        const char *p = e;
        while (*p && g_target_words_n < TARGET_WORDS_MAX) {
            char *end = NULL;
            while (*p == ',' || *p == ':' || *p == ' ' || *p == '\t') ++p;
            if (!*p) break;
            unsigned long value = strtoul(p, &end, 0);
            if (end == p || value > UINT32_MAX ||
                (*end && *end != ',' && *end != ':' &&
                 *end != ' ' && *end != '\t')) {
                qemu_plugin_outs("[MMTRACK] invalid MMTRACK_TARGET_WORDS\n");
                return -1;
            }
            g_target_words[g_target_words_n] = (uint32_t)value;
            ++g_target_words_n;
            p = end;
        }
        while (*p == ',' || *p == ':' || *p == ' ' || *p == '\t') ++p;
        if (*p || !g_target_words_n) {
            qemu_plugin_outs("[MMTRACK] MMTRACK_TARGET_WORDS requires 1..8 exact words\n");
            return -1;
        }
    }
    if ((e = getenv("MMTRACK_TARGET_WORDS_FOLLOW")) && *e) {
        char *end = NULL;
        long delta = strtol(e, &end, 0);
        if (end == e || *end || delta < INT32_MIN || delta > INT32_MAX ||
            (delta & 3)) {
            qemu_plugin_outs("[MMTRACK] invalid aligned MMTRACK_TARGET_WORDS_FOLLOW\n");
            return -1;
        }
        g_target_words_follow_delta = (int32_t)delta;
    }
    if ((e = getenv("MMTRACK_TARGET_WORDS_FOLLOW_R4")) && *e) {
        g_target_words_follow_r4 = (uint32_t)strtoul(e, NULL, 0);
        g_target_words_follow_r4_set = 1;
    }
    if ((e = getenv("MMTRACK_ARENA_LO")) && *e)
        g_arena_lo = (uint32_t)strtoull(e, NULL, 0);
    if ((e = getenv("MMTRACK_ARENA_HI")) && *e)
        g_arena_hi = (uint32_t)strtoull(e, NULL, 0);
    if ((e = getenv("MMTRACK_MAXHITS")) && *e)
        g_maxhits = (int)strtol(e, NULL, 0);
    if ((e = getenv("MMTRACK_AFTER_R24")) && *e)
        g_after_r24 = (uint32_t)strtoul(e, NULL, 0);
    if ((e = getenv("MMTRACK_NOEXIT")) && *e && *e != '0')
        g_noexit = 1;
    if ((e = getenv("MMTRACK_RING")) && *e) {
        g_ring_n = (uint32_t)strtoul(e, NULL, 0);
        if (g_ring_n < 8) g_ring_n = 8;
        if (g_ring_n > 65536) g_ring_n = 65536;
    }
    g_ring_pc  = (uint32_t *)calloc(g_ring_n, sizeof(uint32_t));
    g_ring_r24 = (uint32_t *)calloc(g_ring_n, sizeof(uint32_t));
    if ((e = getenv("MMTRACK_DEC_RING")) && *e) {
        g_dec_ring_n = (uint32_t)strtoul(e, NULL, 0);
        if (g_dec_ring_n > 65536) g_dec_ring_n = 65536;
    }
    if (g_dec_ring_n)
        g_dec_ring = (dec_event_t *)calloc(g_dec_ring_n, sizeof(dec_event_t));
    if ((e = getenv("MMTRACK_PC_EVENTS")) && *e)
        parse_pc_events(e, 1);
    if ((e = getenv("MMTRACK_PC_EVENTS_RAW")) && *e)
        parse_pc_events(e, 0);
    if ((e = getenv("MMTRACK_PC_EVENTS_MAX")) && *e) {
        g_pc_events_max = (uint32_t)strtoul(e, NULL, 0);
        if (g_pc_events_max > 65536) g_pc_events_max = 65536;
    }
    if ((e = getenv("MMTRACK_PC_EVENTS_COUNT_ONLY")) && *e && *e != '0')
        g_pc_events_count_only = 1;

    if ((e = getenv("MMTRACK_OUT")) && *e) {
        g_out = fopen(e, "w");
        if (!g_out) {
            char b[256];
            snprintf(b, sizeof(b), "[MMTRACK] cannot open MMTRACK_OUT='%s'\n", e);
            qemu_plugin_outs(b);
        }
    }

    char b[320];
    snprintf(b, sizeof(b),
             "[MMTRACK] armed: target=0x%08x target_r24=0x%08x target_words=%u "
             "arena=[0x%08x,0x%08x] ring=%u dec_ring=%u pc_events=%u/%u%s "
             "maxhits=%d noexit=%d after_r24=%u\n",
             g_target, g_target_r24, g_target_words_n, g_arena_lo, g_arena_hi,
             g_ring_n, g_dec_ring_n, g_pc_events_n, g_pc_events_max,
             g_pc_events_count_only ? " count-only" : "",
             g_maxhits, g_noexit, g_after_r24);
    outln(b);

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    qemu_plugin_register_atexit_cb(id, atexit_cb, NULL);
    return 0;
}
