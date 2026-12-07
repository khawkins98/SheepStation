/*
 *  Operation NewSheep diagnostic tooling.
 *  qemu-lr-probe-plugin.c — capture LR (+ r2/r1) when execution hits target PCs.
 *
 *  WHY: The CFM 68k module is entirely runtime-dispatched; static analysis finds
 *  0 callers.  LR at entry to key CFM functions names the actual runtime invoker.
 *  Also used to identify RegisterFragment (the node-writer) by watching fragment
 *  node name writes and correlating with the calling PC.
 *
 *  ARGS:
 *    pc=0xADDR[,0xADDR...]  — up to 8 target block-entry PCs (required)
 *    once=1                 — stop each target after first hit (default 1)
 *                             once=0 = log every hit at every target
 *    when_r24=0xADDR        — log only when r24 equals this value (optional)
 *    regs=lr,r2,r1          — comma-list of registers to read (default: lr,r1,r2)
 *                             any subset of: lr ctr r0..r31
 *                             NOTE: QEMU splits plugin opts on commas, so
 *                             "regs=lr,r2,r1" often arrives as argv tokens
 *                             {"regs=lr","r2","r1"}. This plugin accepts BOTH
 *                             forms (single regs= list + split bare tokens).
 *    mem_reg=rN             — append a bounded raw byte dump relative to rN
 *    mem_off=OFFSET         — signed byte offset from mem_reg (default 0)
 *    mem_len=N              — byte count, 1..512 (enables the dump)
 *
 *  OUTPUT (one line per hit):
 *    [LRPROBE] pc=0xPPPP lr=0xLLLL r2=0xRRRR r1=0xSSSS
 *
 *  BUILD:
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I"$(brew --prefix qemu)/include" $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-lr-probe-plugin.c \
 *       $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-lr-probe-plugin.so
 *
 *  LOAD:
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-lr-probe-plugin.so,\
 *      pc=0xffcdcbb4,once=0,reg=lr,reg=r5,str_reg=r5,str_mode=c -d plugin" ...
 *
 *  NOTE: pc= must be a block-entry address — mid-block instructions are not
 *  registered.  Functions that are branch targets of their callers usually are.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define MAX_TARGETS 8

/* Register slots — ordered for output */
#define REG_LR  0
#define REG_CTR 1
#define REG_R0  2
#define REG_R1  3
#define REG_R2  4
#define REG_R3  5
#define REG_R4  6
#define REG_R5  7
#define REG_R6  8
#define REG_R7  9
#define REG_R8  10
#define REG_R9  11
#define REG_R10 12
#define REG_R11 13
#define REG_R12 14
#define REG_R13 15
#define REG_R14 16
#define REG_R15 17
#define REG_R16 18
#define REG_R17 19
#define REG_R18 20
#define REG_R19 21
#define REG_R20 22
#define REG_R21 23
#define REG_R22 24
#define REG_R23 25
#define REG_R24 26
#define REG_R25 27
#define REG_R26 28
#define REG_R27 29
#define REG_R28 30
#define REG_R29 31
#define REG_R30 32
#define REG_R31 33
#define REG_COUNT 34

static const char *REG_NAMES[REG_COUNT] = {
    "lr", "ctr", "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "r16", "r17",
    "r18", "r19", "r20", "r21", "r22", "r23", "r24", "r25", "r26", "r27",
    "r28", "r29", "r30", "r31"
};

static uint64_t g_targets[MAX_TARGETS];
static int      g_n_targets = 0;
static int      g_once = 1;
static int      g_fired[MAX_TARGETS];   /* per-target hit count */
static int      g_list_regs = 0;
static uint32_t g_when_r24 = 0;
static int      g_has_when_r24 = 0;
static int      g_str_reg = -1;         /* optional string decode source register */
static size_t   g_str_len = 64;         /* max decoded chars */
static int      g_str_pascal = 1;       /* 1=Pascal, 0=C-string */
static int      g_scan_reg = -1;        /* optional pointer-scan base register */
static int      g_scan_words = 16;      /* how many 32-bit words to scan at base */
static int      g_mem_reg = -1;         /* optional bounded raw memory dump base */
static int32_t  g_mem_off = 0;
static size_t   g_mem_len = 0;

