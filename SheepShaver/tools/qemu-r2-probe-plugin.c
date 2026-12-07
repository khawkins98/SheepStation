/*
 *  Operation NewSheep diagnostic tooling.
 *  qemu-r2-probe-plugin.c — read r2 (TOC) when execution hits a target PC.
 *
 *  WHY: The CFM connection-list root is at *(*(TOC-0xb4) + 0x24).  TOC is
 *  the PPC r2 value at any ROM CFM function.  This plugin captures r2 the
 *  first time QEMU executes a block starting at `pc=0xADDR` (which must be a
 *  block-entry PC, not a mid-block instruction).
 *
 *  ARGS:
 *    pc=0xADDR   — target block-entry PC to probe (required)
 *    once=1      — stop after the first hit (default 1); once=0 = log every hit
 *
 *  OUTPUT:
 *    [R2PROBE] pc=0xPPPP r2=0xRRRR  (one line per hit)
 *
 *  BUILD:
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-r2-probe-plugin.c \
 *       $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-r2-probe-plugin.so
 *
 *  LOAD:
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r2-probe-plugin.so,pc=0xffcd4144 -d plugin" ...
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

static uint64_t g_target_pc = 0;
static int      g_once = 1;
static int      g_fired = 0;

/* r2 register handle (resolved lazily in vCPU context) */
static struct qemu_plugin_register *g_r2  = NULL;
static struct qemu_plugin_register *g_r1  = NULL;
static int      g_regs_resolved = 0;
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
        if (d->name && strcmp(d->name, "r2") == 0) g_r2 = d->handle;
        if (d->name && strcmp(d->name, "r1") == 0) g_r1 = d->handle;
    }
    g_array_free(regs, TRUE);
}

static uint32_t read_gpr(struct qemu_plugin_register *h)
{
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

/* Instruction callback — fires at the TARGET instruction */
static void insn_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (g_once && g_fired) return;
    resolve_regs();
    uint32_t r2 = read_gpr(g_r2);
    uint32_t r1 = read_gpr(g_r1);
    char buf[120];
    snprintf(buf, sizeof(buf),
             "[R2PROBE] pc=0x%08" PRIx64 " r2=0x%08" PRIx32 " r1=0x%08" PRIx32 "\n",
             g_target_pc, r2, r1);
    qemu_plugin_outs(buf);
    g_fired = 1;
}

static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    if (g_once && g_fired) return;
    if (!g_target_pc) return;

    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        if (pc == g_target_pc) {
            qemu_plugin_register_vcpu_insn_exec_cb(insn, insn_cb,
                                                   QEMU_PLUGIN_CB_R_REGS,
                                                   NULL);
        }
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                            const qemu_info_t *info,
                                            int argc, char **argv)
{
    (void)info;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "pc=", 3) == 0)
            g_target_pc = (uint64_t)strtoull(argv[i] + 3, NULL, 0);
        else if (strncmp(argv[i], "once=", 5) == 0)
            g_once = (int)strtol(argv[i] + 5, NULL, 0);
    }
    char buf[120];
    snprintf(buf, sizeof(buf),
             "[R2PROBE] install: target_pc=0x%08" PRIx64 " once=%d\n",
             g_target_pc, g_once);
    qemu_plugin_outs(buf);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    return 0;
}
