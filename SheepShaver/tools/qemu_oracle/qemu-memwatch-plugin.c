/*
 *  Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop).
 *  Not stock SheepShaver. Any guest/env knobs are NS_-prefixed; this plugin takes
 *  only QEMU plugin args (see below) — not env vars.
 *
 *  qemu-memwatch-plugin.c — PPC-readable memory-store oracle.
 *
 *  WHY: the NewWorld 68k bring-up wall (step-6) localized to the 68k-emulator's
 *  RUNTIME-filled opcode-dispatch table: the `fe44` (ftentox) slot on our boot
 *  holds the trap-stub thunk 0x680ff220, while a working boot fills it with a real
 *  FP-handler thunk. We could not recover QEMU's value/filler because lldb cannot
 *  read PPC state through QEMU's gdbstub (no PowerPC target plugin; no cross-gdb).
 *  This plugin closes that gap: QEMU's TCG plugin layer CAN observe every guest
 *  store with its PC, address, AND value (qemu_plugin_mem_value, QEMU >= 8.2), so
 *  it answers "who fills the fe44 slot, and with what?" directly from a real boot.
 *
 *  WHAT IT CAPTURES: every guest STORE matching a filter, logged as
 *    [MEMWATCH] pc=0xPPPPPPPP addr=0xAAAAAAAA val=0xVVVVVVVV sz=N
 *  Filters (combine; a store is logged if it passes ALL active filters):
 *    addr=0xLO[:0xHI]   — store target address in [LO,HI] (HI defaults to LO+3,
 *                         i.e. a single 4-byte cell when no range given)
 *    val=0xLO:0xHI      — stored value in [LO,HI] (use to find table-fills: set the
 *                         range to the arena emulator code window 0x68000000:0x68100000
 *                         to catch any code-pointer being written into a table)
 *    size=N             — only stores of exactly N bytes (1/2/4/8); default any
 *    stopn=N            — exit QEMU after N matching accesses (so the rig terminates
 *                         and the capture is bounded); 0 = run to quit
 *    max=N              — stop LOGGING after N matches (still runs); default 100000
 *    pa=1               — append callback-local guest physical address and IO flag;
 *                         unavailable is explicit, not physical zero. Default/off
 *                         preserves legacy output and performs no hardware lookup.
 *    regs=rN            — log GPR rN on every match. **QEMU splits plugin args on
                         commas**, so `regs=r24,r1` passes only r24; repeat the key
                         instead: `regs=r24,regs=r1`. **r24 is the 68k PC**: an
                         arena store PC (0x680xxxxx) only says "the 68k emulator
                         executed a move", so without r24 the real writer — the 68k
                         instruction — is unrecoverable. Costs CB_R_REGS on the
                         watched accesses; only enabled when supplied.
    mem=rN:OFF:LEN     — hex-dump LEN bytes (<=512) at (rN+OFF) on every match;
                         repeatable up to 4 times. **On the QEMU 9.0.4/v02.13 ROM
                         emulator the 68k a7 is PPC r1** (MEASURED, #974: r23 —
                         the a7 slot of the a0..a7=r16..r23 mapping quoted for our
                         HEAVY DR — reads 0 at every match, while r1 points at a
                         live 68k stack and r22 is the a6 frame pointer). So
                         `mem=r1:-8:64` dumps the 68k STACK at the match — at an
                         `rts`-adjacent 68k PC its top longword is the CALLER's
                         return address. This is what named the caller of the
                         `[0x64]` installer (#974). Positive control for the
                         facility: `mem=r24:-8:16` must contain the instruction
                         bytes of the very store you matched on. Do NOT assume a
                         register mapping — dump r16..r24+r1 once and let the
                         values pick the stack. `mem=@0xADDR:LEN` dumps an
                         ABSOLUTE address instead — the only way to read TRANSIENT
                         loaded code (a heap block that is freed and reused before
                         the run ends; reading it from the monitor afterwards
                         returns whatever now occupies it).
    access=w|r|rw      — watch stores (default), loads, or both. Each logged line
 *                         is tagged `st`/`ld`. The LOAD-watch recovers a value the
 *                         guest READS but never stores into the watched window —
 *                         e.g. the FPSP handler at 68k vector [0x2c] (a ROM addr
 *                         0xffc0xxxx, outside the arena value range) that the F-line
 *                         frame-builder FETCHES via `lwzx r24,r28,r7` at trap time.
 *                         To pin QEMU's live [0x2c] at FP-op time:
 *                           access=r,addr=0x2c:0x2f   (or VBR+0x2c if VBR != 0)
 *
 *  TWO-PHASE DISCOVERY (the intended use for step-6):
 *    Phase 1 (find the slot): val=0x68000000:0x68100000  — every store of an arena
 *      code-pointer into memory. The fe44 table-fill appears as a store whose VALUE
 *      is the real FP-handler thunk; its ADDR is the slot. (On OUR side the slot
 *      holds 0x680ff220; grep the phase-1 log for stores landing at that same addr.)
 *    Phase 2 (pin the fill): addr=<slot from phase 1>  — capture exactly the store
 *      that sets the fe44 slot, with PC (the filler) and val (the handler to install).
 *
 *  Build (same recipe as qemu-r24-plugin.c; macOS needs dynamic_lookup):
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-memwatch-plugin.c $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-memwatch-plugin.so
 *  Load via the rig (supplies the mac99 command line + assets):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-memwatch-plugin.so,val=0x68000000:0x68100000,stopn=5000 -d plugin" \
 *       SheepShaver/tools/qemu-rig.sh --timeout 120
 *  Output ([MEMWATCH]) goes to QEMU's plugin output (-d plugin -> stderr/qemu.log).
 *
 *  CAVEATS:
 *   - Behavioral/value oracle: guest virtual addresses transfer because the same
 *     ROM/loader runs; QEMU device-MMIO addresses do NOT (irrelevant here — we watch
 *     RAM stores). The arena base (0x68xxxxxx) is loader-built; if QEMU's layout
 *     differs, use phase-1 value-discovery rather than assuming the addr.
 *   - The rig's OpenBIOS CD boot is FLAKY under QEMU 11.x (~1/3 stall before the 68k
 *     ROM). If [MEMWATCH] shows ~0 stores, that's the rig — RETRY. (See qemu-r24-plugin.c.)
 *   - Attaching a mem callback to EVERY store is heavy; the filters run in the hot
 *     path. Keep ranges tight and use stopn= to bound the run.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* ---- filters ---- */
