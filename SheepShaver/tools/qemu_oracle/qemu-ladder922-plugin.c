/*
 * qemu-ladder922-plugin.c -- read-only TCG observer for a Mac OS 9.2.2 / v02.28
 * early-boot landmark ladder on QEMU mac99 (single vCPU).
 *
 * Driver/analyzer: qemu-ladder922.py (README-trajdiff.md, "9.2.2 / v02.28
 * ladder"), #2927 WP1.
 * Build: cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup
 *        -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) <this> -o <so>
 *
 * WHY: ss-trajdiff had only 9.0.1 ladders, and the 68k emulator's save-record
 * exhaustion (KCall slot 15, 0x6806e8fc) needed a healthy baseline. The arena
 * and ROM addresses below are v02.28 (universal 9.2.2 ISO, ROM at 0xffc00000,
 * emulator at 0x6806xxxx, EDP 0x68fff000); another ROM version needs its own
 * decode. This plugin records, against ONE exact per-instruction pre-execution
 * counter:
 *   - first execution of every 1 MiB EA bucket            ([FIRSTBKT])
 *   - every hit of selected PCs (KCall table, save-record
 *     allocator/release, emulator exception entry)          ([PC]/[ALLOC]/[REL])
 *   - every exception/interrupt (discontinuity callback):
 *     census keyed by 100M-insn bucket x type x vector x from_pc   ([CENSUS])
 *     plus an ordered log of the first N and of every non-routine one ([EXC])
 *   - stores to selected 68k low-memory globals (first + count)  ([LM])
 *   - the emulator's (PC 0x680xxxxx) first data read of 36 selected 68k ROM
 *     opcode addresses ffc00xxx; a read may be a prefetch, not execution
 *                                                          ([ROMRD])
 *   - periodic samples (pc, r24, msr) with host wall time   ([TICK])
 * It never writes guest state, never reads guest memory via debug paths, and
 * does not alter input. It DOES change timing: without -icount the guest's
 * timebase/DEC follow host time, and the per-instruction and per-store
 * callbacks slow the guest relative to that clock, so interrupt placement and
 * census rates are those of an INSTRUMENTED boot, not of an uninstrumented one.
 * Counts are instruction ENTRIES (inline add before each insn), not
 * retirements: a faulting insn is counted.
 * Limits: single vCPU only; register reads in the discontinuity callback are
 * whatever QEMU exposes there (failures are counted, never printed as zero).
 */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define NBKT 4096
typedef struct { uint64_t icount; uint64_t since_tick; uint64_t first[NBKT]; } VCPU;
static struct qemu_plugin_scoreboard *sb;
static qemu_plugin_u64 e_icount, e_tick;
static uint64_t TICK = 20000000ULL;
static uint64_t CENSUS_BKT = 100000000ULL;
static int exc_log_first = 3000, exc_log_unusual_max = 100000;
static int exc_logged_first, exc_logged_unusual;

/* registers */
enum { R_PC, R_MSR, R_R1, R_R3, R_R7, R_R24, R_R31, R_LR, R_SRR0, R_SRR1, R_DAR, R_DSISR, R_N };
static const char *rname[R_N] = {"pc","msr","r1","r3","r7","r24","r31","lr","srr0","srr1","dar","dsisr"};
static struct qemu_plugin_register *rh[R_N];
static GByteArray *rbuf;
static uint64_t reg_fail;

static int rd(int i, uint32_t *out)
{
    if (!rh[i]) return 0;
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_register(rh[i], rbuf) || rbuf->len < 4) { reg_fail++; return 0; }
    /* target (big-endian) byte order; take low 32 bits */
    const uint8_t *b = rbuf->data; size_t n = rbuf->len;
    *out = (uint32_t)b[n-4]<<24 | (uint32_t)b[n-3]<<16 | (uint32_t)b[n-2]<<8 | b[n-1];
    return 1;
}
static void fmtreg(char *dst, size_t dn, int i)
{
    uint32_t v; if (rd(i, &v)) snprintf(dst, dn, "%s=%08x", rname[i], v);
    else snprintf(dst, dn, "%s=UNK", rname[i]);
}
static uint64_t ic(unsigned v) { return qemu_plugin_u64_get(e_icount, v); }
static int64_t now_us(void) { return g_get_real_time(); }