/* Which registers to read (bitmask over REG_COUNT slots) */
static uint64_t g_reg_mask = (1ull << REG_LR) | (1ull << REG_R1) | (1ull << REG_R2);

static struct qemu_plugin_register *g_reg_handles[REG_COUNT];
static int      g_regs_resolved = 0;
static GByteArray *g_regbuf = NULL;
static GByteArray *g_membuf = NULL;

static int reg_slot_from_name(const char *name)
{
    for (int r = 0; r < REG_COUNT; r++) {
        if (strcmp(name, REG_NAMES[r]) == 0)
            return r;
    }
    return -1;
}

/* Add one register name token to g_reg_mask.
 * Tolerates QEMU's split/comma/backslash quirks:
 *   "r2", "r2\\", " r2 " all map to r2.
 */
static void add_reg_name_token(const char *tok)
{
    if (!tok || !*tok) return;
    char tmp[64];
    size_t n = strlen(tok);
    if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
    memcpy(tmp, tok, n);
    tmp[n] = '\0';
    /* trim leading spaces */
    char *p = tmp;
    while (*p == ' ' || *p == '\t') p++;
    /* trim trailing spaces/backslashes */
    size_t m = strlen(p);
    while (m > 0 && (p[m - 1] == ' ' || p[m - 1] == '\t' || p[m - 1] == '\\')) {
        p[m - 1] = '\0';
        m--;
    }
    if (!*p) return;
    int slot = reg_slot_from_name(p);
    if (slot >= 0)
        g_reg_mask |= (1ull << slot);
}

static void resolve_regs(void)
{
    if (g_regs_resolved) return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    if (g_list_regs)
        qemu_plugin_outs("[LRPROBE] available regs (vcpu context):\n");
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        if (g_list_regs) {
            char b[128];
            snprintf(b, sizeof(b), "[LRPROBE]   %s\n", d->name);
            qemu_plugin_outs(b);
        }
        for (int r = 0; r < REG_COUNT; r++) {
            // QEMU exposes some registers (lr/ctr observed on PPC) under TWO
            // feature-group descriptors; only the FIRST tracks the live value.
            // A last-match-wins loop silently kept the second (shadow) handle and
            // read back 0 forever. Keep the first match. (#332 milestone recon,
            // 2026-07-23: this bug made _MountVol caller-LR probes report lr=0.)
            if (strcmp(d->name, REG_NAMES[r]) == 0 && !g_reg_handles[r])
                g_reg_handles[r] = d->handle;
        }
    }
    g_array_free(regs, TRUE);
}

static uint32_t read_reg(int slot)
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

static uint32_t be32_word(const guint8 *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/* Pointer scan helper: read words from [scan_reg], treat each as candidate ptr to a
 * Pascal string, and append plausible names. Used to discover hidden name pointers in
 * opaque argument structs.
 */
static void append_pointer_scan(char *buf, int *pos, size_t cap)
{
    if (g_scan_reg < 0 || g_scan_words <= 0) return;
    if (*pos >= (int)cap - 64) return;

    uint32_t base = read_reg(g_scan_reg);
    if (!base) return;

    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0);
    size_t need = (size_t)g_scan_words * 4;
    if (!qemu_plugin_read_memory_vaddr(base, g_membuf, need)) return;
    if (g_membuf->len < 4) return;

    for (int i = 0; i < g_scan_words && *pos < (int)cap - 96; i++) {
        size_t off = (size_t)i * 4;
        if (off + 4 > g_membuf->len) break;
        uint32_t ptr = be32_word(&g_membuf->data[off]);
        if (ptr < 0x00010000u || ptr == 0xffffffffu) continue;

        GByteArray *tmp = g_byte_array_new();
        bool ok = qemu_plugin_read_memory_vaddr(ptr, tmp, 64);
        if (!ok || tmp->len < 2) { g_byte_array_free(tmp, TRUE); continue; }

        guint8 plen = tmp->data[0];
        if (plen < 3 || plen > 63 || (size_t)plen + 1 > tmp->len) {
            g_byte_array_free(tmp, TRUE);
            continue;
        }
        char s[68];
        size_t sn = 0;
        int letters = 0;
        for (guint8 j = 0; j < plen && sn < sizeof(s) - 1; j++) {
            guint8 ch = tmp->data[1 + j];
            if (ch >= 0x20 && ch < 0x7f) {
                s[sn++] = (char)ch;
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) letters++;
            } else {
                s[sn++] = '.';
            }
        }
        s[sn] = '\0';
        g_byte_array_free(tmp, TRUE);

        if (letters < 3) continue;
        *pos += snprintf(buf + *pos, cap - *pos,
                         " scan_%s[+0x%02x]=0x%08" PRIx32 "=\"%s\"",
                         REG_NAMES[g_scan_reg], i * 4, ptr, s);
    }
}