static uint64_t g_addr_lo = 0, g_addr_hi = 0;   /* active if g_addr_hi != 0 */
static int      g_addr_active = 0;
static uint64_t g_val_lo = 0, g_val_hi = 0;     /* active if g_val_active */
static int      g_val_active = 0;
static uint64_t g_pc_lo = 0, g_pc_hi = 0;       /* active if g_pc_active */
static int      g_pc_active = 0;
static unsigned g_size = 0;                      /* 0 = any */
static uint64_t g_stopn = 0;                     /* exit after N matches; 0 = off */
static uint64_t g_max = 100000;                  /* stop logging after N matches */
/* access= filter: 1=stores, 2=loads, 3=both. Default stores (back-compat). The
 * load-watch is what recovers a value the guest READS but never stores into the
 * watched window — e.g. the FPSP handler [0x2c] (a ROM addr 0xffc0xxxx) that the
 * 68k frame-builder FETCHES via `lwzx r24,r28,r7` at trap time. */
static int      g_access = 1;

static uint64_t g_hits = 0;
static int g_pa = 0;
/* Strict single-event PPC32 TABLE qualifier; legacy output is unchanged off. */
static int g_qualify = 0;

/* ---- optional GPR capture on a match (regs=r24,r3,...) ----------------------
 * WHY: on the NewWorld path the *writer* of a 68k low-memory cell is almost never
 * the interesting party — the store PC lands in the 68k emulator arena
 * (0x680xxxxx), i.e. "the emulator executed a 68k move.l". The party you want is
 * the 68k instruction, whose PC lives in GPR **r24** (the DR emulator's 68k PC —
 * same convention as ours; see qemu-r24-plugin.c). Without this the arena store PC
 * is a dead end. Reading registers needs QEMU_PLUGIN_CB_R_REGS, so the mem callback
 * is registered with register access only when regs= is supplied (it is not free).
 * Register handle lookup follows qemu-lr-probe-plugin.c, including its
 * FIRST-match-wins rule: QEMU exposes some PPC registers under two feature groups
 * and only the first tracks the live value (a last-match-wins loop reads 0 forever).
 */