static void vcpu_init(qemu_plugin_id_t id, unsigned int vcpu)
{
    GArray *regs = qemu_plugin_get_registers();
    GString *s = g_string_new("[REGS] available:");
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d = &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        g_string_append_printf(s, " %s", d->name);
        for (int k = 0; k < R_N; k++)
            if (!rh[k] && g_ascii_strcasecmp(d->name, rname[k]) == 0) rh[k] = d->handle;
    }
    g_string_append(s, "\n[REGS] bound:");
    for (int k = 0; k < R_N; k++) g_string_append_printf(s, " %s=%s", rname[k], rh[k] ? "yes" : "NO");
    g_string_append(s, "\n");
    qemu_plugin_outs(s->str);
    g_string_free(s, TRUE);
    g_array_free(regs, TRUE);
}

/* ---- tick ---- */
static void tick_cb(unsigned int vcpu, void *ud)
{
    char a[32], b[32], c[32];
    qemu_plugin_u64_set(e_tick, vcpu, 0);
    fmtreg(a, sizeof a, R_PC); fmtreg(b, sizeof b, R_R24); fmtreg(c, sizeof c, R_MSR);
    g_autofree char *o = g_strdup_printf("[TICK] ic=%" PRIu64 " t_us=%" PRId64 " tb=%08" PRIx64 " %s %s %s\n",
                                         ic(vcpu), now_us(), (uint64_t)(uintptr_t)ud, a, b, c);
    qemu_plugin_outs(o);
}

/* ---- first execution of 1 MiB buckets ---- */
static void first_cb(unsigned int vcpu, void *ud)
{
    uint64_t va = (uint64_t)(uintptr_t)ud;
    qemu_plugin_u64 e = { sb, offsetof(VCPU, first) + (va >> 20) * 8 };
    qemu_plugin_u64_set(e, vcpu, 1);
    char a[32], b[32];
    fmtreg(a, sizeof a, R_MSR); fmtreg(b, sizeof b, R_R24);
    g_autofree char *o = g_strdup_printf("[FIRSTBKT] bkt=%03" PRIx64 "xxxxx ic=%" PRIu64 " t_us=%" PRId64 " pc=%08" PRIx64 " %s %s\n",
                                         va >> 20, ic(vcpu), now_us(), va, a, b);
    qemu_plugin_outs(o);
}

/* ---- selected PCs ---- */
typedef struct { uint32_t pc; const char *name; uint64_t hits, first_ic, last_ic; } PCW;
static PCW pcw[] = {
    {0x6806e8c0,"kcall0"},{0x6806e8c4,"kcall1"},{0x6806e8c8,"kcall2"},{0x6806e8cc,"kcall3"},
    {0x6806e8d0,"kcall4"},{0x6806e8d4,"kcall5"},{0x6806e8d8,"kcall6"},{0x6806e8dc,"kcall7"},
    {0x6806e8e0,"kcall8"},{0x6806e8e4,"kcall9"},{0x6806e8e8,"kcall10"},{0x6806e8ec,"kcall11"},
    /* e8f8 is the ROM's own second slot-13 word (main reads 6806e8f8 there for KCall slot 13),
     * not a "KCall 14" entry: label it by address so no reader infers a slot from the offset. */
    {0x6806e8f0,"kcall12"},{0x6806e8f4,"kcall13"},{0x6806e8f8,"slot13-word2-e8f8"},{0x6806e8fc,"kcall15-slot15"},
    {0x6806d440,"emu-exception-handler"},{0x6806e300,"alloc-decision"},{0x6806e304,"alloc-try"},
    {0x6806e328,"alloc-store"},{0x6806e474,"release-store"},{0x6806e408,"frame-code-check"},
    {0x68061414,"dr-stw-r4-0(r16)"},{0x680662a8,"dr-stw-r4-0(r27)"},{0x680662c8,"dr-sth-r4-0(r27)"},
    {0x00f15908,"nk-retry-lhz"},{0x00f15eb8,"nk-retry-stw"},{0x00f24524,"nk-rfi"},
    {0x00f246e4,"nk-cb-store"},{0x00f1d470,"nk-swreq-id"},{0x00f1d480,"nk-swreq-flag"},
    /* Relocated v02.28 NanoKernel idle task executes `twui r31, 5` (0x0fff0005, kcPowerDispatch)
     * inline at 0x00f24fec rather than through the 68k-arena slot-5 word 0x6806e8d4 (#2948).
     * Watching only 0x6806e8d4 reported 0 on QEMU even when QEMU ran 14-18 early-boot calls before
     * Apple Core99Plugin attached on /uni-n@f8000000 and routed later idle naps through sc #46.
     * Bounded to exact v02.28: `twui r31, 5` traps unconditionally, so PC hits match slot-5 traps;
     * counts still are NOT comparable with main after extension load. */
    {0x00f24fec,"nk-idle-kcall5"},
};
#define NPCW (sizeof pcw / sizeof pcw[0])
static int alloc_log_max = 200000, alloc_logged, alloc_cap_warned;
static uint64_t depth_hist[33], max_depth, max_depth_ic;
static uint32_t last_exc_type, last_exc_from, last_exc_to, last_exc_r24; static uint64_t last_exc_ic;

