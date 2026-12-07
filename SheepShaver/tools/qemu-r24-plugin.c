/*
 *  Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop).
 *  Not stock SheepShaver. Any guest/env knobs are NS_-prefixed; this plugin takes
 *  only the QEMU plugin arg `dispatch=0xADDR` (a plugin arg, not an env var).
 *
 *  qemu-r24-plugin.c — diag-loop-v2 path-differ: capture the QEMU 68k-PC (r24)
 *                       ring for direct comparison against our NS_DR_R24_RING.
 *
 *  WHY: the NewWorld 68k boot bring-up keeps relocating its root because we never
 *  DIFF our 68k execution path against a known-good one. The qemu-rig boots the
 *  SAME 9.0.1 ROM on QEMU mac99, and QEMU runs the PPC ROM natively — so Apple's
 *  built-in 68LC040 emulator (a PPC code blob in the ROM, dispatcher at a PPC PC
 *  ~0x5036xxxx on QEMU) is the reference 68k interpreter. Inside that emulator the
 *  *68k PC* lives in guest GPR r24 — exactly our DR-emulator convention. So the
 *  r24 values it sees (0x5000xxxx-class 68k PCs) are directly comparable to the
 *  ones our NS_DR_R24_RING records. This plugin records QEMU's r24 transition ring
 *  in the SAME format as r24ring_dump_atexit() in ppc-cpu.cpp, so tools/r24-pathdiff.py
 *  can align the two and print the first divergence.
 *
 *  THE UNKNOWN (honest): the PPC PC of the emulator dispatcher block on QEMU is not
 *  yet pinned, and several blocks make up the dispatch path. This plugin handles
 *  COVERAGE three ways:
 *    1. ALL-BLOCKS (default, dispatch unset): attach the r24-read callback to
 *       EVERY translated block, mirroring our side (ppc-cpu.cpp records r24 at
 *       every PPC JIT block-entry). This captures the FULL 68k path — reset,
 *       VBR-setup, the installer's caller, ftentox — regardless of which dispatch
 *       block produced each transition. Garbage r24 from code OUTSIDE the 68k
 *       emulator is rejected by a value window [NS_R24_LO, NS_R24_HI] (default the
 *       mac99 ROM 0xffc00000..0xffffffff; widen for RAM-resident 68k code, or set
 *       NS_R24_NOFILTER=1 to record every changed r24). Blocks matching the
 *       opcode-dispatch idiom are still logged once as "[R24RING-QEMU] candidate
 *       dispatcher PPC PC=...". This is the mode that pins the installer's CALLER
 *       (the 68k PC immediately before 0xffc04912 in the ring).
 *    2. PIN IT:  -plugin .../qemu-r24-plugin.so,dispatch=0x5036xxxx
 *       Attaches the callback only to the block whose start vaddr matches (sets
 *       allblocks off). Use to sample one known dispatcher.
 *    3. IDIOM-ONLY (allblocks=0): the legacy mode — attach only to blocks
 *       matching the opcode-dispatch idiom (block ending in `bctr`, containing
 *       `mtctr` + a halfword-load-with-update lhau/lhzu). Narrower coverage; kept
 *       for comparison. The default all-blocks mode supersedes it.
 *
 *  Build (no QEMU source build — installed plugin header + glib). The macOS
 *  `-Wl,-undefined,dynamic_lookup` is REQUIRED: QEMU resolves the qemu_plugin_*
 *  symbols at dlopen time, so the .so must be linked with undefined symbols
 *  allowed (on Linux that is the default and the flag is harmless/omittable):
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-r24-plugin.c $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-r24-plugin.so
 *  Verified 2026-06-19 (LIVE, end-to-end): loads into Homebrew qemu-system-ppc
 *  11.0.1, attaches, reads r24, and dumps 177,615 transitions via atexit on a
 *  graceful monitor `quit`. The one remaining unknown is the dispatcher PC that
 *  yields REAL 0x5000xxxx 68k PCs — that run stalled at OpenBIOS before the 68k
 *  ROM started, so the auto-detect candidates were firmware-era false positives.
 *  Needs a non-stalled rig boot; see "THE UNKNOWN" above and README-pathdiff.md.
 *  Load (boot via the rig so the mac99 command line + assets are supplied):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" \
 *       SheepShaver/tools/qemu-rig.sh --timeout 120
 *    # to pin: QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so,dispatch=0x5036xxxx -d plugin" ...
 *  The "[R24RING-QEMU]" dump goes to QEMU's plugin output (-d plugin -> stderr/qemu.log).
 *  Capture it to a file and feed it to tools/r24-pathdiff.py alongside our ring.
 *
 *  CAVEATS:
 *   - The rig's OpenBIOS CD boot is FLAKY under QEMU 11.x (~2/3 boots stall at
 *     "Trying cd:,\:tbxi…"). If the dump shows ~0 transitions, that's the rig, not
 *     the plugin — RETRY (loop the rig a few times). See qemu-h1-plugin.c header.
 *   - Behavioral/PC oracle only: the 68k PCs (r24) transfer because the same ROM
 *     runs; QEMU's device-MMIO addresses do NOT (not used here — r24 is a register).
 *   - Register read is via qemu_plugin_read_register (a register, not memory), so it
 *     is immune to QEMU's MMU-context x-read flakiness.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* ---- PPC opcode discriminants for the dispatcher idiom ---- */
#define PPC_BCTR        0x4e800420u   /* bctr (bcctr 20,0) — table jump */
#define PPC_BCTR_MASK   0xffffffffu
#define PPC_MTCTR       0x7c0903a6u   /* mtspr CTR, rS (any rS via the 0x03e00000 field) */
#define PPC_MTCTR_MASK  0xfc1ffffeu   /* match mtspr-to-CTR regardless of source reg */
#define PPC_PRIMARY(raw) (((raw) >> 26) & 0x3f)
#define PPC_OP_LHZU     41u           /* halfword load w/ update */
#define PPC_OP_LHAU     43u           /* halfword algebraic load w/ update */

/* ---- ring buffer: same shape as r24ring in ppc-cpu.cpp ---- */
#define R24RING_SIZE (1u << 21)       /* 2M entries */
static uint32_t s_ring[R24RING_SIZE];
static uint32_t s_ring_cnt[R24RING_SIZE];
static uint32_t s_ring_idx = 0;
static uint32_t s_last = 0;
static uint32_t s_last_slot = 0;
static int      s_have_last = 0;

/* ---- config / discovery ---- */
static uint64_t g_pin_pc = 0;         /* if non-zero, only this block PC is sampled */
static int      g_pinned = 0;
/* `pcs_after=0xPC` scopes the 68k stream to one PPC instruction occurrence.
 * It mirrors the #1148 NewSheep receipt: a QEMU run may observe the same
 * continuation, but the anchor never grants authority to change guest state. */