#define MW_REG_MAX 16
static char  g_reg_names[MW_REG_MAX][16];
static struct qemu_plugin_register *g_reg_handles[MW_REG_MAX];
static int   g_reg_n = 0;
static int   g_regs_resolved = 0;
static GByteArray *g_regbuf = NULL;

static void mw_add_reg(const char *tok)
{
    if (!tok || !*tok || g_reg_n >= MW_REG_MAX) return;
    char tmp[16];
    size_t n = strlen(tok);
    if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
    memcpy(tmp, tok, n);
    tmp[n] = '\0';
    char *p = tmp;
    while (*p == ' ' || *p == '\t') p++;
    size_t m = strlen(p);
    while (m > 0 && (p[m-1] == ' ' || p[m-1] == '\t' || p[m-1] == '\\')) { p[--m] = '\0'; }
    if (!*p) return;
    snprintf(g_reg_names[g_reg_n], sizeof(g_reg_names[0]), "%s", p);
    g_reg_n++;
}

/* Find rN in the logged-register table, adding it if absent. Returns its slot
 * (or -1 if the table is full) so `mem=` can share the resolver with `regs=`. */
static int mw_reg_slot(const char *name)
{
    for (int r = 0; r < g_reg_n; r++)
        if (strcmp(g_reg_names[r], name) == 0) return r;
    if (g_reg_n >= MW_REG_MAX) return -1;
    mw_add_reg(name);
    return g_reg_n - 1;
}

static void mw_resolve_regs(void)
{
    if (g_regs_resolved) return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        for (int r = 0; r < g_reg_n; r++)
            if (!g_reg_handles[r] && strcmp(d->name, g_reg_names[r]) == 0)
                g_reg_handles[r] = d->handle;   /* first match wins */
    }
    g_array_free(regs, TRUE);
}

/* ---- optional bounded memory dumps relative to a live register --------------
 * `mem=rN:OFF:LEN` (repeatable, up to MW_MEM_MAX) appends a raw hex dump of LEN
 * bytes at (rN + OFF) on every match. WHY: r24 names the 68k instruction that
 * wrote the cell, but not who CALLED the routine containing it. The 68k stack
 * pointer a7 is what carries that. **Do NOT assume the register mapping**: the
 * a0..a7 = r16..r23 mapping quoted for our HEAVY DR does NOT hold on the QEMU
 * 9.0.4/v02.13 ROM emulator, where r23 reads 0 at every match and the live 68k
 * stack is **PPC r1** (r22 is a6) — MEASURED, #974. Dump the candidates once and
 * let the values pick the stack; at an `rts`-adjacent 68k PC the stack's top
 * longword is the caller's return address. That is what turns "this routine
 * installed the vector" into "this routine was called from HERE". Follows
 * qemu-lr-probe-plugin.c's mem_reg/mem_off/mem_len (qemu_plugin_read_memory_vaddr).
 * Positive control for the facility: `mem=r24:-8:16` must show the very
 * instruction bytes of the store you matched on. */
#define MW_MEM_MAX 4
/* reg_slot < 0 => absolute address in `off` (mem=@0xADDR:LEN). WHY absolute:
 * transient loaded code (a block freed and reused by desktop time) cannot be read
 * back from the monitor after the run — it must be dumped AT the match. */
struct mw_mem_spec { int reg_slot; int32_t off; size_t len; };
static struct mw_mem_spec g_mem[MW_MEM_MAX];
static int g_mem_n = 0;
static GByteArray *g_membuf = NULL;

static uint32_t mw_read_reg(int slot)
{
    struct qemu_plugin_register *h = g_reg_handles[slot];
    if (!h) return 0;
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf)) return 0;
    guint n = g_regbuf->len;
    if (n < 4) return 0;
    const guint8 *p = g_regbuf->data + (n - 4);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] <<  8) | (uint32_t)p[3];
}