static void pc_cb(unsigned int vcpu, void *ud)
{
    PCW *w = ud; uint64_t i = ic(vcpu);
    if (!w->hits) {
        w->first_ic = i;
        char a[32], b[32], c[32];
        fmtreg(a, sizeof a, R_R24); fmtreg(b, sizeof b, R_MSR); fmtreg(c, sizeof c, R_R1);
        g_autofree char *o = g_strdup_printf("[PCFIRST] %s pc=%08x ic=%" PRIu64 " t_us=%" PRId64 " %s %s %s\n",
                                             w->name, w->pc, i, now_us(), a, b, c);
        qemu_plugin_outs(o);
    }
    w->hits++; w->last_ic = i;
    /* Depth accounting runs on EVERY allocation, before and after the line cap: on a runaway run
     * (the case this exists for) a capped histogram would freeze max depth silently. Only the
     * per-event [ALLOC]/[REL]/[SLOT15] lines stop at the cap, and [FINAL] says so. */
    if (w->pc == 0x6806e328) {
        uint32_t r7a = 0;
        if (rd(R_R7, &r7a)) {
            int d = __builtin_popcount(r7a);
            depth_hist[d]++;
            if ((uint64_t)d > max_depth) { max_depth = d; max_depth_ic = i; }
        }
    }
    if ((w->pc == 0x6806e328 || w->pc == 0x6806e474 || w->pc == 0x6806e8fc) && alloc_logged >= alloc_log_max &&
        !alloc_cap_warned) {
        alloc_cap_warned = 1;
        g_autofree char *o = g_strdup_printf("[LADDER] WARN alloc log cap %d reached at ic=%" PRIu64
                                             "; [ALLOC]/[REL]/[SLOT15] lines stop, [DEPTH] keeps counting\n",
                                             alloc_log_max, i);
        qemu_plugin_outs(o);
    }
    if ((w->pc == 0x6806e328 || w->pc == 0x6806e474 || w->pc == 0x6806e8fc) && alloc_logged < alloc_log_max) {
        uint32_t r7 = 0, r3 = 0, r24 = 0, r1 = 0, r31 = 0;
        int k7 = rd(R_R7, &r7), k3 = rd(R_R3, &r3), k24 = rd(R_R24, &r24), k1 = rd(R_R1, &r1), k31 = rd(R_R31, &r31);
        int depth = k7 ? __builtin_popcount(r7) : -1;
        alloc_logged++;
        g_autofree char *o = g_strdup_printf(
            "[%s] ic=%" PRIu64 " inuse_new=%s%08x depth=%d bit=%s%08x r24=%s%08x r1=%s%08x r31=%s%08x "
            "lastexc=t%u:%08x->%08x r24@exc=%08x exc_ic=%" PRIu64 "\n",
            w->pc == 0x6806e328 ? "ALLOC" : (w->pc == 0x6806e474 ? "REL" : "SLOT15"), i,
            k7 ? "" : "UNK", r7, depth, k3 ? "" : "UNK", r3, k24 ? "" : "UNK", r24, k1 ? "" : "UNK", r1,
            k31 ? "" : "UNK", r31, last_exc_type, last_exc_from, last_exc_to, last_exc_r24, last_exc_ic);
        qemu_plugin_outs(o);
    }
}