static uint64_t g_after_pc = 0;
static int      g_after_enabled = 0;
static int      g_after_fired = 0;
/* An occurrence-scoped consumer sample.  It is deliberately an exact r24
 * value, and requires pcs_after, so a boot-global recurring A-trap cannot be
 * mistaken for the #1148 continuation. */
static uint32_t g_watch_r24 = 0;
static int      g_watch_enabled = 0;
static uint64_t g_watch_hits = 0;
/* `watch_tb=0xPPC` upgrades watch_r24 from a block-entry sample to a
 * per-PPC-instruction sample inside one measured DR-emulator TB.  This is
 * deliberately opt-in: a broad per-insn register callback would perturb the
 * oracle, while the one TB observed for the #1148 consumer costs nothing away
 * from that exact occurrence. */
static uint64_t g_watch_tb = 0;
static int      g_watch_exact = 0;
/* #1148 continuation pairing: bounded exact samples of one recurrent shared
 * 68k boundary.  Kept separate from the richer A-line receipt so callers must
 * opt in to the smaller tuple schema rather than silently broadening it. */
static int      g_watch_tuple = 0;
static uint64_t g_watch_tuple_kept = 0;
static uint64_t g_watch_tuple_dropped = 0;
#define WATCH_TUPLE_CAP 16

/* ---- COVERAGE fix: full-path (multi-dispatcher) capture ----
 * The original plugin attached the r24-read callback only to blocks matching
 * the opcode-dispatcher idiom. The 68k emulator has SEVERAL dispatch blocks
 * (the lhau/mtctr/bctr idiom recurs at multiple PCs, plus reset/VBR-setup and
 * exception sub-dispatch paths route through OTHER blocks), so a single-idiom
 * attach records only a SUBSET of 68k PCs — the installer's CALLER, which runs
 * in one of those other blocks, is missed. Result: QEMU's ring starts
 * mid-stream and the caller is never captured.
 *
 * Fix: in "all-blocks" mode (the DEFAULT when no dispatch= pin is given) the
 * exec callback is attached to EVERY translated block, mirroring our side
 * (ppc-cpu.cpp records r24 at every PPC JIT block-entry, deduped on change).
 * To reject the r24 garbage seen when execution is NOT inside the 68k emulator
 * (r24 is just a GPR there), we gate recording to a 68k-PC value window
 * [g_lo, g_hi]. The reset entry, the vector installer, and ftentox all live in
 * the mac99 ROM (0xffc0xxxx), so the default window is the ROM region; widen it
 * via NS_R24_LO / NS_R24_HI to also capture RAM-resident 68k code.
 *
 * Plugin args: allblocks=0|1 (force; default 1 unless dispatch= is pinned).
 * Env knobs:   NS_R24_LO=0xADDR, NS_R24_HI=0xADDR (68k-PC capture window;
 *              defaults 0xffc00000..0xffffffff = mac99 ROM). NS_R24_NOFILTER=1
 *              disables the window entirely (record every changed r24).
 */
static int      g_allblocks = -1;     /* -1 = auto (on unless pinned); 0/1 forced */
static uint32_t g_lo = 0xffc00000u;   /* 68k-PC capture window low  (inclusive) */
static uint32_t g_hi = 0xffffffffu;   /* 68k-PC capture window high (inclusive) */
static int      g_nofilter = 0;       /* 1 = record every changed r24, no window */
/* Optional SECOND window (NS_R24_LO2/HI2). The genuine-68k PCs on mac99 live in
 * TWO disjoint bands — ROM 0xffc0xxxx and RAM System 0x00exxxxx — with OF scratch
 * 0x04800000 in between. A single window cannot include both bands without also
 * admitting the scratch; the second window lets one capture span both cleanly. */
static uint32_t g_lo2 = 0;
static uint32_t g_hi2 = 0;
static int      g_have_win2 = 0;

static int in_window(uint32_t r24)
{
    if (g_nofilter)
        return 1;
    if (r24 >= g_lo && r24 <= g_hi)
        return 1;
    if (g_have_win2 && r24 >= g_lo2 && r24 <= g_hi2)
        return 1;
    return 0;
}

/* ---- BUG-2 fix: early-boot capture ----
 * The default ring keeps the last R24RING_SIZE transitions and dumps only at
 * quit; the brief early-init events (machine-detect, the first ftentox) are
 * long buried by the Finder idle loop by the time a timed quit fires. Two
 * NS_-prefixed knobs (read from the host environment in qemu_plugin_install)
 * let the ring END at the event we care about, or never overwrite the prefix:
 *   NS_R24_STOP_PC=0xADDR  — when QEMU's r24 FIRST reaches this 68k PC, dump the
 *                            ring immediately (it then ends AT the target, so the
 *                            whole early path leading to it is preserved) and,
 *                            unless NS_R24_STOP_PC_NOEXIT is set, stop QEMU.
 *   NS_R24_KEEP_FIRST=N    — segment the ring: the first N records are frozen and
 *                            never overwritten; only the tail [N, SIZE) wraps. So
 *                            the very early boot prefix survives an arbitrarily
 *                            long run even without a stop PC.
 */
/* NS_R24_START_PC — the DIVERGENCE-LADDER companion to STOP_PC (added 2026-07-14).
 *
 * WHY: a ladder rung is "where does our path first leave the working boot's path,
 * FORWARD FROM the rung above?" To answer that you need the oracle's trajectory
 * STARTING at a known common anchor. Without this, the ring gives you only the
 * FIRST N transitions (KEEP_FIRST) or the LAST N (plain wrap) — and on this ROM the
 * ring FILLS before the anchor is reached (measured: the machine-detect merge gate
 * 0xffc0ac14 is absent from the oracle's first 2M in-band records), so neither
 * window contains the region you actually want. That gap blocked ladder rung R4.
 *
 * WHAT: suppress ALL recording until r24 first equals START_PC; from that instant
 * record normally. Combine with KEEP_FIRST=1 to get "the first N transitions after
 * the anchor" — which is exactly a forward path-diff against our NS_DR_R24_STREAM.
 * The PC is the QEMU-native r24 form (0xffcxxxxx), NOT the rebased 0x5000xxxx.
 *
 * Emits a one-line ARMED marker when it fires, and an atexit warning if it NEVER
 * fires — so an empty ring can never be silently misread as "the code never ran"
 * (the false-zero rule: a zero is not a measurement until you have proven the
 * instrument could have SEEN the thing).
 */
static uint32_t g_start_pc = 0;       /* r24 value to ARM recording at; 0 = record from boot */
static int      g_armed    = 1;       /* 1 = recording; set to 0 when START_PC is configured */
static uint32_t g_stop_pc = 0;        /* r24 value to stop/dump at; 0 = disabled */
static int      g_stop_noexit = 0;    /* dump at stop PC but keep running */
static uint32_t g_keep_first = 0;     /* frozen-prefix length; 0 = plain wrap */
static int      g_dumped = 0;         /* guard: dump the ring exactly once */