static void mw_append_mem(char *buf, int *pos, size_t cap)
{
    for (int m = 0; m < g_mem_n; m++) {
        if (*pos >= (int)cap - 48) return;
        int rs = g_mem[m].reg_slot;
        uint32_t addr = (rs < 0) ? (uint32_t)g_mem[m].off
                                 : mw_read_reg(rs) + (uint32_t)g_mem[m].off;
        if (rs < 0) {
            if (!g_membuf) g_membuf = g_byte_array_new();
            g_byte_array_set_size(g_membuf, 0);
            if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, g_mem[m].len)) {
                *pos += snprintf(buf + *pos, cap - *pos,
                                 " mem@0x%08" PRIx32 "=<unreadable>", addr);
                continue;
            }
            *pos += snprintf(buf + *pos, cap - *pos, " mem@0x%08" PRIx32 "=", addr);
            for (guint i = 0; i < g_membuf->len && *pos < (int)cap - 3; i++)
                *pos += snprintf(buf + *pos, cap - *pos, "%02x", g_membuf->data[i]);
            continue;
        }
        if (!g_membuf) g_membuf = g_byte_array_new();
        g_byte_array_set_size(g_membuf, 0);
        if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, g_mem[m].len)) {
            *pos += snprintf(buf + *pos, cap - *pos, " mem_%s%+d@0x%08" PRIx32 "=<unreadable>",
                             g_reg_names[g_mem[m].reg_slot], g_mem[m].off, addr);
            continue;
        }
        *pos += snprintf(buf + *pos, cap - *pos, " mem_%s%+d@0x%08" PRIx32 "=",
                         g_reg_names[g_mem[m].reg_slot], g_mem[m].off, addr);
        for (guint i = 0; i < g_membuf->len && *pos < (int)cap - 3; i++)
            *pos += snprintf(buf + *pos, cap - *pos, "%02x", g_membuf->data[i]);
    }
}

/* Qualifier reads are exact-width and retain API status independently of zeros.
 * PPC GDB serializes core and SPR registers in the current CPU byte order. */
