/*
 * Operation NewSheep diagnostic tooling.
 * qemu-gsl-order-plugin.c -- ordered GetSharedLibrary oracle trace.
 *
 * WHY: SheepShaver's NS_M18_GSL_CENSUS proves which by-name CFM libraries were
 * requested and what each call returned, but an aggregate cannot identify the
 * first missing/different call in another machine's boot. This non-stopping QEMU
 * twin records the same portable semantic tuple in execution order:
 *
 *   {Pascal library name, caller LR, architecture, load flags, OSErr}
 *
 * The entry and result PCs are shared 9.0.1-ROM instructions. QEMU maps them at
 * 0xffcdf890 / 0xffcdf964; SheepShaver maps them at 0x500df890 / 0x500df964.
 * The result PC is deliberately the instruction immediately after the resolver's
 * `bl`. The convergent epilogue at +0x4 is mid-block on the successful path and
 * produced a proven false zero in the original Sheep census.
 *
 * Register handles are resolved in QEMU's vCPU-init callback, as required by
 * qemu_plugin_get_registers(). qemu_plugin_read_memory_vaddr() reads
 * only the entry's established Str63 input; this plugin never writes guest state
 * and never stops or single-steps the VM. A bounded LIFO attributes recursive
 * calls. Overflow consumes the newest returns explicitly so an older result is
 * never silently assigned to the wrong library.
 *
 * BUILD (QEMU 11 plugin headers; macOS):
 *   cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *     -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *     SheepShaver/tools/qemu-gsl-order-plugin.c \
 *     $(pkg-config --libs glib-2.0) -o /tmp/qemu-gsl-order-plugin.so
 *
 * RUN (use --quit so QEMU executes the atexit summary):
 *   QEMU_EXTRA_ARGS="-plugin /tmp/qemu-gsl-order-plugin.so -d plugin" \
 *     SheepShaver/tools/qemu-rig.sh --quit --timeout 60
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { PENDING_MAX = 16 };
static const uint64_t ENTRY_PC = 0xffcdf890u;
static const uint64_t RESULT_PC = 0xffcdf964u;
static const uint64_t EARLY_RESULT_PC = 0xffcdf968u;

typedef struct {
    uint64_t seq;
    char name[64];
    uint32_t lr;
    uint32_t arch;
    uint32_t flags;
} pending_t;

static pending_t g_pending[PENDING_MAX];
static unsigned g_pending_n;
static unsigned g_overflow_depth;
static uint64_t g_calls;
static uint64_t g_results;
static uint64_t g_result_lost;
static uint64_t g_name_read_fail;
static uint64_t g_reg_read_fail;
static unsigned g_skip_success_epilogue;
static unsigned g_vcpu_init_count;
static unsigned g_regs_found;

static struct qemu_plugin_register *g_r3;
static struct qemu_plugin_register *g_r4;
static struct qemu_plugin_register *g_r5;
static struct qemu_plugin_register *g_lr;
static GByteArray *g_regbuf;
static GByteArray *g_membuf;

static void vcpu_init_cb(qemu_plugin_id_t id, unsigned int vcpu)
{
    (void)id; (void)vcpu;
    g_vcpu_init_count++;
    /* This mac99 oracle is single-vCPU. Keep the first vCPU's handles and make
     * any unexpected second vCPU an explicit invalidating summary condition. */
    if (g_vcpu_init_count != 1) return;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        /* PPC exposes some names in two feature groups. The second lr handle is
         * a measured zero-valued shadow (see qemu-lr-probe-plugin.c); retaining
         * the first match is therefore part of the observer's correctness, not
         * merely an optimization. */
        if (!strcmp(d->name, "r3") && !g_r3) g_r3 = d->handle;
        else if (!strcmp(d->name, "r4") && !g_r4) g_r4 = d->handle;
        else if (!strcmp(d->name, "r5") && !g_r5) g_r5 = d->handle;
        else if (!strcmp(d->name, "lr") && !g_lr) g_lr = d->handle;
    }
    g_array_free(regs, TRUE);
    g_regs_found = !!g_r3 + !!g_r4 + !!g_r5 + !!g_lr;
}