/* ---- RECORD-ONCE / QUERY-MANY: full-boot 68k trajectory STREAM ----
 * The ring above keeps only the last 2^21 transitions, so answering a new
 * oracle question (e.g. "does r24 ever reach PC X, and before or after Y?")
 * means re-booting the oracle with a fresh NS_R24_STOP_PC — the dominant cost
 * of #101 S2b work. NS_R24_STREAM=/path streams the WHOLE genuine-68k boot
 * trajectory to a file (NOT a ring — it never wraps), so one boot answers all
 * later questions OFFLINE via tools/ss-oracle-traj.py.
 *
 * Record = one line per distinct (consecutive-deduped) 68k PC transition:
 *     <index> <ppc_block_pc> <r24_68k_pc> <repeat_count>
 * index is a monotonic transition ordinal (the OFFLINE ordering key). Only r24
 * values inside the genuine-68k value window [g_lo,g_hi] are streamed (same gate
 * as the ring), so OF/firmware scratch r24 is excluded. Consecutive identical
 * r24 are collapsed into repeat_count (a busy-loop does not bloat the file).
 * grep/awk-friendly: `awk '$3==PC'`, `sort -n` etc. */
static FILE    *g_stream = NULL;      /* NS_R24_STREAM output file; NULL = off */
static int      g_want_a7 = 0;        /* #269: NS_R24_A7=1 -> add A7(=r1) column */
/* NS_R24_STREAM_MAX=N — close the stream after N distinct records.
 *
 * WHY (the R4 forward-diff): NS_R24_START_PC + NS_R24_STREAM is the ONLY
 * adjacency-faithful forward capture we have — the RING is not, because
 * ring_record() SUPPRESSES any r24 matching one of the last 4 records
 * ("short-loop ping-pong"). That suppressor silently DROPS transitions, so a
 * successor read off the ring is an ARTIFACT whenever the PC sits in a loop —
 * which is exactly the shape of a gate you want to diff. The stream has no
 * such filter (it only collapses CONSECUTIVE repeats into repeat_count).
 *
 * But an UNWINDOWED stream armed mid-boot runs to Finder and writes tens of
 * millions of lines. A forward diff only ever consumes the first few thousand
 * records after the anchor, so cap it: the boot continues normally (and still
 * reaches Finder, keeping the oracle honest) while the file stays small.
 * The cap is a CLEAN close, and the "# stream-end" trailer records it. */
static uint32_t g_stream_max = 0;     /* 0 = unlimited */
static int      g_stream_capped = 0;  /* 1 = closed by the cap (not an error) */
/* Genuine-68k DISPATCHER GATE (NS_R24_BLOCK_LO/HI). The 68k-emulator dispatcher
 * runs at a PPC block PC in [0x68060000,0x68070000] on mac99; OpenBIOS firmware
 * (block PCs 0xfffxxxxx) has GPR r24 garbage that also falls in the ROM value
 * window, so a value-window-only gate floods the stream (measured: 2.3 GB). When
 * this block-PC window is set, recording is restricted to blocks inside it — the
 * "mostly signal" genuine-68k gate. Auto-defaulted to 0x68060000..0x68070000
 * when NS_R24_STREAM is active and the env vars are not supplied. */
static uint32_t g_block_lo = 0;
static uint32_t g_block_hi = 0;
static int      g_block_gate = 0;     /* 1 = block-PC gate active */
static uint32_t g_stream_next = 0;    /* index to assign to the next NEW record */
static uint32_t g_stream_idx = 0;     /* index of the currently-held record */
static uint64_t g_stream_pc = 0;      /* ppc block pc of the held record */
static uint32_t g_stream_r24 = 0;     /* r24 of the held record */
static uint32_t g_stream_a7  = 0;     /* #269: 68k A7 (=r1) of the held record */
static uint32_t g_stream_rep = 0;     /* consecutive-repeat count of held record */
static int      g_stream_have = 0;    /* a record is currently held (unflushed) */

static void stream_flush_held(void)
{
    if (!(g_stream && g_stream_have))
        return;
    if (g_want_a7)
        /* #269: 5-col with the A7 column: index block_pc r24 a7 rep */
        fprintf(g_stream, "%u %08" PRIx64 " %08x %08x %u\n",
                g_stream_idx, g_stream_pc, g_stream_r24, g_stream_a7, g_stream_rep);
    else
        fprintf(g_stream, "%u %08" PRIx64 " %08x %u\n",
                g_stream_idx, g_stream_pc, g_stream_r24, g_stream_rep);
}

static void stream_close(void);        /* fwd decl (NS_R24_STREAM_MAX closes early) */

/* stream one transition; dedup consecutive identical r24 into repeat_count */
static void stream_record(uint64_t block_pc, uint32_t r24, uint32_t a7)
{
    if (!g_stream)
        return;
    if (g_stream_have && r24 == g_stream_r24) {
        g_stream_rep++;
        return;
    }
    stream_flush_held();               /* close the previous distinct record */
    g_stream_idx  = g_stream_next++;
    g_stream_pc   = block_pc;
    g_stream_r24  = r24;
    g_stream_a7   = a7;
    g_stream_rep  = 1;
    g_stream_have = 1;

    /* NS_R24_STREAM_MAX: enough forward records captured — close cleanly and
     * let the boot run on (the oracle must still reach Finder to be an oracle). */
    if (g_stream_max && g_stream_next >= g_stream_max) {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_STREAM_MAX=%u reached - stream closed "
                 "(boot continues)\n", g_stream_max);
        qemu_plugin_outs(buf);
        g_stream_capped = 1;
        stream_close();
    }
}

static void stream_close(void)
{
    if (!g_stream)
        return;
    stream_flush_held();
    /* The trailer is the TRUNCATION DISCRIMINATOR: a stream that ends without
     * this line was killed (SIGKILL / no graceful quit) and MUST NOT be diffed.
     * capped=1 means it ended on NS_R24_STREAM_MAX, which is a CLEAN end. */
    fprintf(g_stream, "# stream-end distinct_records=%u capped=%d\n",
            g_stream_next, g_stream_capped);
    fflush(g_stream);
    fclose(g_stream);
    g_stream = NULL;
}

static void dump_ring(const char *reason);   /* fwd decl */
/* candidate dispatcher PCs already logged (small set; linear is fine) */
#define MAX_CAND 64
static uint64_t g_cand[MAX_CAND];
static int      g_n_cand = 0;

/* ---- r24 register handle, resolved lazily in vCPU context ---- */
static struct qemu_plugin_register *g_r24 = NULL;
static int      g_r24_resolved = 0;
static GByteArray *g_regbuf = NULL;

