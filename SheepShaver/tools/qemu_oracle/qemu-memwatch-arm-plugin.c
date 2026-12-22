/*
 *  Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop).
 *  Not stock SheepShaver. Any guest/env knobs are NS_-prefixed; this plugin takes
 *  only QEMU plugin args (see below) — not env vars.
 *
 *  qemu-memwatch-arm-plugin.c — PC-TRIGGERED (armed) memory-store/load oracle.
 *
 *  WHY (the problem this solves): qemu-memwatch-plugin.c attaches a per-store mem
 *  callback to EVERY memory access from the very first guest instruction. That heavy
 *  per-store body (value read + filtering) correlates with the rig's flaky OpenBIOS
 *  CD boot stalling at ~3-35 stores — long before the 9.0.1 ROM's FP-presence-detect
 *  (StartInit's ftentox/fe44, the 68k PC for which lives in guest GPR r24 and which,
 *  on QEMU, rebases to ROMBase 0xffc0xxxx). We could never observe what a WORKING
 *  boot has at 68k low-mem cells [0x2c] (F-line handler) and [0x120] (FP-emulator)
 *  AT that FP op, because the per-store cost killed the boot first.
 *
 *  THE FIX (PC-trigger / "arm"): borrow qemu-r24-plugin.c's LIGHT per-BLOCK
 *  tb-exec callback that reads guest r24 once per block (cheap). When r24 enters a
 *  configured 68k-PC window [arm_lo, arm_hi], set a global `g_armed` flag. The
 *  per-store mem_cb's FIRST line is `if (!g_armed) return;` BEFORE any value read or
 *  filtering — so until the arm fires the per-store cost is just one bool load. This
 *  is what should let QEMU survive to the FP region. Once armed, the existing
 *  addr=/val=/size=/access= filters work exactly as in qemu-memwatch-plugin.c.
 *
 *  BACK-COMPAT: if NO arm_lo/arm_hi is given, g_armed starts at 1 (always armed),
 *  so the plugin behaves identically to qemu-memwatch-plugin.c.
 *
 *  ARGS (superset of qemu-memwatch-plugin.c):
 *    arm_lo=0xADDR arm_hi=0xADDR  — guest-r24 (68k PC) arm window. When r24 enters
 *                                   [arm_lo,arm_hi] the per-store body activates.
 *                                   Default DISARMED-OFF == always armed (back-compat).
 *    armforever=0|1               — once armed, stay armed even if r24 leaves the
 *                                   window (default 1; the FP op is brief). 0 = track
 *                                   the window live (armed only while r24 inside).
 *    addr=0xLO[:0xHI]             — store/load target in [LO,HI] (HI default LO+3).
 *    val=0xLO:0xHI                — stored/loaded value in [LO,HI].
 *    size=N                       — only N-byte accesses (1/2/4/8); default any.
 *    stopn=N                      — exit QEMU after N matching accesses; 0 = run.
 *    max=N                        — stop LOGGING after N matches (still runs).
 *    access=w|r|rw                — stores (default), loads, or both.
 *
 *  OUTPUT LINE (when an arm window is set, the per-block arm cb samples guest r24
 *  and each [MEMWATCH] line carries it — NAMES the 68k routine doing the access):
 *    [MEMWATCH] #N st|ld pc=0xPPC_PC r24=0x68k_PC addr=0xADDR val=0xVAL sz=N
 *  r24=0xffffffff means "no r24 sample yet" (only happens with no arm window).
 *
 *  To capture QEMU's live [0x2c]/[0x120] at the FP-presence-detect:
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-memwatch-arm-plugin.c $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-memwatch-arm.so
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-memwatch-arm.so,arm_lo=0xffc08000,arm_hi=0xffc08300,access=rw,addr=0x2c:0x2f -d plugin" \
 *       SheepShaver/tools/qemu-rig.sh --rundir /tmp/mw-arm --timeout 150
 *    # second capture: addr=0x120:0x123. Confirm the arm window against the
 *    # r24-plugin's ring (QEMU 68k PCs rebase to 0xffc0xxxx; the FP region
 *    # ~0x500081xx is ~0xffc081xx in r24).
 *  METHOD CAVEAT (2026-06-19, load-bearing): qemu-rig.sh SIGTERMs its QEMU shortly
 *  after the 3s probe (its own process management) — boot never completes, no ARMED.
 *  DRIVE QEMU DIRECTLY instead (QEMU survives, boots to the FP region):
 *    qemu-system-ppc -M mac99 -m 512 -drive file=<test ISO>,format=raw,media=cdrom \
 *      -boot d -display none -monitor unix:RD/mon.sock,server,nowait \
 *      -plugin /tmp/qemu-memwatch-arm.so,arm_lo=0xffc08000,arm_hi=0xffc08300,access=rw,addr=0x2c:0x2f \
 *      -d plugin > RD/qemu.log 2>&1 &   # then poll RD/qemu.log for ARMED; reap by exact PID
 *
 *  POSITIVE CONTROL: an "[MEMWATCH-ARM] ARMED r24=0x...." line is emitted exactly
 *  once when the arm fires, so the log PROVES r24 actually entered the window before
 *  any captured value is trusted. If that line never appears, QEMU stalled before
 *  the FP op even with the light gate — the honest answer is "QEMU can't reach it".
 *
 *  CAVEATS (inherited): behavioral/value oracle only (RAM stores transfer, QEMU
 *  device-MMIO addresses do NOT — irrelevant here). The rig's OpenBIOS CD boot is
 *  FLAKY (~1/3+ stall) — RETRY several times. r24 read is via
 *  qemu_plugin_read_register (a register), immune to QEMU MMU-context x-read flakiness.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* ---- store/load filters (same as qemu-memwatch-plugin.c) ---- */