struct mw_reg_read { int ok; guint bytes; uint8_t raw[4]; };
static struct mw_reg_read mw_read_reg_exact(int slot)
{
    struct mw_reg_read r = {0};
    if (!g_reg_handles[slot]) return r;
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    r.ok = qemu_plugin_read_register(g_reg_handles[slot], g_regbuf);
    r.bytes = g_regbuf->len;
    if (r.ok && r.bytes == 4) memcpy(r.raw, g_regbuf->data, 4);
    return r;
}
static uint32_t mw_u32(const uint8_t p[4], int be)
{
    return be ? ((uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 |
                 (uint32_t)p[2]<<8 | p[3])
              : ((uint32_t)p[3]<<24 | (uint32_t)p[2]<<16 |
                 (uint32_t)p[1]<<8 | p[0]);
}
/* The fixed one-row/8-register/216-byte recipe fits below 4096 output bytes.
 * No handle or mutable translation object survives: userdata packs copied bytes
 * plus size/read validity, independently for each instrumented translation. */
static void mw_append_qualified(char *buf, int *pos, size_t cap,
                                qemu_plugin_meminfo_t info, uintptr_t packed)
{
    uint32_t raw_word = (uint32_t)packed;
    unsigned copied = (packed >> 32) & 7u, size4 = (packed >> 35) & 1u;
    int tb_valid = size4 && copied == 4;
    uint8_t insn[4] = {raw_word >> 24, raw_word >> 16, raw_word >> 8, raw_word};
    int mem_be = qemu_plugin_mem_is_big_endian(info);
    /* Normal STW uses the current PPC memory order. Other classes retain raw
     * instruction/register data but cannot supply numerical window bases. */
    int order_valid = tb_valid && (mw_u32(insn, mem_be) >> 26) == 36;
    struct mw_reg_read reads[8];
    uint32_t values[8] = {0};
    int valid[8] = {0};
    mw_resolve_regs();
    for (int r = 0; r < 8; ++r) reads[r] = mw_read_reg_exact(r);
    /* msr is slot6 in this fixed recipe. Check its actual LE bit; never use a
     * previous run's MSR or an expected operand to establish byte order. */
    if (!reads[6].ok || reads[6].bytes != 4 ||
        ((mw_u32(reads[6].raw, mem_be) & 1u) != (unsigned)!mem_be))
        order_valid = 0;
    *pos += snprintf(buf + *pos, cap - *pos,
                     " tb_size4=%u tb_got=%u tb_valid=%d", size4, copied, tb_valid);
    if (tb_valid)
        *pos += snprintf(buf + *pos, cap - *pos, " tb_bytes=%08" PRIx32, raw_word);
    *pos += snprintf(buf + *pos, cap - *pos, " mem_be=%d reg_order=%s",
                     mem_be, order_valid ? (mem_be ? "be" : "le") : "unknown");
    for (int r = 0; r < 8; ++r) {
        int raw_valid = reads[r].ok && reads[r].bytes == 4;
        valid[r] = raw_valid && order_valid;
        if (valid[r]) values[r] = mw_u32(reads[r].raw, mem_be);
        *pos += snprintf(buf + *pos, cap - *pos, " %s_ok=%d %s_n=%u %s_valid=%d",
                         g_reg_names[r], reads[r].ok, g_reg_names[r], reads[r].bytes,
                         g_reg_names[r], valid[r]);
        if (raw_valid)
            *pos += snprintf(buf + *pos, cap - *pos, " %s_raw=%08" PRIx32,
                             g_reg_names[r], mw_u32(reads[r].raw, 1));
        if (valid[r])
            *pos += snprintf(buf + *pos, cap - *pos, " %s=0x%08" PRIx32,
                             g_reg_names[r], values[r]);
    }
    for (int m = 0; m < 4; ++m) {
        int rs = g_mem[m].reg_slot;
        int base_valid = rs < 0 || valid[rs];
        int64_t addr = rs < 0 ? (uint32_t)g_mem[m].off
                             : (int64_t)values[rs] + g_mem[m].off;
        int addr_valid = base_valid && addr >= 0 &&
                         (uint64_t)addr + g_mem[m].len <= (UINT64_C(1) << 32);
        int ok = 0; guint got = 0;
        if (addr_valid) {
            if (!g_membuf) g_membuf = g_byte_array_new();
            g_byte_array_set_size(g_membuf, 0);
            ok = qemu_plugin_read_memory_vaddr(addr, g_membuf, g_mem[m].len);
            got = g_membuf->len;
        }
        int complete = addr_valid && ok && got == g_mem[m].len;
        *pos += snprintf(buf + *pos, cap - *pos,
                         " m%d_base_valid=%d m%d_addr_valid=%d m%d_req=%zu"
                         " m%d_ok=%d m%d_got=%u m%d_valid=%d",
                         m, base_valid, m, addr_valid, m, g_mem[m].len,
                         m, ok, m, got, m, complete);
        if (addr_valid)
            *pos += snprintf(buf + *pos, cap - *pos, " m%d_addr=0x%08" PRIx64,
                             m, (uint64_t)addr);
        if (complete) {
            *pos += snprintf(buf + *pos, cap - *pos, " m%d_bytes=", m);
            for (guint b = 0; b < got; ++b)
                *pos += snprintf(buf + *pos, cap - *pos, "%02x", g_membuf->data[b]);
        }
    }
    *pos += snprintf(buf + *pos, cap - *pos, " qual_end=1");
}

/* ---- per-access memory callback ---- */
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

    if (g_addr_active && (vaddr < g_addr_lo || vaddr > g_addr_hi))
        return;

    uint64_t pc = g_qualify ? g_pc_lo : (uint64_t)(uintptr_t)udata;
    if (g_pc_active && (pc < g_pc_lo || pc > g_pc_hi))
        return;

    /* Read the stored value (QEMU >= 8.2). Width follows the access size; we
     * normalize to a 64-bit host integer for range testing + logging. */
    qemu_plugin_mem_value v = qemu_plugin_mem_get_value(info);
    if (g_qualify && v.type != QEMU_PLUGIN_MEM_VALUE_U32) return;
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
        char buf[16384];
        int k = snprintf(buf, sizeof(buf),
                 "[MEMWATCH] #%" PRIu64 " %s pc=0x%08" PRIx64 " addr=0x%08" PRIx64
                 " val=0x%016" PRIx64 " sz=%u",
                 g_hits, is_store ? "st" : "ld", pc, vaddr, val, sz);
        if (g_pa) {
            /* The handle expires at callback return. Query this access, not a
             * later debug translation; NULL must not fabricate a RAM PA0. */
            struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, vaddr);
            if (hw) {
                uint64_t pa = qemu_plugin_hwaddr_phys_addr(hw);
                int io = qemu_plugin_hwaddr_is_io(hw);
                k += snprintf(buf + k, sizeof(buf) - k,
                              " vcpu=%u pa=0x%016" PRIx64 " io=%d", vcpu, pa, io);
            } else {
                k += snprintf(buf + k, sizeof(buf) - k,
                              " vcpu=%u pa=<unavailable>", vcpu);
            }
        }
        if (g_qualify) {
            mw_append_qualified(buf, &k, sizeof(buf), info, (uintptr_t)udata);
        }
        if (!g_qualify && g_reg_n) {
            mw_resolve_regs();
            for (int r = 0; r < g_reg_n && k < (int)sizeof(buf) - 24; r++)
                k += snprintf(buf + k, sizeof(buf) - k, " %s=0x%08x",
                              g_reg_names[r], mw_read_reg(r));
        }
        if (!g_qualify && g_mem_n) {
            mw_resolve_regs();
            mw_append_mem(buf, &k, sizeof(buf));
        }
        if (k < (int)sizeof(buf) - 2) { buf[k++] = '\n'; buf[k] = '\0'; }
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