/* ---- #269 SP-tooling: A7 (68k stack pointer) capture ----
 * The SAME 9.0.1 ROM 68LC040 emulator runs on QEMU, so the 68k A7 lives in the
 * SAME PPC register as on HEAVY: PPC r1 (DISASM-CONFIRMED #269 — reset cont.
 * 0x6806e9b4 `lwz r1,0(r24)` loads the reset SSP into r1; the codebase's
 * "A7=gpr[23]" comments are a myth, r23 is cleared to 0). When NS_R24_A7=1 the
 * stream gains an A7 column so tools/ss-sp-divergence.py can diff the stack
 * trajectory. A7 read is via the same qemu_plugin_read_register path as r24. */
static struct qemu_plugin_register *g_r1 = NULL;   /* 68k A7 (g_want_a7 above) */
static struct qemu_plugin_register *g_r8 = NULL;   /* 68k D0 (DR convention) */
static struct qemu_plugin_register *g_r10 = NULL;  /* 68k D2 (DR convention) */
static struct qemu_plugin_register *g_r16 = NULL;  /* candidate 68k A0; receipt only */
static struct qemu_plugin_register *g_r17 = NULL;  /* candidate 68k A1; receipt only */
static struct qemu_plugin_register *g_r18 = NULL;  /* candidate 68k A2; log, don't assume */
static GByteArray *g_watch_membuf = NULL;

static void resolve_r24(void)
{
    if (g_r24_resolved)
        return;
    g_r24_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs)
        return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        /* PPC GPR 24 is exposed as "r24" by the gdbstub register feature. */
        if (d->name && strcmp(d->name, "r24") == 0)
            g_r24 = d->handle;
        /* PPC GPR 1 = 68k A7 (see #269 note above). */
        if (d->name && strcmp(d->name, "r1") == 0)
            g_r1 = d->handle;
        if (d->name && strcmp(d->name, "r8") == 0)
            g_r8 = d->handle;
        if (d->name && strcmp(d->name, "r10") == 0)
            g_r10 = d->handle;
        if (d->name && strcmp(d->name, "r16") == 0)
            g_r16 = d->handle;
        if (d->name && strcmp(d->name, "r17") == 0)
            g_r17 = d->handle;
        if (d->name && strcmp(d->name, "r18") == 0)
            g_r18 = d->handle;
    }
    g_array_free(regs, TRUE);
}

/* read an arbitrary resolved register as 32-bit big-endian; 0 on failure */
static int read_reg32(struct qemu_plugin_register *h, uint32_t *out)
{
    if (!h)
        return 0;
    if (!g_regbuf)
        g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf))
        return 0;
    guint n = g_regbuf->len;
    if (n < 4)
        return 0;
    const guint8 *p = g_regbuf->data + (n - 4);
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return 1;
}

/* read r24 as a 32-bit big-endian (target byte order) value; 0 on failure */
static int read_r24(uint32_t *out)
{
    if (!g_r24)
        return 0;
    if (!g_regbuf)
        g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(g_r24, g_regbuf))
        return 0;
    guint n = g_regbuf->len;
    if (n < 4)
        return 0;
    /* buf is in target (big-endian PPC) byte order; take the low 4 bytes */
    const guint8 *p = g_regbuf->data + (n - 4);
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return 1;
}

/* ---- dedup ring record: mirrors r24ring_record() in ppc-cpu.cpp ----
 *
 * !! THE RING IS NOT ADJACENCY-FAITHFUL. NEVER read "what came next" off it. !!
 * The ping-pong suppressor below DROPS any r24 that matches one of the last 4
 * records, so in a loop (exactly the shape of a gate you want to diff) the true
 * successor is silently absent and the NEXT-recorded PC looks like the
 * successor. This produced a wrong R4 result on 2026-07-14. The suppressor is
 * right for its purpose (keeping a 2M ring readable across a whole boot) and
 * wrong for adjacency. Use NS_R24_STREAM (+ NS_R24_START_PC / _STREAM_MAX) for
 * any forward diff — stream_record() collapses only CONSECUTIVE repeats. */
static void ring_record(uint32_t r24)
{
    if (s_have_last && r24 == s_last) {
        if (s_ring_idx)
            s_ring_cnt[s_last_slot]++;
        return;
    }
    /* suppress short-loop ping-pong: skip if r24 matches any of the last 4 */
    for (uint32_t k = 1; k <= 4 && k <= s_ring_idx; k++) {
        uint32_t slot = (s_ring_idx - k) % R24RING_SIZE;
        if (s_ring[slot] == r24) {
            s_last = r24;
            s_last_slot = slot;
            s_have_last = 1;
            s_ring_cnt[slot]++;
            return;
        }
    }
    /* slot selection: plain circular by default; with NS_R24_KEEP_FIRST=N the
     * first N slots are frozen and only the tail [N, SIZE) wraps, so the early
     * boot prefix is never overwritten. */
    uint32_t slot;
    if (g_keep_first && s_ring_idx >= R24RING_SIZE) {
        uint32_t tail = R24RING_SIZE - g_keep_first;     /* g_keep_first < SIZE (clamped) */
        slot = g_keep_first + ((s_ring_idx - R24RING_SIZE) % tail);
    } else {
        slot = s_ring_idx % R24RING_SIZE;
    }
    s_ring[slot] = r24;
    s_ring_cnt[slot] = 1;
    s_last = r24;
    s_last_slot = slot;
    s_have_last = 1;
    s_ring_idx++;
}

static int already_candidate(uint64_t pc)
{
    for (int i = 0; i < g_n_cand; i++)
        if (g_cand[i] == pc)
            return 1;
    return 0;
}

/* Exact-instruction counterpart to the historical block-entry watch above.
 * The r24 equality check is evaluated immediately before this PPC instruction
 * executes, so D2/A2/A7 are not a stale value inherited from the TB leader.
 * This remains observational: it only reads QEMU register state. */
