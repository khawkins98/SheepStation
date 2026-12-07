/* SPDX-License-Identifier: MIT
 * Inert API control. This plugin never reads/writes guest registers or memory.
 * Output is diagnostic data; external custody and independent review are required. */
#include <qemu-plugin.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
#define FIRST 0xfff00180u
#define SECOND 0xfff001c0u
typedef struct { uint64_t active; } Score;
static struct qemu_plugin_scoreboard *score;
static qemu_plugin_u64 flag;
static char run[33];
static unsigned sequence, overflow, visits;
static void emit(const char *kind, uint64_t pc, unsigned value)
{
    char line[256];
    if (sequence >= 128) { overflow = 1; return; }
    int n = snprintf(line, sizeof line,
        "[WP4-CALLBACK-ORDER] {\"run\":\"%s\",\"seq\":%u,\"kind\":\"%s\",\"pc\":\"%08" PRIx64 "\",\"value\":%u}\n",
        run, ++sequence, kind, pc, value);
    if (n < 0 || (size_t)n >= sizeof line) { overflow = 1; return; }
    qemu_plugin_outs(line);
}
/* Four low bits belong to the callback tag, not the PPC instruction address. */
static void callback(unsigned cpu, void *data)
{
    uintptr_t tag = (uintptr_t)data;
    unsigned action = (unsigned)(tag & 15u);
    uint64_t pc = (uint64_t)(tag >> 4);
    if (cpu) { emit("wrong-cpu", pc, 0); return; }
    if (action == 7) {
        ++visits;
        if (visits == 1) qemu_plugin_u64_set(flag, 0, 1);
        emit(visits == 1 ? "visit-set" : visits == 2 ? "visit-cleared" : "visit-overflow", pc, visits);
        return;
    }
    if (action == 1) qemu_plugin_u64_set(flag, 0, 1);
    if (action == 2) qemu_plugin_u64_set(flag, 0, 0);
    const char *kind = action==1 ? "set" : action==2 ? "clear" :
        action==3 ? "conditional" : action==4 ? "negative-witness" :
        action==5 ? "tb-sentinel" : action==6 ? "tb-conditional" : "sentinel";
    emit(kind, pc, 0);
}
static void insn_unconditional(struct qemu_plugin_insn *i, uint64_t pc, unsigned action)
{
    qemu_plugin_register_vcpu_insn_exec_cb(i, callback, QEMU_PLUGIN_CB_NO_REGS,
                                           (void *)(uintptr_t)((pc<<4)|action));
}
static void insn_conditional(struct qemu_plugin_insn *i, uint64_t pc, unsigned action)
{
    qemu_plugin_register_vcpu_insn_exec_cond_cb(i, callback, QEMU_PLUGIN_CB_NO_REGS,
        QEMU_PLUGIN_COND_NE, flag, 0, (void *)(uintptr_t)((pc<<4)|action));
}
static void translate(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    if (!n) return;
    uint64_t start = qemu_plugin_insn_vaddr(qemu_plugin_tb_get_insn(tb, 0));
    if (start != FIRST && start != FIRST+12 && start != SECOND) return;
    emit("translation", start, (unsigned)n);
    for (size_t i=0; i<n; ++i) {
        struct qemu_plugin_insn *insn=qemu_plugin_tb_get_insn(tb,i);
        uint8_t raw[4];
        uint64_t pc=qemu_plugin_insn_vaddr(insn);
        size_t size=qemu_plugin_insn_data(insn,raw,sizeof raw);
        uint32_t word=size==4 ? ((uint32_t)raw[0]<<24|(uint32_t)raw[1]<<16|(uint32_t)raw[2]<<8|raw[3]) : 0;
        emit("word",pc,word);
    }
    /* TB callbacks are registered before instructions. At FIRST both same-TB
     * positive and negative controls precede the unconditional sentinel. At a
     * split +12 TB the conditional proves the prior instruction's state carried. */
    qemu_plugin_register_vcpu_tb_exec_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,(void *)(uintptr_t)((start<<4)|5u));
    if (start==FIRST) {
        qemu_plugin_register_vcpu_tb_exec_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,(void *)(uintptr_t)((start<<4)|1u));
        qemu_plugin_register_vcpu_tb_exec_cond_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,QEMU_PLUGIN_COND_NE,flag,0,(void *)(uintptr_t)((start<<4)|6u));
        qemu_plugin_register_vcpu_tb_exec_cond_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,QEMU_PLUGIN_COND_NE,flag,0,(void *)(uintptr_t)((start<<4)|4u));
        /* Leave TB-set flag active: FIRST instruction must observe it. */
        qemu_plugin_register_vcpu_tb_exec_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,(void *)(uintptr_t)(start<<4));
    } else if (start==SECOND) {
        qemu_plugin_register_vcpu_tb_exec_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,(void *)(uintptr_t)((start<<4)|7u));
    } else if (start==FIRST+12) {
        qemu_plugin_register_vcpu_tb_exec_cond_cb(tb,callback,QEMU_PLUGIN_CB_NO_REGS,QEMU_PLUGIN_COND_NE,flag,0,(void *)(uintptr_t)((start<<4)|6u));
    }
    for (size_t j=0; j<n; ++j) {
        struct qemu_plugin_insn *i=qemu_plugin_tb_get_insn(tb,j);
        uint64_t pc=qemu_plugin_insn_vaddr(i);
        if(pc==FIRST) {
            /* This positive is the TB-to-instruction observation; no instruction
             * callback sets the flag before it. */
            insn_conditional(i,pc,3);insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);
        } else if(pc==FIRST+8) {
            insn_unconditional(i,pc,1);insn_conditional(i,pc,3);insn_unconditional(i,pc,0);
        } else if(pc==SECOND) {
            /* One registration on one translated instruction executes twice:
             * armed on visit one and cleared on visit two. */
            insn_conditional(i,pc,4);insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);
        } else if(pc==FIRST+4) {
            insn_conditional(i,pc,4);insn_unconditional(i,pc,0);
        } else if(pc==FIRST+12) {
            insn_conditional(i,pc,3);insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);
        }
    }
}
static void done(qemu_plugin_id_t id, void *data)
{ (void)id; (void)data; emit(overflow ? "overflow" : "end", 0, 0); }
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    if (!info->system_emulation || strcmp(info->target_name,"ppc") || info->version.cur<6 ||
        info->system.smp_vcpus!=1 || info->system.max_vcpus!=1 || sizeof(uintptr_t)<8 || argc!=1 ||
        strncmp(argv[0],"run=",4) || strlen(argv[0]+4)!=32) return 1;
    for (unsigned i=0;i<32;++i) {char c=argv[0][i+4];
        if (!((c>='0'&&c<='9')||(c>='a'&&c<='f'))) return 1;run[i]=c;}
    score=qemu_plugin_scoreboard_new(sizeof(Score)); if(!score)return 1;
    flag=(qemu_plugin_u64){score,offsetof(Score,active)};
    qemu_plugin_register_vcpu_tb_trans_cb(id,translate);
    qemu_plugin_register_atexit_cb(id,done,NULL);
    return 0;
}