/* ---- low-memory store watch (68k globals) ---- */
typedef struct { uint32_t ea; const char *name; uint64_t n; uint64_t first_ic; uint32_t first_val, last_val, first_pc; uint64_t first_pa; uint64_t n_logged; } LMW;
static LMW lmw[] = {
    {0x0108,"MemTop"},{0x010c,"BufPtr"},{0x0114,"HeapEnd"},{0x0130,"ApplLimit"},{0x016a,"Ticks"},
    {0x01d8,"SCCRd?"},{0x0210,"BootDrive(w)"},{0x020c,"Time"},{0x028e,"ROM85(w)"},{0x02a6,"SysZone"},
    {0x02aa,"ApplZone"},{0x02ae,"ROMBase"},{0x02b6,"ExpandMem"},{0x031a,"Lo3Bytes"},{0x0824,"ScrnBase"},
    {0x08a4,"MainDevice"},{0x08a8,"DeviceList"},{0x0a02,"OneOne"},{0x0af0,"DSErrCode"},
    {0x0cc8,"TheGDevice"},{0x0cb0,"?0cb0"},{0x0dd0,"?0dd0"},{0x011c,"UTableBase"},{0x01d2,"UnitNtryCnt(w)"},
    {0x0904,"CurrentA5"},{0x0910,"CurApName"},{0x0a50,"TopMapHndl"},{0x0a54,"SysMapHndl"},{0x0aa0,"?0aa0"},
    {0x0028,"vec-LineA?"},{0x002c,"vec-LineF"},{0x0008,"vec-BusErr"},{0x000c,"vec-AddrErr"},{0x0010,"vec-Illegal"},
    {0x0064,"vec-L1auto"},{0x0068,"vec-L2auto"},{0x0070,"vec-L4auto"},{0x0400,"TrapTable0"},
};
#define NLMW (sizeof lmw / sizeof lmw[0])
static uint64_t lm_log_cap_per = 40;

static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *ud)
{
    if (vaddr >= 0x1000) return;
    unsigned sz = 1u << qemu_plugin_mem_size_shift(info);
    for (unsigned k = 0; k < NLMW; k++) {
        LMW *w = &lmw[k];
        if (vaddr + sz <= w->ea || vaddr > w->ea) continue;  /* store covers w->ea byte */
        qemu_plugin_mem_value mv = qemu_plugin_mem_get_value(info);
        uint64_t v = 0;
        switch (mv.type) {
        case QEMU_PLUGIN_MEM_VALUE_U8: v = mv.data.u8; break;
        case QEMU_PLUGIN_MEM_VALUE_U16: v = mv.data.u16; break;
        case QEMU_PLUGIN_MEM_VALUE_U32: v = mv.data.u32; break;
        case QEMU_PLUGIN_MEM_VALUE_U64: v = mv.data.u64; break;
        default: v = 0xdeadbeefULL; break;
        }
        struct qemu_plugin_hwaddr *h = qemu_plugin_get_hwaddr(info, vaddr);
        uint64_t pa = h ? qemu_plugin_hwaddr_phys_addr(h) : ~0ULL;
        uint64_t i = ic(vcpu);
        uint32_t pc = (uint32_t)(uintptr_t)ud;
        if (!w->n) { w->first_ic = i; w->first_val = (uint32_t)v; w->first_pc = pc; w->first_pa = pa; }
        w->n++; w->last_val = (uint32_t)v;
        if (w->n_logged < lm_log_cap_per && w->ea != 0x016a) {
            w->n_logged++;
            g_autofree char *o = g_strdup_printf("[LM] %s ea=%04x st_ea=%04" PRIx64 " sz=%u val=%0*" PRIx64 " pa=%08" PRIx64 " pc=%08x ic=%" PRIu64 " t_us=%" PRId64 " n=%" PRIu64 "\n",
                                                 w->name, w->ea, vaddr, sz, sz * 2, v, pa, pc, i, now_us(), w->n);
            qemu_plugin_outs(o);
        } else if (w->ea == 0x016a && (w->n <= 5 || (w->n % 600) == 0)) {
            g_autofree char *o = g_strdup_printf("[LM] Ticks st_ea=%04" PRIx64 " sz=%u val=%" PRIx64 " pa=%08" PRIx64 " pc=%08x ic=%" PRIu64 " t_us=%" PRId64 " n=%" PRIu64 "\n",
                                                 vaddr, sz, v, pa, pc, i, now_us(), w->n);
            qemu_plugin_outs(o);
        }
    }
}