static void exact_watch_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    if (!g_after_fired)
        return;
    resolve_r24();
    uint32_t r24 = 0;
    if (!read_r24(&r24) || r24 != g_watch_r24)
        return;

    if (g_watch_tuple) {
        uint32_t a7 = 0, return_long = 0;
        int have_a7 = read_reg32(g_r1, &a7);
        uint64_t hit = ++g_watch_hits;
        if (hit > WATCH_TUPLE_CAP) {
            ++g_watch_tuple_dropped;
            return;
        }
        ++g_watch_tuple_kept;
        int have_return_long = 0;
        if (have_a7) {
            if (!g_watch_membuf)
                g_watch_membuf = g_byte_array_new();
            g_byte_array_set_size(g_watch_membuf, 0);
            if (qemu_plugin_read_memory_vaddr(a7, g_watch_membuf, 4) &&
                g_watch_membuf->len == 4) {
                return_long = ((uint32_t)g_watch_membuf->data[0] << 24) |
                              ((uint32_t)g_watch_membuf->data[1] << 16) |
                              ((uint32_t)g_watch_membuf->data[2] << 8) |
                              (uint32_t)g_watch_membuf->data[3];
                have_return_long = 1;
            }
        }
        char tuple[400];
        snprintf(tuple, sizeof(tuple),
                 "[R24RING-QEMU-CONTINUATION-TUPLE] hit=%" PRIu64
                 " kept=%" PRIu64 " r24=0x%08x tb=0x%08" PRIx64
                 " insn=0x%08" PRIx64 " a7=%s0x%08x return-long-at-a7=%s0x%08x"
                 " (pcs_after scoped; exact instruction; read-only boundary sample)\n",
                 hit, g_watch_tuple_kept, r24, g_watch_tb,
                 (uint64_t)(uintptr_t)udata, have_a7 ? "" : "UNAVAILABLE ", a7,
                 have_return_long ? "" : "UNAVAILABLE ", return_long);
        qemu_plugin_outs(tuple);
        return;
    }

    uint32_t d0 = 0, d2 = 0, r16 = 0, r17 = 0, r18 = 0, a7 = 0,
             producer_word = 0;
    int have_d0 = read_reg32(g_r8, &d0);
    int have_d2 = read_reg32(g_r10, &d2);
    int have_r16 = read_reg32(g_r16, &r16);
    int have_r17 = read_reg32(g_r17, &r17);
    int have_r18 = read_reg32(g_r18, &r18);
    int have_a7 = read_reg32(g_r1, &a7);
    /* The active 68k decoder has already performed its lhz[u] source load at
     * this seam, so r18 is the candidate post-increment A2.  Read precisely
     * the two bytes immediately before it from QEMU's guest view instead of
     * treating the register convention as proof.  This is read-only and is
     * confined to the keyed post-RFI TB; a failed read remains explicit. */
    int have_producer_word = 0;
    uint8_t producer_window[24];
    uint8_t stack_window[24];
    size_t producer_window_len = 0, stack_window_len = 0;
    uint64_t hit = ++g_watch_hits;
    /* A receipt is only needed for the occurrence that names this continuation.
     * Reading every recurrence would make an observation tool a material part of
     * the oracle workload and could hide the very scheduling difference it is
     * meant to measure.  The initial read is keyed by pcs_after + r24 + TB. */
    if (hit == 1 && have_r18 && r18 >= 18) {
        if (!g_watch_membuf)
            g_watch_membuf = g_byte_array_new();
        g_byte_array_set_size(g_watch_membuf, 0);
        if (qemu_plugin_read_memory_vaddr((uint64_t)r18 - 2,
                                          g_watch_membuf, 2) &&
            g_watch_membuf->len >= 2) {
            producer_word = ((uint32_t)g_watch_membuf->data[0] << 8) |
                            (uint32_t)g_watch_membuf->data[1];
            have_producer_word = 1;
        }
        g_byte_array_set_size(g_watch_membuf, 0);
        if (qemu_plugin_read_memory_vaddr((uint64_t)r18 - sizeof(producer_window),
                                          g_watch_membuf,
                                          sizeof(producer_window))) {
            producer_window_len = g_watch_membuf->len;
            if (producer_window_len > sizeof(producer_window))
                producer_window_len = sizeof(producer_window);
            memcpy(producer_window, g_watch_membuf->data, producer_window_len);
        }
    }
    if (hit == 1 && have_a7) {
        if (!g_watch_membuf)
            g_watch_membuf = g_byte_array_new();
        g_byte_array_set_size(g_watch_membuf, 0);
        if (qemu_plugin_read_memory_vaddr(a7, g_watch_membuf,
                                          sizeof(stack_window))) {
            stack_window_len = g_watch_membuf->len;
            if (stack_window_len > sizeof(stack_window))
                stack_window_len = sizeof(stack_window);
            memcpy(stack_window, g_watch_membuf->data, stack_window_len);
        }
    }
    if (hit == 1 || (hit & (hit - 1)) == 0) {
        char buf[640];
        int off = snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU-WATCH-EXACT] r24=0x%08x d0=%s0x%08x d2=%s0x%08x "
                 "r16=%s0x%08x r17=%s0x%08x r18=%s0x%08x "
                 "word_at_r18_minus_2=%s0x%04x d2_word_match=%s "
                 "a7=%s0x%08x hits=%" PRIu64
                 " tb=0x%08" PRIx64 " insn=0x%08" PRIx64,
                 r24, have_d0 ? "" : "UNAVAILABLE ", d0,
                 have_d2 ? "" : "UNAVAILABLE ", d2,
                 have_r16 ? "" : "UNAVAILABLE ", r16,
                 have_r17 ? "" : "UNAVAILABLE ", r17,
                 have_r18 ? "" : "UNAVAILABLE ", r18,
                 have_producer_word ? "" : "UNAVAILABLE ", producer_word,
                 (have_d2 && have_producer_word)
                    ? (((d2 & 0xffffu) == producer_word) ? "YES" : "NO")
                    : "UNAVAILABLE",
                 have_a7 ? "" : "UNAVAILABLE ", a7, hit,
                 g_watch_tb, (uint64_t)(uintptr_t)udata);
        if (hit == 1 && producer_window_len) {
            off += snprintf(buf + off, sizeof(buf) - (size_t)off,
                            " producer_window_at_r18_minus_%zu=",
                            sizeof(producer_window));
            for (size_t i = 0; i < producer_window_len && off < (int)sizeof(buf) - 3; i++)
                off += snprintf(buf + off, sizeof(buf) - (size_t)off,
                                "%02x", producer_window[i]);
        }
        if (hit == 1 && stack_window_len) {
            off += snprintf(buf + off, sizeof(buf) - (size_t)off,
                            " stack_at_a7=");
            for (size_t i = 0; i < stack_window_len && off < (int)sizeof(buf) - 3; i++)
                off += snprintf(buf + off, sizeof(buf) - (size_t)off,
                                "%02x", stack_window[i]);
        }
        snprintf(buf + off, sizeof(buf) - (size_t)off, "\n");
        qemu_plugin_outs(buf);
    }
}