/* Optional helper: decode a string at pointer in g_str_reg and append to the log line.
 * Default mode is Pascal (len byte + chars), because CFM library names are Str63.
 */
static void append_string_field(char *buf, int *pos, size_t cap)
{
    if (g_str_reg < 0) return;
    uint32_t addr = read_reg(g_str_reg);
    if (*pos >= (int)cap - 24) return;

    if (!addr) {
        *pos += snprintf(buf + *pos, cap - *pos, " str_%s=NULL", REG_NAMES[g_str_reg]);
        return;
    }

    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0);
    size_t need = g_str_pascal ? (g_str_len + 1) : g_str_len;
    if (need < 1) need = 1;
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, need)) {
        *pos += snprintf(buf + *pos, cap - *pos, " str_%s@0x%08" PRIx32 "=<unreadable>",
                         REG_NAMES[g_str_reg], addr);
        return;
    }
    const guint8 *p = g_membuf->data;
    size_t n = g_membuf->len;
    if (!p || n == 0) {
        *pos += snprintf(buf + *pos, cap - *pos, " str_%s@0x%08" PRIx32 "=<empty>",
                         REG_NAMES[g_str_reg], addr);
        return;
    }

    char out[96];
    size_t on = 0;
    if (g_str_pascal) {
        size_t sl = p[0];
        if (sl > g_str_len) sl = g_str_len;
        if (sl + 1 > n) sl = (n > 0) ? (n - 1) : 0;
        for (size_t i = 0; i < sl && on < sizeof(out) - 1; i++) {
            guint8 ch = p[1 + i];
            out[on++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
        }
    } else {
        size_t sl = n;
        if (sl > g_str_len) sl = g_str_len;
        for (size_t i = 0; i < sl && on < sizeof(out) - 1; i++) {
            guint8 ch = p[i];
            if (ch == 0) break;
            out[on++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
        }
    }
    out[on] = '\0';
    *pos += snprintf(buf + *pos, cap - *pos, " str_%s@0x%08" PRIx32 "=\"%s\"",
                     REG_NAMES[g_str_reg], addr, out);
}

static void append_memory_dump(char *buf, int *pos, size_t cap)
{
    if (g_mem_reg < 0 || g_mem_len == 0) return;
    uint32_t base = read_reg(g_mem_reg);
    uint32_t addr = base + (uint32_t)g_mem_off;
    if (*pos >= (int)cap - 48) return;

    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, g_mem_len)) {
        *pos += snprintf(buf + *pos, cap - *pos,
                         " mem_%s%+d@0x%08" PRIx32 "=<unreadable>",
                         REG_NAMES[g_mem_reg], g_mem_off, addr);
        return;
    }

    *pos += snprintf(buf + *pos, cap - *pos,
                     " mem_%s%+d@0x%08" PRIx32 "=",
                     REG_NAMES[g_mem_reg], g_mem_off, addr);
    for (size_t i = 0; i < g_membuf->len && *pos < (int)cap - 3; i++)
        *pos += snprintf(buf + *pos, cap - *pos, "%02x", g_membuf->data[i]);
}

