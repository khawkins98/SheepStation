/* SPDX-License-Identifier: MIT
 * Synthetic API harness. It does not run QEMU or execute guest instructions. */
#include "probe.c"
#include <assert.h>
#include <stdlib.h>
struct qemu_plugin_scoreboard { uint64_t active; };
struct hook { qemu_plugin_vcpu_udata_cb_t cb; void *data; int conditional; };
struct qemu_plugin_insn { uint64_t pc; uint32_t word; struct hook h[8]; unsigned count; };
struct qemu_plugin_tb { struct qemu_plugin_insn insn[5]; size_t n; struct hook h[8]; unsigned count; };
static qemu_plugin_vcpu_tb_trans_cb_t on_translate;
static qemu_plugin_udata_cb_t on_exit;
static void *exit_data;
void qemu_plugin_outs(const char *s) { fputs(s,stdout); }
struct qemu_plugin_scoreboard *qemu_plugin_scoreboard_new(size_t n) { return calloc(1,n); }
void qemu_plugin_u64_set(qemu_plugin_u64 e, unsigned cpu, uint64_t value) { assert(cpu==0); e.score->active=value; }
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_tb_trans_cb_t cb) { (void)id; on_translate=cb; }
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id,qemu_plugin_udata_cb_t cb,void *data) { (void)id;on_exit=cb;exit_data=data; }
size_t qemu_plugin_tb_n_insns(const struct qemu_plugin_tb *tb) { return tb->n; }
struct qemu_plugin_insn *qemu_plugin_tb_get_insn(const struct qemu_plugin_tb *tb,size_t i) { assert(i<tb->n);return (struct qemu_plugin_insn *)&tb->insn[i]; }
uint64_t qemu_plugin_insn_vaddr(const struct qemu_plugin_insn *i) { return i->pc; }
size_t qemu_plugin_insn_data(const struct qemu_plugin_insn *i,void *out,size_t n) { assert(n==4); uint8_t *b=out;b[0]=i->word>>24;b[1]=i->word>>16;b[2]=i->word>>8;b[3]=i->word;return 4; }
void qemu_plugin_register_vcpu_tb_exec_cb(struct qemu_plugin_tb *tb,qemu_plugin_vcpu_udata_cb_t cb,enum qemu_plugin_cb_flags f,void *data) { assert(f==QEMU_PLUGIN_CB_NO_REGS && tb->count<8);tb->h[tb->count++]=(struct hook){cb,data,0}; }
void qemu_plugin_register_vcpu_tb_exec_cond_cb(struct qemu_plugin_tb *tb,qemu_plugin_vcpu_udata_cb_t cb,enum qemu_plugin_cb_flags f,enum qemu_plugin_cond c,qemu_plugin_u64 e,uint64_t imm,void *data) { assert(c==QEMU_PLUGIN_COND_NE && e.score==score && imm==0);qemu_plugin_register_vcpu_tb_exec_cb(tb,cb,f,data);tb->h[tb->count-1].conditional=1; }
void qemu_plugin_register_vcpu_insn_exec_cb(struct qemu_plugin_insn *i,qemu_plugin_vcpu_udata_cb_t cb,enum qemu_plugin_cb_flags f,void *data) { assert(f==QEMU_PLUGIN_CB_NO_REGS && i->count<8);i->h[i->count++]=(struct hook){cb,data,0}; }
void qemu_plugin_register_vcpu_insn_exec_cond_cb(struct qemu_plugin_insn *i,qemu_plugin_vcpu_udata_cb_t cb,enum qemu_plugin_cb_flags f,enum qemu_plugin_cond c,qemu_plugin_u64 e,uint64_t imm,void *data) { assert(c==QEMU_PLUGIN_COND_NE && e.score==score && imm==0);qemu_plugin_register_vcpu_insn_exec_cb(i,cb,f,data);i->h[i->count-1].conditional=1; }
static void run_hooks(struct hook *h,unsigned n) { for(unsigned i=0;i<n;++i)if(!h[i].conditional || score->active)h[i].cb(0,h[i].data); }
static void execute(struct qemu_plugin_tb *tb) {run_hooks(tb->h,tb->count);for(size_t i=0;i<tb->n;++i)run_hooks(tb->insn[i].h,tb->insn[i].count);}
static void add(struct qemu_plugin_tb *tb,uint32_t pc,uint32_t word) {tb->insn[tb->n].pc=pc;tb->insn[tb->n++].word=word;}
int main(int argc,char **argv) {
    assert(argc==2);int split=!strcmp(argv[1],"split");assert(split || !strcmp(argv[1],"combined"));
    qemu_info_t info={.target_name="ppc",.version={.cur=6,.min=6},.system_emulation=true,.system={.smp_vcpus=1,.max_vcpus=1}};
    char *options[]={"run=123456789abcdef0123456789abcdef0"};assert(!qemu_plugin_install(1,&info,1,options));
    struct qemu_plugin_tb a={0},b={0},c={0};
    add(&a,FIRST,0x3be00000);add(&a,FIRST+4,0x60000000);add(&a,FIRST+8,split?0x48000004:0x60000000);
    struct qemu_plugin_tb *tail=split?&b:&a;add(tail,FIRST+12,0x60000000);add(tail,FIRST+16,0x48000030);
    add(&c,SECOND,0x60000000);add(&c,SECOND+4,0x3bff0001);add(&c,SECOND+8,0x2c1f0002);add(&c,SECOND+12,0x4180fff4);
    on_translate(1,&a);if(split)on_translate(1,&b);on_translate(1,&c);
    execute(&a);if(split)execute(&b);execute(&c);execute(&c);on_exit(1,exit_data);return 0;
}