/* ---- 68k ROM code-byte reads by the DR (first read of selected opcode addresses) ---- */
typedef struct { uint32_t ea; uint64_t n, first_ic, first_t; uint32_t first_pc; } RRW;
static RRW rrw[] = {
    {0xffc001fe},{0xffc00204},{0xffc00268},{0xffc0027a},{0xffc00280},{0xffc002a2},{0xffc002c6},{0xffc002ca},
    {0xffc002d0},{0xffc002e2},{0xffc002f2},{0xffc00300},{0xffc00304},{0xffc0030a},{0xffc0030e},{0xffc00314},
    {0xffc0032e},{0xffc00334},{0xffc0033a},{0xffc0033e},{0xffc00344},{0xffc0034a},{0xffc0034e},{0xffc00354},
    {0xffc0035a},{0xffc00366},{0xffc01910},{0xffc0082e},{0xffc07ce2},{0xffc2e200},{0xffc2b69c},{0xffc009c4},
    {0xffc039bc},{0xffc52f8a},{0xffc70322},{0xffc03600},
};
#define NRRW (sizeof rrw / sizeof rrw[0])
static void rd_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *ud)
{
    if ((vaddr & 0xfff00000ULL) != 0xffc00000ULL) return;
    for (unsigned k = 0; k < NRRW; k++) {
        if (rrw[k].ea != (uint32_t)vaddr) continue;
        RRW *w = &rrw[k]; uint64_t i = ic(vcpu);
        if (!w->n) {
            w->first_ic = i; w->first_t = now_us(); w->first_pc = (uint32_t)(uintptr_t)ud;
            g_autofree char *o = g_strdup_printf("[ROMRD] ea=%08x ic=%" PRIu64 " t_us=%" PRId64 " pc=%08x\n", w->ea, i, (int64_t)w->first_t, w->first_pc);
            qemu_plugin_outs(o);
        }
        w->n++;
    }
}

/* ---- exceptions / interrupts ---- */
typedef struct { uint64_t count, first_ic, last_ic; uint32_t first_r24, first_dar, first_srr1; } CEN;
static GHashTable *census;   /* key: g_strdup "bkt type to from" */
static uint64_t exc_total[8];
static int emu_started;

static int routine(uint32_t type, uint32_t from, uint32_t to)
{
    uint32_t v = to & 0xffff;
    if (type == QEMU_PLUGIN_DISCON_INTERRUPT) return 1;           /* async: DEC/EXT */
    if (v == 0x0700 && from >= 0x6806e8c0 && from <= 0x6806e8f8) return 1; /* KCall twi words e8c0..e8f8 (not slot 15) */
    if (v == 0x0c00) return 1;                                     /* sc */
    if (v == 0x0500 || v == 0x0900) return 1;                      /* ext/dec (QEMU ppc reports as type 2) */
    if (v == 0x0800 || v == 0x0f20) return 1;                      /* FP / AltiVec unavailable (lazy) */
    return 0;
}