/* ---- per-block execution callback (only attached to dispatcher blocks) ---- */
static void block_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    /* udata = block_pc | idiom-flag (low bit; block PCs are 4-aligned). The
     * idiom flag marks blocks that matched the opcode-dispatcher idiom — only
     * those get the diagnostic "candidate dispatcher" log line, even though in
     * all-blocks mode the callback is attached to every block. */
    uint64_t raw_udata = (uint64_t)(uintptr_t)udata;
    int      is_idiom  = (int)(raw_udata & 1u);
    uint64_t block_pc  = raw_udata & ~(uint64_t)3u;

    if (g_after_enabled && !g_after_fired)
        return;

    /* Genuine-68k dispatcher gate: when active, only blocks whose PPC PC is in
     * [g_block_lo,g_block_hi] emit records (rejects OpenBIOS-firmware r24 noise). */
    if (g_block_gate &&
        (block_pc < g_block_lo || block_pc > g_block_hi))
        return;

    resolve_r24();
    uint32_t r24 = 0;
    if (!read_r24(&r24))
        return;

    /* COVERAGE gate: outside the 68k emulator, r24 is just a GPR holding
     * garbage. Only record values that look like a 68k PC (in the window). */
    if (!in_window(r24))
        return;

    if (g_watch_enabled && !g_watch_exact && r24 == g_watch_r24) {
        uint32_t d0 = 0, d2 = 0, a7 = 0;
        g_watch_hits++;
        if (g_watch_hits == 1 || (g_watch_hits & (g_watch_hits - 1)) == 0) {
            char buf[288];
            int have_d0 = read_reg32(g_r8, &d0);
            int have_d2 = read_reg32(g_r10, &d2);
            int have_a7 = read_reg32(g_r1, &a7);
            snprintf(buf, sizeof(buf),
                     "[R24RING-QEMU-WATCH] r24=0x%08x d0=%s0x%08x d2=%s0x%08x a7=%s0x%08x "
                     "hits=%" PRIu64 " block=0x%08" PRIx64 "\n",
                     r24, have_d0 ? "" : "UNAVAILABLE ", d0,
                     have_d2 ? "" : "UNAVAILABLE ", d2,
                     have_a7 ? "" : "UNAVAILABLE ", a7,
                     g_watch_hits, block_pc);
            qemu_plugin_outs(buf);
        }
    }

    if (is_idiom && !g_pinned && !already_candidate(block_pc) &&
        g_n_cand < MAX_CAND) {
        g_cand[g_n_cand++] = block_pc;
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] candidate dispatcher PPC PC=0x%08" PRIx64
                 " (r24=0x%08x)\n", block_pc, r24);
        qemu_plugin_outs(buf);
    }
    /* NS_R24_START_PC: stay silent until the anchor is first seen, then record from
     * that instant. Checked BEFORE ring_record so the anchor itself is the first
     * record in the ring (it is the common point of the diff — it must be present). */
    if (!g_armed) {
        if (r24 != g_start_pc)
            return;
        g_armed = 1;
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_START_PC r24=0x%08x reached — ARMED "
                 "(recording starts here)\n", r24);
        qemu_plugin_outs(buf);
    }

    uint32_t a7 = 0;
    if (g_want_a7)
        read_reg32(g_r1, &a7);         /* #269: 68k A7 = PPC r1 (disasm-confirmed) */
    ring_record(r24);
    stream_record(block_pc, r24, a7);  /* RECORD-ONCE full-boot trajectory */

    /* BUG-2 fix: stop/dump when r24 first reaches the target 68k PC, so the
     * ring ends AT the early event and its lead-up is preserved. */
    if (g_stop_pc && r24 == g_stop_pc && !g_dumped) {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_STOP_PC r24=0x%08x reached — dumping ring\n",
                 r24);
        qemu_plugin_outs(buf);
        dump_ring("stop_pc");
        if (!g_stop_noexit)
            exit(0);   /* fires atexit_cb, but dump_ring is idempotent */
    }
}

static void after_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    (void)udata;
    if (g_after_fired)
        return;
    g_after_fired = 1;
    char buf[160];
    snprintf(buf, sizeof(buf),
             "[R24RING-QEMU-SCOPE] state=LIVE anchor_qemu=0x%08" PRIx64 "\n",
             g_after_pc);
    qemu_plugin_outs(buf);
}

/* ---- translate callback: detect dispatcher blocks, attach exec cb ---- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    if (n == 0)
        return;
    struct qemu_plugin_insn *first = qemu_plugin_tb_get_insn(tb, 0);
    uint64_t block_pc = qemu_plugin_insn_vaddr(first);

    /* Per-instruction anchor, rather than a TB leader: f18c28 can be internal
     * to a translated block.  The block capture remains silent before it. */
    if (g_after_enabled) {
        for (size_t i = 0; i < n; i++) {
            struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
            if (qemu_plugin_insn_vaddr(insn) == g_after_pc) {
                qemu_plugin_register_vcpu_insn_exec_cb(
                    insn, after_exec_cb, QEMU_PLUGIN_CB_NO_REGS, NULL);
                break;
            }
        }
    }

    /* A supplied TB is an evidence boundary from a prior cheap all-block
     * observation. Register callbacks only in that TB; checking r24 inside
     * the callback makes this faithful to instruction state rather than a
     * TB-leader coincidence. */
    if (g_watch_exact && block_pc == g_watch_tb) {
        for (size_t i = 0; i < n; i++) {
            struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, exact_watch_exec_cb, QEMU_PLUGIN_CB_R_REGS,
                (void *)(uintptr_t)qemu_plugin_insn_vaddr(insn));
        }
    }

    /* Always classify the block by the opcode-dispatcher idiom — used for the
     * diagnostic "candidate dispatcher" log even in all-blocks mode. */
    int is_idiom = 0;
    {
        int has_bctr_tail = 0, has_mtctr = 0, has_hwupd = 0;
        for (size_t i = 0; i < n; i++) {
            struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
            uint32_t raw = 0;
            qemu_plugin_insn_data(insn, &raw, sizeof(raw));
            raw = __builtin_bswap32(raw);   /* target is big-endian PPC */
            if ((raw & PPC_BCTR_MASK) == PPC_BCTR && i == n - 1)
                has_bctr_tail = 1;
            if ((raw & PPC_MTCTR_MASK) == (PPC_MTCTR & PPC_MTCTR_MASK))
                has_mtctr = 1;
            uint32_t op = PPC_PRIMARY(raw);
            if (op == PPC_OP_LHZU || op == PPC_OP_LHAU)
                has_hwupd = 1;
        }
        is_idiom = has_bctr_tail && has_mtctr && has_hwupd;
    }

    int attach = 0;
    if (g_pin_pc) {
        attach = (block_pc == g_pin_pc);
        if (attach)
            g_pinned = 1;
    } else if (g_allblocks) {
        /* COVERAGE fix: attach to EVERY block so the full 68k path is captured
         * regardless of which dispatch block produced each r24 transition. The
         * value-window gate in block_exec_cb filters non-68k-PC garbage. */
        attach = 1;
    } else {
        /* legacy idiom-only mode (allblocks=0) */
        attach = is_idiom;
    }

    if (attach) {
        uint64_t udata = (block_pc & ~(uint64_t)3u) | (is_idiom ? 1u : 0u);
        qemu_plugin_register_vcpu_tb_exec_cb(
            tb, block_exec_cb, QEMU_PLUGIN_CB_R_REGS,
            (void *)(uintptr_t)udata);
    }
}