/* Instruction callback — udata = target index */
static void insn_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    int idx = (int)(intptr_t)udata;
    resolve_regs();
    if (g_has_when_r24 && read_reg(REG_R24) != g_when_r24) return;
    if (g_once && g_fired[idx]) return;
    g_fired[idx]++;

    char buf[2048];
    int pos = snprintf(buf, sizeof(buf),
                       "[LRPROBE] pc=0x%08" PRIx64, g_targets[idx]);
    for (int r = 0; r < REG_COUNT && pos < (int)sizeof(buf) - 20; r++) {
        if (!(g_reg_mask & (1ull << r))) continue;
        uint32_t v = read_reg(r);
        pos += snprintf(buf + pos, sizeof(buf) - pos,
                        " %s=0x%08" PRIx32, REG_NAMES[r], v);
    }
    append_string_field(buf, &pos, sizeof(buf));
    append_pointer_scan(buf, &pos, sizeof(buf));
    append_memory_dump(buf, &pos, sizeof(buf));
    pos += snprintf(buf + pos, sizeof(buf) - pos, " (hit=%d)\n", g_fired[idx]);
    qemu_plugin_outs(buf);
}

static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        for (int t = 0; t < g_n_targets; t++) {
            if (pc != g_targets[t]) continue;
            if (g_once && g_fired[t]) continue;
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, insn_cb,
                QEMU_PLUGIN_CB_R_REGS,
                (void *)(intptr_t)t);
        }
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                            const qemu_info_t *info,
                                            int argc, char **argv)
{
    (void)info;
    memset(g_reg_handles, 0, sizeof(g_reg_handles));
    memset(g_fired, 0, sizeof(g_fired));

    int got_regs_arg = 0;

    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "pc=", 3) == 0) {
            /* Support comma-separated list within one pc= arg */
            const char *p = argv[i] + 3;
            while (p && *p && g_n_targets < MAX_TARGETS) {
                g_targets[g_n_targets++] = (uint64_t)strtoull(p, NULL, 0);
                p = strchr(p, ',');
                if (p) p++;
            }
        } else if (strncmp(argv[i], "once=", 5) == 0) {
            g_once = (int)strtol(argv[i] + 5, NULL, 0);
        } else if (strncmp(argv[i], "when_r24=", 9) == 0) {
            g_when_r24 = (uint32_t)strtoul(argv[i] + 9, NULL, 0);
            g_has_when_r24 = 1;
        } else if (strncmp(argv[i], "regs=", 5) == 0) {
            /* Parse comma-separated register names.
             * Reset the mask only on the FIRST regs= token: QEMU splits
             * "regs=lr,r24,r25" into argv {"regs=lr","r24","r25"}, and the bare
             * continuation tokens are accumulated by the no-'=' branch below.
             * Resetting on every regs= made the result order-dependent and
             * silently clobbered already-accumulated tokens (#332 recon: a
             * regs=lr,r24,r25,r2 probe registered only lr). */
            if (!got_regs_arg) g_reg_mask = 0;
            got_regs_arg = 1;
            char tmp[128];
            strncpy(tmp, argv[i] + 5, sizeof(tmp) - 1);
            tmp[sizeof(tmp)-1] = '\0';
            char *tok = strtok(tmp, ",");
            while (tok) {
                add_reg_name_token(tok);
                tok = strtok(NULL, ",");
            }
        } else if (strncmp(argv[i], "reg=", 4) == 0) {
            add_reg_name_token(argv[i] + 4);
        } else if (strncmp(argv[i], "str_reg=", 8) == 0) {
            int slot = reg_slot_from_name(argv[i] + 8);
            if (slot >= 0) g_str_reg = slot;
        } else if (strncmp(argv[i], "str_len=", 8) == 0) {
            long v = strtol(argv[i] + 8, NULL, 0);
            if (v > 0 && v < 512) g_str_len = (size_t)v;
        } else if (strncmp(argv[i], "str_mode=", 9) == 0) {
            const char *m = argv[i] + 9;
            g_str_pascal = (strcmp(m, "c") == 0 || strcmp(m, "cstring") == 0) ? 0 : 1;
        } else if (strncmp(argv[i], "scan_reg=", 9) == 0) {
            int slot = reg_slot_from_name(argv[i] + 9);
            if (slot >= 0) g_scan_reg = slot;
        } else if (strncmp(argv[i], "scan_words=", 11) == 0) {
            long v = strtol(argv[i] + 11, NULL, 0);
            if (v > 0 && v <= 128) g_scan_words = (int)v;
        } else if (strncmp(argv[i], "mem_reg=", 8) == 0) {
            int slot = reg_slot_from_name(argv[i] + 8);
            if (slot >= 0) g_mem_reg = slot;
        } else if (strncmp(argv[i], "mem_off=", 8) == 0) {
            g_mem_off = (int32_t)strtol(argv[i] + 8, NULL, 0);
        } else if (strncmp(argv[i], "mem_len=", 8) == 0) {
            long v = strtol(argv[i] + 8, NULL, 0);
            if (v > 0 && v <= 512) g_mem_len = (size_t)v;
        } else if (strncmp(argv[i], "list_regs=", 10) == 0) {
            g_list_regs = (int)strtol(argv[i] + 10, NULL, 0);
        } else if (strchr(argv[i], '=') == NULL) {
            /* QEMU split-form support: regs=lr,r2,r1 may arrive as bare tokens. */
            add_reg_name_token(argv[i]);
        }
    }
    if (got_regs_arg && g_reg_mask == 0) {
        g_reg_mask = (1ull << REG_LR) | (1ull << REG_R1) | (1ull << REG_R2);
        qemu_plugin_outs("[LRPROBE] warning: no valid regs parsed; defaulting to lr,r1,r2\n");
    }

    /* Print install summary */
    char buf[256];
    int pos = snprintf(buf, sizeof(buf),
                       "[LRPROBE] install: targets=%d once=%d regs=", g_n_targets, g_once);
    int first = 1;
    for (int r = 0; r < REG_COUNT; r++) {
        if (!(g_reg_mask & (1ull << r))) continue;
        pos += snprintf(buf + pos, sizeof(buf) - pos,
                        "%s%s", first ? "" : ",", REG_NAMES[r]);
        first = 0;
    }
    pos += snprintf(buf + pos, sizeof(buf) - pos, "\n");
    qemu_plugin_outs(buf);
    if (g_has_when_r24) {
        snprintf(buf, sizeof(buf), "[LRPROBE] filter: r24=0x%08" PRIx32 "\n", g_when_r24);
        qemu_plugin_outs(buf);
    }
    if (g_str_reg >= 0) {
        snprintf(buf, sizeof(buf),
                 "[LRPROBE] string decode: reg=%s mode=%s len=%zu\n",
                 REG_NAMES[g_str_reg], g_str_pascal ? "pascal" : "c", g_str_len);
        qemu_plugin_outs(buf);
    }
    if (g_scan_reg >= 0) {
        snprintf(buf, sizeof(buf),
                 "[LRPROBE] pointer scan: base=%s words=%d (Pascal-string candidates)\n",
                 REG_NAMES[g_scan_reg], g_scan_words);
        qemu_plugin_outs(buf);
    }
    if (g_mem_reg >= 0 && g_mem_len != 0) {
        snprintf(buf, sizeof(buf),
                 "[LRPROBE] memory dump: base=%s offset=%+d len=%zu\n",
                 REG_NAMES[g_mem_reg], g_mem_off, g_mem_len);
        qemu_plugin_outs(buf);
    }

    for (int t = 0; t < g_n_targets; t++) {
        snprintf(buf, sizeof(buf),
                 "[LRPROBE]   target[%d]=0x%08" PRIx64 "\n", t, g_targets[t]);
        qemu_plugin_outs(buf);
    }
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    return 0;
}