static void discon_cb(qemu_plugin_id_t id, unsigned int vcpu, enum qemu_plugin_discon_type type,
                      uint64_t from_pc, uint64_t to_pc)
{
    uint64_t i = ic(vcpu);
    uint32_t r24 = 0, dar = 0, srr1 = 0, dsisr = 0, srr0 = 0;
    int k24 = rd(R_R24, &r24), kd = rd(R_DAR, &dar), ks = rd(R_SRR1, &srr1), kds = rd(R_DSISR, &dsisr), ks0 = rd(R_SRR0, &srr0);
    exc_total[type & 7]++;
    last_exc_type = type; last_exc_from = from_pc; last_exc_to = to_pc; last_exc_r24 = r24; last_exc_ic = i;
    char key[64];
    snprintf(key, sizeof key, "%" PRIu64 " %u %08x %08x", i / CENSUS_BKT, (unsigned)type, (uint32_t)to_pc, (uint32_t)from_pc);
    CEN *c = g_hash_table_lookup(census, key);
    if (!c) { c = g_new0(CEN, 1); c->first_ic = i; c->first_r24 = k24 ? r24 : 0xffffffff; c->first_dar = kd ? dar : 0xffffffff; c->first_srr1 = ks ? srr1 : 0xffffffff; g_hash_table_insert(census, g_strdup(key), c); }
    c->count++; c->last_ic = i;
    int log = 0;
    if (emu_started && exc_logged_first < exc_log_first) { exc_logged_first++; log = 1; }
    else if (!routine(type, from_pc, to_pc) && exc_logged_unusual < exc_log_unusual_max) { exc_logged_unusual++; log = 2; }
    if (log) {
        g_autofree char *o = g_strdup_printf("[EXC%s] ic=%" PRIu64 " t_us=%" PRId64 " type=%u from=%08" PRIx64 " to=%08" PRIx64
                                             " srr0=%s%08x srr1=%s%08x dar=%s%08x dsisr=%s%08x r24=%s%08x\n",
                                             log == 1 ? "" : "-U", i, now_us(), (unsigned)type, from_pc, to_pc,
                                             ks0 ? "" : "UNK", srr0, ks ? "" : "UNK", srr1, kd ? "" : "UNK", dar,
                                             kds ? "" : "UNK", dsisr, k24 ? "" : "UNK", r24);
        qemu_plugin_outs(o);
    }
}

/* ---- translation ---- */
static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    size_t n = qemu_plugin_tb_n_insns(tb);
    uint64_t tbva = qemu_plugin_tb_vaddr(tb);
    qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64, e_tick, n);
    qemu_plugin_register_vcpu_tb_exec_cond_cb(tb, tick_cb, QEMU_PLUGIN_CB_R_REGS, QEMU_PLUGIN_COND_GE, e_tick, TICK, (void *)(uintptr_t)tbva);
    qemu_plugin_u64 fe = { sb, offsetof(VCPU, first) + ((tbva & 0xffffffffULL) >> 20) * 8 };
    qemu_plugin_register_vcpu_tb_exec_cond_cb(tb, first_cb, QEMU_PLUGIN_CB_R_REGS, QEMU_PLUGIN_COND_EQ, fe, 0, (void *)(uintptr_t)(tbva & 0xffffffffULL));
    if ((tbva >> 20) == 0x680) emu_started = 1; /* translation seen; logging gate only */
    for (size_t k = 0; k < n; k++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, k);
        uint64_t va = qemu_plugin_insn_vaddr(insn) & 0xffffffffULL;
        qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn, QEMU_PLUGIN_INLINE_ADD_U64, e_icount, 1);
        for (unsigned j = 0; j < NPCW; j++)
            if (pcw[j].pc == va)
                qemu_plugin_register_vcpu_insn_exec_cb(insn, pc_cb, QEMU_PLUGIN_CB_R_REGS, &pcw[j]);
        qemu_plugin_register_vcpu_mem_cb(insn, mem_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_W, (void *)(uintptr_t)va);
        if ((va >> 20) == 0x680)
            qemu_plugin_register_vcpu_mem_cb(insn, rd_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_R, (void *)(uintptr_t)va);
    }
}