/* ---- translate: attach mem cb to every memory-access instruction ---- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    /* Match the callback's access mask to g_access: W-only stores, R-only loads,
     * RW both. (QEMU filters delivery to the cb by this rw enum.) */
    enum qemu_plugin_mem_rw rw =
        (g_access == 1) ? QEMU_PLUGIN_MEM_W :
        (g_access == 2) ? QEMU_PLUGIN_MEM_R : QEMU_PLUGIN_MEM_RW;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        uintptr_t userdata = (uintptr_t)pc;
        if (g_qualify) {
            if (pc != g_pc_lo) continue;
            uint8_t bytes[4] = {0};
            unsigned size4 = qemu_plugin_insn_size(insn) == 4;
            size_t got = size4 ? qemu_plugin_insn_data(insn, bytes, 4) : 0;
            userdata = (uintptr_t)mw_u32(bytes, 1) |
                       ((uintptr_t)got << 32) | ((uintptr_t)size4 << 35);
        }
        qemu_plugin_register_vcpu_mem_cb(insn, mem_cb,
                                         (g_reg_n || g_mem_n)
                                             ? QEMU_PLUGIN_CB_R_REGS
                                             : QEMU_PLUGIN_CB_NO_REGS,
                                         rw,
                                         (void *)userdata);
    }
}