static uint64_t g_addr_lo = 0, g_addr_hi = 0;
static int      g_addr_active = 0;
static uint64_t g_val_lo = 0, g_val_hi = 0;
static int      g_val_active = 0;
static unsigned g_size = 0;
static uint64_t g_stopn = 0;
static uint64_t g_max = 100000;
static int      g_access = 1;            /* 1=stores, 2=loads, 3=both */
static uint64_t g_hits = 0;

/* ---- PC-trigger (arm) state ---- */
static uint64_t g_arm_lo = 0, g_arm_hi = 0;  /* r24 arm window */
static int      g_arm_active = 0;            /* an arm window was configured */
static int      g_arm_forever = 1;           /* stay armed after first entry */
static volatile int g_armed = 1;             /* gate for the per-store body */
static int      g_arm_announced = 0;         /* emit the ARMED line once */
/* Latest guest r24 (68k PC) sampled at block entry by the arm cb. The per-store
 * mem_cb prints this so each capture NAMES the 68k routine doing the access — the
 * store/load happens inside the block whose entry set g_last_r24. (Requires an arm
 * window, since the arm cb is what samples r24; 0xffffffff = "no sample yet".) */
static volatile uint32_t g_last_r24 = 0xffffffff;

/* ---- r24 register handle, resolved lazily in vCPU context (from r24-plugin) ---- */
static struct qemu_plugin_register *g_r24 = NULL;
static int          g_r24_resolved = 0;
static GByteArray  *g_regbuf = NULL;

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
        if (d->name && strcmp(d->name, "r24") == 0) {
            g_r24 = d->handle;
            break;
        }
    }
    g_array_free(regs, TRUE);
}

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
    const guint8 *p = g_regbuf->data + (n - 4);
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return 1;
}

/* ---- per-BLOCK exec callback: cheap arm check (only attached if arm window set) ---- */
static void block_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    resolve_r24();
    uint32_t r24 = 0;
    if (!read_r24(&r24))
        return;

    /* Stash for the per-store mem_cb's [MEMWATCH] line (names the 68k routine). */
    g_last_r24 = r24;

    int inside = (r24 >= g_arm_lo && r24 <= g_arm_hi);
    if (inside) {
        if (!g_armed || !g_arm_announced) {
            g_armed = 1;
            if (!g_arm_announced) {
                g_arm_announced = 1;
                char buf[128];
                snprintf(buf, sizeof(buf),
                         "[MEMWATCH-ARM] ARMED r24=0x%08x (window 0x%08" PRIx64
                         "..0x%08" PRIx64 ")\n", r24, g_arm_lo, g_arm_hi);
                qemu_plugin_outs(buf);
            }
        }
    } else if (!g_arm_forever) {
        g_armed = 0;   /* live-track: disarm when r24 leaves the window */
    }
}

/* ---- per-access memory callback (gated on g_armed FIRST) ---- */
static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info,
                   uint64_t vaddr, void *udata)
{
    (void)vcpu;
    /* THE GATE: cheapest possible check before any value read / filtering. Until
     * the arm fires this is the entire per-store cost (one bool load + return). */
    if (!g_armed)
        return;

    int is_store = qemu_plugin_mem_is_store(info);
    int want = is_store ? 1 : 2;
    if (!(g_access & want))
        return;

    unsigned sz = 1u << qemu_plugin_mem_size_shift(info);
    if (g_size && sz != g_size)
        return;

    if (g_addr_active && (vaddr < g_addr_lo || vaddr > g_addr_hi))
        return;

    qemu_plugin_mem_value v = qemu_plugin_mem_get_value(info);
    uint64_t val = 0;
    switch (v.type) {
    case QEMU_PLUGIN_MEM_VALUE_U8:  val = v.data.u8;  break;
    case QEMU_PLUGIN_MEM_VALUE_U16: val = v.data.u16; break;
    case QEMU_PLUGIN_MEM_VALUE_U32: val = v.data.u32; break;
    case QEMU_PLUGIN_MEM_VALUE_U64: val = v.data.u64; break;
    default: return;
    }

    if (g_val_active && (val < g_val_lo || val > g_val_hi))
        return;

    g_hits++;
    if (g_hits <= g_max) {
        uint64_t pc = (uint64_t)(uintptr_t)udata;
        char buf[192];
        snprintf(buf, sizeof(buf),
                 "[MEMWATCH] #%" PRIu64 " %s pc=0x%08" PRIx64 " r24=0x%08x"
                 " addr=0x%08" PRIx64 " val=0x%016" PRIx64 " sz=%u\n",
                 g_hits, is_store ? "st" : "ld", pc, g_last_r24, vaddr, val, sz);
        qemu_plugin_outs(buf);
    }

    if (g_stopn && g_hits >= g_stopn) {
        char buf[96];
        snprintf(buf, sizeof(buf),
                 "[MEMWATCH] stopn=%" PRIu64 " reached — exiting\n", g_stopn);
        qemu_plugin_outs(buf);
        exit(0);
    }
}