static void at_exit(qemu_plugin_id_t id, void *p)
{
    GString *s = g_string_new("");
    g_string_append_printf(s, "[FINAL] ic=%" PRIu64 " t_us=%" PRId64 " reg_fail=%" PRIu64 " exc_type1(int)=%" PRIu64 " exc_type2(exc)=%" PRIu64 " exc_type4(host)=%" PRIu64
                           " exc_logged_first=%d exc_logged_unusual=%d(cap %d) alloc_logged=%d(cap %d) caps_hit=%s%s%s\n",
                           qemu_plugin_u64_sum(e_icount), now_us(), reg_fail, exc_total[1], exc_total[2], exc_total[4],
                           exc_logged_first, exc_logged_unusual, exc_log_unusual_max, alloc_logged, alloc_log_max,
                           exc_logged_unusual >= exc_log_unusual_max ? "exc_unusual," : "",
                           alloc_logged >= alloc_log_max ? "alloc," : "",
                           exc_logged_unusual < exc_log_unusual_max && alloc_logged < alloc_log_max ? "none" : "");
    for (unsigned j = 0; j < NPCW; j++)
        g_string_append_printf(s, "[PCSUM] %s pc=%08x hits=%" PRIu64 " first_ic=%" PRIu64 " last_ic=%" PRIu64 "\n",
                               pcw[j].name, pcw[j].pc, pcw[j].hits, pcw[j].first_ic, pcw[j].last_ic);
    g_string_append_printf(s, "[DEPTH] max=%" PRIu64 " at_ic=%" PRIu64 " hist(after-alloc popcount):", max_depth, max_depth_ic);
    for (int d = 0; d <= 32; d++) if (depth_hist[d]) g_string_append_printf(s, " d%d=%" PRIu64, d, depth_hist[d]);
    g_string_append(s, "\n");
    for (unsigned k = 0; k < NLMW; k++)
        g_string_append_printf(s, "[LMSUM] %s ea=%04x n=%" PRIu64 " first_ic=%" PRIu64 " first_val=%08x first_pc=%08x first_pa=%08" PRIx64 " last_val=%08x\n",
                               lmw[k].name, lmw[k].ea, lmw[k].n, lmw[k].first_ic, lmw[k].first_val, lmw[k].first_pc, lmw[k].first_pa, lmw[k].last_val);
    for (unsigned k = 0; k < NRRW; k++)
        g_string_append_printf(s, "[ROMRDSUM] ea=%08x n=%" PRIu64 " first_ic=%" PRIu64 " first_pc=%08x\n", rrw[k].ea, rrw[k].n, rrw[k].first_ic, rrw[k].first_pc);
    GHashTableIter it; gpointer kk, vv;
    g_hash_table_iter_init(&it, census);
    while (g_hash_table_iter_next(&it, &kk, &vv)) {
        CEN *c = vv;
        g_string_append_printf(s, "[CENSUS] %s count=%" PRIu64 " first_ic=%" PRIu64 " last_ic=%" PRIu64 " first_r24=%08x first_dar=%08x first_srr1=%08x\n",
                               (char *)kk, c->count, c->first_ic, c->last_ic, c->first_r24, c->first_dar, c->first_srr1);
    }
    qemu_plugin_outs(s->str);
    g_string_free(s, TRUE);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    if (info->system_emulation && info->system.max_vcpus != 1) {
        qemu_plugin_outs("[LADDER] refuse: requires exactly one vCPU\n");
        return -1;
    }
    for (int i = 0; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "tick=")) TICK = g_ascii_strtoull(argv[i] + 5, NULL, 0);
        else if (g_str_has_prefix(argv[i], "excfirst=")) exc_log_first = atoi(argv[i] + 9);
        else { fprintf(stderr, "unknown arg %s\n", argv[i]); return -1; }
    }
    sb = qemu_plugin_scoreboard_new(sizeof(VCPU));
    e_icount = (qemu_plugin_u64){ sb, offsetof(VCPU, icount) };
    e_tick = (qemu_plugin_u64){ sb, offsetof(VCPU, since_tick) };
    rbuf = g_byte_array_new();
    census = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_ALL, discon_cb);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    g_autofree char *o = g_strdup_printf("[LADDER] install tick=%" PRIu64 " census_bkt=%" PRIu64 " npc=%zu nlm=%zu\n", TICK, CENSUS_BKT, NPCW, NLMW);
    qemu_plugin_outs(o);
    return 0;
}