/* emit one " %08x[*N]" token into the line buffer, flushing every 8 entries */
static void emit_entry(char *line, char **w, uint32_t *col, uint32_t slot)
{
    *w += sprintf(*w, " %08x", s_ring[slot]);
    if (s_ring_cnt[slot] > 1)
        *w += sprintf(*w, "*%u", s_ring_cnt[slot]);
    if ((++(*col) & 7) == 0) {
        *(*w)++ = '\n'; **w = 0;
        qemu_plugin_outs(line);
        *w = line;
    }
}

/* ---- dump the ring in r24ring_dump_atexit() format (idempotent) ---- */
static void dump_ring(const char *reason)
{
    if (g_dumped)
        return;
    g_dumped = 1;

    char hdr[256];
    snprintf(hdr, sizeof(hdr),
             "[R24RING-QEMU] %u transitions recorded (oldest first; "
             "PC*N = N-1 dedup-suppressed repeats); mode=%s keep_first=%u reason=%s\n",
             s_ring_idx,
             g_pin_pc ? "pinned" : (g_allblocks ? "all-blocks" : "idiom-only"),
             g_keep_first, reason);
    qemu_plugin_outs(hdr);

    /* ANTI-FALSE-ZERO: if START_PC was configured and NEVER fired, the ring is empty
     * for a reason that has nothing to do with the code under study. Say so loudly,
     * so "0 transitions" can never be misread as "the oracle never ran that code".
     * (A zero is not a measurement until the instrument is proven able to SEE it.) */
    if (g_start_pc && !g_armed) {
        char w[224];
        snprintf(w, sizeof(w),
                 "[R24RING-QEMU] WARNING: NS_R24_START_PC=0x%08x NEVER FIRED — recording never armed, "
                 "so this ring is EMPTY BY CONSTRUCTION. This is NOT evidence about the target code. "
                 "Check the anchor PC (QEMU-native 0xffcxxxxx form?) and that the oracle reaches it.\n",
                 g_start_pc);
        qemu_plugin_outs(w);
    }

    if (g_r24 == NULL)
        qemu_plugin_outs("[R24RING-QEMU] WARNING: r24 register handle was never "
                         "resolved (no dispatcher block executed, or 'r24' not in "
                         "the gdbstub feature) — ring is empty/partial.\n");

    char line[256];
    char *w = line;
    uint32_t col = 0;

    if (s_ring_idx <= R24RING_SIZE) {
        /* not wrapped: chronological is just [0, s_ring_idx) */
        for (uint32_t i = 0; i < s_ring_idx; i++)
            emit_entry(line, &w, &col, i);
    } else if (g_keep_first) {
        /* segmented: frozen prefix [0, keep_first), then the tail ring in
         * chronological order starting at its oldest slot. */
        for (uint32_t i = 0; i < g_keep_first; i++)
            emit_entry(line, &w, &col, i);
        uint32_t tail = R24RING_SIZE - g_keep_first;
        uint32_t start = (s_ring_idx - R24RING_SIZE) % tail;  /* oldest tail slot offset */
        for (uint32_t k = 0; k < tail; k++)
            emit_entry(line, &w, &col, g_keep_first + ((start + k) % tail));
    } else {
        /* plain wrap: oldest entry is at s_ring_idx % SIZE */
        uint32_t start = s_ring_idx % R24RING_SIZE;
        for (uint32_t k = 0; k < R24RING_SIZE; k++)
            emit_entry(line, &w, &col, (start + k) % R24RING_SIZE);
    }

    if (w != line) {
        *w++ = '\n'; *w = 0;
        qemu_plugin_outs(line);
    }
    qemu_plugin_outs("[R24RING-QEMU] ==== end ====\n");

    stream_close();   /* flush + close the RECORD-ONCE trajectory stream */
}