/* ---- translate: attach mem cb to every access insn; arm cb to every block ---- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    enum qemu_plugin_mem_rw rw =
        (g_access == 1) ? QEMU_PLUGIN_MEM_W :
        (g_access == 2) ? QEMU_PLUGIN_MEM_R : QEMU_PLUGIN_MEM_RW;

    /* arm callback: per-block, only needed when an arm window is configured.
     * QEMU_PLUGIN_CB_R_REGS so the cb may read r24. */
    if (g_arm_active) {
        qemu_plugin_register_vcpu_tb_exec_cb(tb, block_exec_cb,
                                             QEMU_PLUGIN_CB_R_REGS, NULL);
    }

    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        qemu_plugin_register_vcpu_mem_cb(insn, mem_cb,
                                         QEMU_PLUGIN_CB_NO_REGS,
                                         rw,
                                         (void *)(uintptr_t)pc);
    }
}

static void parse_range(const char *s, uint64_t *lo, uint64_t *hi, int single_cell)
{
    const char *colon = strchr(s, ':');
    *lo = (uint64_t)strtoull(s, NULL, 0);
    if (colon)
        *hi = (uint64_t)strtoull(colon + 1, NULL, 0);
    else
        *hi = single_cell ? (*lo + 3) : *lo;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "arm_lo=", 7) == 0) {
            g_arm_lo = (uint64_t)strtoull(argv[i] + 7, NULL, 0);
            g_arm_active = 1;
        } else if (strncmp(argv[i], "arm_hi=", 7) == 0) {
            g_arm_hi = (uint64_t)strtoull(argv[i] + 7, NULL, 0);
            g_arm_active = 1;
        } else if (strncmp(argv[i], "armforever=", 11) == 0) {
            g_arm_forever = (int)strtol(argv[i] + 11, NULL, 0) ? 1 : 0;
        } else if (strncmp(argv[i], "addr=", 5) == 0) {
            parse_range(argv[i] + 5, &g_addr_lo, &g_addr_hi, 1);
            g_addr_active = 1;
        } else if (strncmp(argv[i], "val=", 4) == 0) {
            parse_range(argv[i] + 4, &g_val_lo, &g_val_hi, 0);
            g_val_active = 1;
        } else if (strncmp(argv[i], "size=", 5) == 0) {
            g_size = (unsigned)strtoul(argv[i] + 5, NULL, 0);
        } else if (strncmp(argv[i], "stopn=", 6) == 0) {
            g_stopn = (uint64_t)strtoull(argv[i] + 6, NULL, 0);
        } else if (strncmp(argv[i], "max=", 4) == 0) {
            g_max = (uint64_t)strtoull(argv[i] + 4, NULL, 0);
        } else if (strncmp(argv[i], "access=", 7) == 0) {
            const char *a = argv[i] + 7;
            if (strcmp(a, "r") == 0)        g_access = 2;
            else if (strcmp(a, "rw") == 0)  g_access = 3;
            else                            g_access = 1;
        }
    }

    /* If only one of arm_lo/arm_hi was given, treat the other as open-ended. */
    if (g_arm_active) {
        if (g_arm_hi == 0) g_arm_hi = 0xffffffffull;
        /* g_arm_lo default 0 is fine */
        g_armed = 0;            /* start DISARMED; the arm cb flips it */
    } else {
        g_armed = 1;            /* back-compat: always armed */
    }

    char buf[320];
    snprintf(buf, sizeof(buf),
             "[MEMWATCH-ARM] install: arm=%s[0x%08" PRIx64 ",0x%08" PRIx64 "] "
             "forever=%d access=%s addr=%s[0x%08" PRIx64 ",0x%08" PRIx64 "] "
             "val=%s[0x%" PRIx64 ",0x%" PRIx64 "] size=%u stopn=%" PRIu64
             " max=%" PRIu64 " (initial armed=%d)\n",
             g_arm_active ? "on " : "off", g_arm_lo, g_arm_hi, g_arm_forever,
             g_access == 1 ? "w" : g_access == 2 ? "r" : "rw",
             g_addr_active ? "on " : "off", g_addr_lo, g_addr_hi,
             g_val_active ? "on " : "off", g_val_lo, g_val_hi,
             g_size, g_stopn, g_max, g_armed);
    qemu_plugin_outs(buf);

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    return 0;
}