static void parse_range(const char *s, uint64_t *lo, uint64_t *hi, int single_cell)
{
    const char *colon = strchr(s, ':');
    *lo = (uint64_t)strtoull(s, NULL, 0);
    if (colon)
        *hi = (uint64_t)strtoull(colon + 1, NULL, 0);
    else
        *hi = single_cell ? (*lo + 3) : *lo;   /* addr: default 4-byte cell */
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "qualify=", 8) == 0) {
            if (strcmp(argv[i], "qualify=1") && strcmp(argv[i], "qualify=0")) return -1;
            g_qualify = !strcmp(argv[i], "qualify=1");
        } else if (strncmp(argv[i], "pa=", 3) == 0) {
            if (strcmp(argv[i], "pa=1") && strcmp(argv[i], "pa=0"))
                return -1;
            g_pa = !strcmp(argv[i], "pa=1");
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
            else                            g_access = 1;   /* "w" / default */
        } else if (strncmp(argv[i], "regs=", 5) == 0) {
            /* regs=r24,r3 — log those GPRs on every match. r24 = the 68k PC. */
            char tmp[128];
            snprintf(tmp, sizeof(tmp), "%s", argv[i] + 5);
            for (char *tok = strtok(tmp, ","); tok; tok = strtok(NULL, ","))
                mw_add_reg(tok);
        } else if (strncmp(argv[i], "mem=", 4) == 0) {
            /* mem=rN:OFF:LEN — hex-dump LEN bytes at (rN+OFF) on every match.
             * r24 = the 68k PC. The 68k a7 is r1 on the QEMU v02.13 ROM
             * emulator (NOT r23 — measured, #974); verify before assuming. */
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "%s", argv[i] + 4);
            char *save = NULL;
            char *rn  = strtok_r(tmp, ":", &save);
            char *off = strtok_r(NULL, ":", &save);
            char *len = strtok_r(NULL, ":", &save);
            if (rn && rn[0] == '@' && off && g_mem_n < MW_MEM_MAX) {
                /* mem=@0xADDR:LEN — absolute dump (transient code) */
                long l = strtol(off, NULL, 0);
                if (l > 0 && l <= 512) {
                    g_mem[g_mem_n].reg_slot = -1;
                    g_mem[g_mem_n].off = (int32_t)strtoul(rn + 1, NULL, 0);
                    g_mem[g_mem_n].len = (size_t)l;
                    g_mem_n++;
                }
            } else if (rn && len && g_mem_n < MW_MEM_MAX) {
                /* strip QEMU's trailing backslash/space quirks */
                for (char *p = rn + strlen(rn); p > rn && (p[-1]==' '||p[-1]=='\\'); ) *--p = 0;
                int slot = mw_reg_slot(rn);
                long l = strtol(len, NULL, 0);
                if (slot >= 0 && l > 0 && l <= 512) {
                    g_mem[g_mem_n].reg_slot = slot;
                    g_mem[g_mem_n].off = off ? (int32_t)strtol(off, NULL, 0) : 0;
                    g_mem[g_mem_n].len = (size_t)l;
                    g_mem_n++;
                }
            }
        } else if (strncmp(argv[i], "pc=", 3) == 0) {
            parse_range(argv[i] + 3, &g_pc_lo, &g_pc_hi, 0);
            g_pc_active = 1;
        }
    }

    if (g_qualify) {
        static const char *names[8] = {"r4","r17","r24","r27","r18","r19","msr","sdr1"};
        static const struct mw_mem_spec windows[4] = {
            {-1, 0x68061460, 64}, {2, -64, 96}, {4, -4, 16}, {5, 0, 40}};
        if (!info || !info->system_emulation || !info->target_name || strcmp(info->target_name, "ppc") ||
            info->system.smp_vcpus != 1 || info->system.max_vcpus != 1 ||
            sizeof(uintptr_t) < 8 || !g_pa || g_access != 1 || g_size != 4 ||
            !g_addr_active || g_addr_lo != 0xf20 || g_addr_hi != 0xf20 ||
            !g_pc_active || g_pc_lo != 0x68061474 || g_pc_hi != g_pc_lo ||
            g_val_active || g_max != 1 || g_stopn || g_reg_n != 8 || g_mem_n != 4)
            return -1;
        for (int r = 0; r < 8; ++r)
            if (strcmp(g_reg_names[r], names[r])) return -1;
        for (int m = 0; m < 4; ++m)
            if (g_mem[m].reg_slot != windows[m].reg_slot ||
                g_mem[m].off != windows[m].off || g_mem[m].len != windows[m].len)
                return -1;
    }

    char buf[256];
    snprintf(buf, sizeof(buf),
             "[MEMWATCH] install: access=%s addr=%s[0x%08" PRIx64 ",0x%08" PRIx64 "] "
             "val=%s[0x%" PRIx64 ",0x%" PRIx64 "] size=%u stopn=%" PRIu64
             " max=%" PRIu64 "%s\n",
             g_access == 1 ? "w" : g_access == 2 ? "r" : "rw",
             g_addr_active ? "on " : "off", g_addr_lo, g_addr_hi,
             g_val_active ? "on " : "off", g_val_lo, g_val_hi,
             g_size, g_stopn, g_max, g_pa ? " pa=on" : "");
    qemu_plugin_outs(buf);
    if (g_qualify) qemu_plugin_outs("[MEMWATCH] qualify=1 ppc32-single table windows=4 bytes=216\n");
    if (g_reg_n) {
        char rb[256];
        int k = snprintf(rb, sizeof(rb), "[MEMWATCH] regs=");
        for (int r = 0; r < g_reg_n && k < (int)sizeof(rb) - 20; r++)
            k += snprintf(rb + k, sizeof(rb) - k, "%s%s", r ? "," : "", g_reg_names[r]);
        snprintf(rb + k, sizeof(rb) - k, "\n");
        qemu_plugin_outs(rb);
    }

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    return 0;
}