static uint32_t read_reg32(struct qemu_plugin_register *h)
{
    if (!h) { g_reg_read_fail++; return 0; }
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf) || g_regbuf->len < 4) {
        g_reg_read_fail++;
        return 0;
    }
    const guint8 *p = g_regbuf->data + g_regbuf->len - 4;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int read_str63(uint32_t addr, char out[64])
{
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, 64) ||
        g_membuf->len < 1) {
        strcpy(out, "<unreadable>");
        return 0;
    }
    unsigned n = g_membuf->data[0];
    if (n > 63) n = 63;
    if (g_membuf->len < n + 1) n = g_membuf->len - 1;
    for (unsigned i = 0; i < n; i++) {
        unsigned char c = g_membuf->data[i + 1];
        out[i] = c >= 32 && c < 127 ? (char)c : '.';
    }
    out[n] = 0;
    return 1;
}

static void entry_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    pending_t p;
    memset(&p, 0, sizeof(p));
    p.seq = ++g_calls;
    p.lr = read_reg32(g_lr);
    p.arch = read_reg32(g_r4);
    p.flags = read_reg32(g_r5);
    if (!read_str63(read_reg32(g_r3), p.name)) g_name_read_fail++;

    char line[256];
    snprintf(line, sizeof(line),
             "[QEMU-GSL] #%" PRIu64 " entry name=\"%s\" lr=%08x arch=%08x flags=%08x\n",
             p.seq, p.name, p.lr, p.arch, p.flags);
    qemu_plugin_outs(line);

    if (g_pending_n < PENDING_MAX) {
        g_pending[g_pending_n++] = p;
    } else {
        g_overflow_depth++;
    }
}

static void result_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (g_overflow_depth) {
        g_overflow_depth--;
        g_result_lost++;
        return;
    }
    if (!g_pending_n) {
        g_result_lost++;
        return;
    }
    pending_t p = g_pending[--g_pending_n];
    int32_t result = (int32_t)read_reg32(g_r3);
    g_results++;
    char line[192];
    snprintf(line, sizeof(line),
             "[QEMU-GSL] #%" PRIu64 " result name=\"%s\" ose=%d\n",
             p.seq, p.name, result);
    qemu_plugin_outs(line);
}

static void early_result_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    // Instruction callbacks, unlike Sheep's block-entry observer, also see the
    // successful path fall through from 0xffcdf964 into 0xffcdf968. Suppress
    // exactly that adjacent fallthrough; an early-reject branch reaches +0x968
    // without the +0x964 callback and must consume the pending call here.
    if (g_skip_success_epilogue) {
        g_skip_success_epilogue--;
        return;
    }
    result_cb(vcpu, udata);
}

static void success_result_cb(unsigned int vcpu, void *udata)
{
    result_cb(vcpu, udata);
    g_skip_success_epilogue++;
}

static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        if (pc == ENTRY_PC)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, entry_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        else if (pc == RESULT_PC)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, success_result_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        else if (pc == EARLY_RESULT_PC)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, early_result_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
    }
}

static void atexit_cb(qemu_plugin_id_t id, void *udata)
{
    (void)id; (void)udata;
    char line[256];
    snprintf(line, sizeof(line),
             "[QEMU-GSL-END] calls=%" PRIu64 " results=%" PRIu64
             " pending=%u overflow_pending=%u result_lost=%" PRIu64
             " name_read_fail=%" PRIu64 " reg_read_fail=%" PRIu64
             " vcpus=%u regs=%u/4 epilogue_skip=%u%s\n",
             g_calls, g_results, g_pending_n, g_overflow_depth,
             g_result_lost, g_name_read_fail, g_reg_read_fail,
             g_vcpu_init_count, g_regs_found, g_skip_success_epilogue,
             g_calls ? "" : " CENSUS NEVER FIRED");
    qemu_plugin_outs(line);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                            const qemu_info_t *info,
                                            int argc, char **argv)
{
    (void)info; (void)argc; (void)argv;
    qemu_plugin_outs("[QEMU-GSL] install entry=0xffcdf890 result=0xffcdf964 early-result=0xffcdf968\n");
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init_cb);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    qemu_plugin_register_atexit_cb(id, atexit_cb, NULL);
    return 0;
}