static void atexit_cb(qemu_plugin_id_t id, void *udata)
{
    (void)id; (void)udata;
    if (g_watch_tuple) {
        char tuple[320];
        snprintf(tuple, sizeof(tuple),
                 "[R24RING-QEMU-CONTINUATION-TUPLE] summary target=0x%08x "
                 "hits=%" PRIu64 " kept=%" PRIu64 " dropped=%" PRIu64
                 " cap=%u scope=%s (read-only; boundary samples, not retirements)\n",
                 g_watch_r24, g_watch_hits, g_watch_tuple_kept,
                 g_watch_tuple_dropped, WATCH_TUPLE_CAP,
                 g_after_fired ? "LIVE" : "NOT-LIVE");
        qemu_plugin_outs(tuple);
    }
    if (g_after_enabled && !g_after_fired) {
        char buf[192];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU-SCOPE] WARNING: anchor_qemu=0x%08" PRIx64
                 " NEVER FIRED - stream is empty by construction\n", g_after_pc);
        qemu_plugin_outs(buf);
    }
    dump_ring("atexit");
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "dispatch=", 9) == 0)
            g_pin_pc = (uint64_t)strtoull(argv[i] + 9, NULL, 0);
        else if (strncmp(argv[i], "allblocks=", 10) == 0)
            g_allblocks = (int)strtol(argv[i] + 10, NULL, 0) ? 1 : 0;
        else if (strncmp(argv[i], "pcs_after=", 10) == 0) {
            g_after_pc = (uint64_t)strtoull(argv[i] + 10, NULL, 0);
            g_after_enabled = 1;
        } else if (strncmp(argv[i], "watch_r24=", 10) == 0) {
            g_watch_r24 = (uint32_t)strtoul(argv[i] + 10, NULL, 0);
            g_watch_enabled = 1;
        } else if (strncmp(argv[i], "watch_tb=", 9) == 0) {
            g_watch_tb = (uint64_t)strtoull(argv[i] + 9, NULL, 0);
            g_watch_exact = 1;
        } else if (strcmp(argv[i], "watch_tuple=1") == 0) {
            g_watch_tuple = 1;
        }
    }

    /* COVERAGE default: all-blocks capture ON unless a dispatcher is pinned or
     * the user forced allblocks=0. Pinning implies "sample only that block". */
    if (g_allblocks < 0)
        g_allblocks = g_pin_pc ? 0 : 1;

    if ((g_watch_enabled || g_watch_exact) && !g_after_enabled) {
        qemu_plugin_outs("[R24RING-QEMU-WATCH] ERROR: watch_r24 requires pcs_after; "
                         "refusing a boot-global recurring-PC sample\n");
        return -1;
    }
    if (g_watch_exact && !g_watch_enabled) {
        qemu_plugin_outs("[R24RING-QEMU-WATCH] ERROR: watch_tb requires watch_r24; refusing an unkeyed TB sample\n");
        return -1;
    }
    if (g_watch_tuple && (!g_watch_exact || !g_watch_enabled)) {
        qemu_plugin_outs("[R24RING-QEMU-CONTINUATION-TUPLE] ERROR: watch_tuple=1 requires watch_r24 and watch_tb; refusing a broad sample\n");
        return -1;
    }

    if (g_after_enabled) {
        char buf[176];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU-SCOPE] state=WAIT anchor_qemu=0x%08" PRIx64 "\n",
                 g_after_pc);
        qemu_plugin_outs(buf);
    }
    if (g_watch_enabled && !g_watch_exact) {
        char buf[176];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU-WATCH] state=ARMED r24=0x%08x (D0=PPC r8, D2=PPC r10, A7=PPC r1)\n",
                 g_watch_r24);
        qemu_plugin_outs(buf);
    }
    if (g_watch_exact) {
        char buf[216];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU-WATCH-EXACT] state=ARMED r24=0x%08x tb=0x%08" PRIx64
                 " (per-instruction; D0=r8 D2=r10 r18 logged raw A2-candidate A7=r1)\n",
                 g_watch_r24, g_watch_tb);
        qemu_plugin_outs(buf);
    }

    /* 68k-PC capture window (defaults = mac99 ROM 0xffc00000..0xffffffff). */
    const char *we;
    if ((we = getenv("NS_R24_LO")) && *we)
        g_lo = (uint32_t)strtoull(we, NULL, 0);
    if ((we = getenv("NS_R24_HI")) && *we)
        g_hi = (uint32_t)strtoull(we, NULL, 0);
    if ((we = getenv("NS_R24_NOFILTER")) && *we && *we != '0')
        g_nofilter = 1;
    if ((we = getenv("NS_R24_LO2")) && *we) {
        g_lo2 = (uint32_t)strtoull(we, NULL, 0);
        g_have_win2 = 1;
    }
    if ((we = getenv("NS_R24_HI2")) && *we) {
        g_hi2 = (uint32_t)strtoull(we, NULL, 0);
        g_have_win2 = 1;
    }
    {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] capture: allblocks=%d window=%s[0x%08x,0x%08x]\n",
                 g_allblocks, g_nofilter ? "off " : "", g_lo, g_hi);
        qemu_plugin_outs(buf);
    }

    /* BUG-2 fix: early-boot capture knobs from the host environment.
     * NS_R24_STOP_PC is the QEMU-native 68k PC (r24 value, e.g. 0xffc075d0 for
     * QEMU's first ftentox — NOT the rebased 0x5000xxxx form). */
    const char *e;
    if ((e = getenv("NS_R24_START_PC")) && *e) {
        g_start_pc = (uint32_t)strtoull(e, NULL, 0);
        g_armed    = 0;                /* silent until the anchor is seen */
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_START_PC = 0x%08x (recording ARMS at this r24; "
                 "QEMU-native form, not the rebased 0x5000xxxx)\n", g_start_pc);
        qemu_plugin_outs(buf);
    }
    if ((e = getenv("NS_R24_STOP_PC")) && *e) {
        g_stop_pc = (uint32_t)strtoull(e, NULL, 0);
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_STOP_PC = 0x%08x (dump/stop at this r24)\n",
                 g_stop_pc);
        qemu_plugin_outs(buf);
    }
    if ((e = getenv("NS_R24_STOP_PC_NOEXIT")) && *e && *e != '0')
        g_stop_noexit = 1;
    if ((e = getenv("NS_R24_KEEP_FIRST")) && *e) {
        g_keep_first = (uint32_t)strtoul(e, NULL, 0);
        /* keep the tail non-empty: clamp the frozen prefix to half the ring */
        if (g_keep_first > R24RING_SIZE / 2)
            g_keep_first = R24RING_SIZE / 2;
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_KEEP_FIRST = %u (frozen boot prefix)\n",
                 g_keep_first);
        qemu_plugin_outs(buf);
    }

    /* Genuine-68k dispatcher gate (NS_R24_BLOCK_LO/HI on the emitting PPC block
     * PC). Auto-defaulted to the 68k-emulator dispatch arena when streaming and
     * not explicitly set, so a bare stream boot is "mostly signal". */
    if ((we = getenv("NS_R24_BLOCK_LO")) && *we) {
        g_block_lo = (uint32_t)strtoull(we, NULL, 0);
        g_block_gate = 1;
    }
    if ((we = getenv("NS_R24_BLOCK_HI")) && *we) {
        g_block_hi = (uint32_t)strtoull(we, NULL, 0);
        g_block_gate = 1;
    }
    if (g_block_gate && g_block_hi == 0)   /* only LO given -> open upper bound */
        g_block_hi = 0xffffffffu;

    /* #269 SP-tooling: NS_R24_A7=1 adds the 68k A7 (=PPC r1) column to the
     * stream, for tools/ss-sp-divergence.py. */
    if ((e = getenv("NS_R24_A7")) && *e && *e != '0') {
        g_want_a7 = 1;
        qemu_plugin_outs("[R24RING-QEMU] NS_R24_A7=1 (streaming 68k A7 = PPC r1)\n");
    }

    if ((e = getenv("NS_R24_STREAM_MAX")) && *e) {
        g_stream_max = (uint32_t)strtoul(e, NULL, 0);
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[R24RING-QEMU] NS_R24_STREAM_MAX=%u (stream closes after N records; "
                 "boot continues)\n", g_stream_max);
        qemu_plugin_outs(buf);
    }

    /* RECORD-ONCE trajectory stream (NS_R24_STREAM=/path). Opened once here; a
     * comment header records the capture window so the offline query tool can
     * report it and enforce positive-control discipline. */
    if ((e = getenv("NS_R24_STREAM")) && *e) {
        /* auto-default the genuine-68k dispatcher gate for a bare stream boot */
        if (!g_block_gate) {
            g_block_lo = 0x68060000u;
            g_block_hi = 0x68070000u;
            g_block_gate = 1;
        }
        g_stream = fopen(e, "w");
        if (!g_stream) {
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "[R24RING-QEMU] NS_R24_STREAM: cannot open '%s' — streaming OFF\n", e);
            qemu_plugin_outs(buf);
        } else {
            fprintf(g_stream,
                    "# ns-r24-trajectory v1  window=%s[0x%08x,0x%08x] "
                    "block_gate=[0x%08x,0x%08x]  a7=%d\n"
                    "# columns: index ppc_block_pc r24_68k_pc%s repeat_count\n",
                    g_nofilter ? "off" : "on", g_lo, g_hi,
                    g_block_lo, g_block_hi, g_want_a7,
                    g_want_a7 ? " a7_68k_sp" : "");
            fflush(g_stream);
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "[R24RING-QEMU] NS_R24_STREAM = %s (full-boot 68k trajectory)\n", e);
            qemu_plugin_outs(buf);
        }
    }

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    qemu_plugin_register_atexit_cb(id, atexit_cb, NULL);
    return 0;
}
