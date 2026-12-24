/* Real plugin adapter over synthetic register/memory APIs; never guest evidence.
 * The synthetic prefix deliberately has the expected 32-bit FNV value. This
 * exercises owner validation; it is NOT a copied ROM or an authenticity claim. */
#include <assert.h>
#ifndef QEMU_OBSERVER_PLUGIN
#define QEMU_OBSERVER_PLUGIN "qemu-gestalt-observer-plugin.c"
#endif
#include QEMU_OBSERVER_PLUGIN
static uint32_t regs[32];
static unsigned char memory[0x20000];
static int fail_reg=-1, callbacks;
static uint32_t fail_addr=UINT32_MAX;
static char output[131072];
void qemu_plugin_outs(const char *s) { strncat(output,s,sizeof(output)-strlen(output)-1); }
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_tb_trans_cb_t cb) { (void)id;(void)cb;++callbacks; }
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id,qemu_plugin_udata_cb_t cb,void *u) { (void)id;(void)cb;(void)u; }
bool qemu_plugin_read_register(struct qemu_plugin_register *h,GByteArray *b) {
    if(!h || (fail_reg>=0 && h==(void *)&regs[fail_reg])) return false;
    uint32_t v=*(uint32_t *)h;g_byte_array_set_size(b,4);
    for(unsigned i=0;i<4;++i)b->data[i]=(v>>(24-8*i))&255;
    return true;
}
bool qemu_plugin_read_memory_vaddr(uint64_t a,GByteArray *b,size_t n) {
    if(a+n>sizeof(memory) || (a<=fail_addr && fail_addr<a+n)) return false;
    g_byte_array_set_size(b,n);memcpy(b->data,memory+a,n);return true;
}
static void put32(uint32_t a,uint32_t v) {
    for(unsigned i=0;i<4;++i)memory[a+i]=(v>>(24-8*i))&255;
}
static void setup(void) {
    memset(memory,0,sizeof(memory));memset(regs,0,sizeof(regs));
    memset(&g_ptch,0,sizeof(g_ptch));memset(g_vmsel,0,sizeof(g_vmsel));
    g_vmsel_n=0;g_vmsel_pending=0;g_vmsel_last_pc=0;
    fail_addr=UINT32_MAX;fail_reg=-1;output[0]=0;
    g_regs_resolved=1;g_r1=(void *)&regs[1];g_r8=(void *)&regs[8];
    g_r16=(void *)&regs[16];g_r24=(void *)&regs[24];
    g_vmsel_enabled=1;g_vmsel_anchored=1;g_vmsel_anchor=0x4000;
    g_ptch_enabled=1;g_fast_bridge=0;g_ptch.state=PTCH_DONE;
    g_ptch.handles=1;g_ptch.handle=0x3000;g_ptch.syszone=0x2000;
    g_ptch.mp=0x10000;g_ptch.extent=31776;g_ptch.prefix_hash=0xd5e69250;
    put32(0x3000,0x10000);put32(0x10000-12,0xaba00004);
    put32(0x10000-8,0x7c20);put32(0x10000-4,0x1000);
    /* Sixty zero bytes +6f78b2c0 have FNV-1a32 d5e69250. */
    put32(0x10000+60,0x6f78b2c0);
    regs[1]=0x5000;put32(0x5000,0x11196);
    put32(0x11196-8,0xfff4206c);put32(0x11196-4,0x00044e90);
    put32(0x11196,0x4a00584f);put32(0x11196+4,0x670a206e);
    memory[0x3ffe]=0x70;memory[0x3fff]=3;
    memory[0x2000]=0x4e;memory[0x2001]=0x71;
    vmcont_configure();assert(g_vmcont_enabled);
}
static void arrive(uint32_t a0) {
    regs[8]=3;regs[16]=a0;vmsel_census(0x4000,0x4002,0xfe06);
}
static void returned(int exact) {
    regs[8]=0;vmsel_census(exact?0x4002:0x4100,exact?0x4004:0x4102,0x4e71);
}
int main(void) {
    unsetenv("NS_QEMU_VM_SELECTOR_CENSUS");unsetenv("NS_QEMU_VM_CALLER_CONTINUATION");
    unsetenv("NS_QEMU_PTCH420_FAST_ACTIVATION");
    assert(qemu_plugin_install(0,NULL,0,NULL)==0 && !g_vmcont_enabled && !callbacks);
    setenv("NS_QEMU_VM_CALLER_CONTINUATION","1",1);qemu_plugin_install(0,NULL,0,NULL);
    assert(!g_vmcont_enabled && strstr(output,"UNARMABLE") && !callbacks);
    setenv("NS_QEMU_VM_SELECTOR_CENSUS","1",1);qemu_plugin_install(0,NULL,0,NULL);
    assert(g_vmcont_enabled && callbacks==1 && strstr(output,"ARMED"));
    setenv("NS_QEMU_PTCH420_FAST_ACTIVATION","1",1);output[0]=0;
    qemu_plugin_install(0,NULL,0,NULL);
    assert(!g_vmcont_enabled && strstr(output,"UNARMABLE NS_QEMU_PTCH420_FAST_ACTIVATION"));
    unsetenv("NS_QEMU_PTCH420_FAST_ACTIVATION");

    setup();arrive(0x200fc);
    assert(g_vmcont.n==1 && g_vmcont.window[0].n==1);
    struct NsContEvent *e=&g_vmcont.window[0].event[0];
    assert(e->answer_state==NS_CONT_PENDING && e->owner_ok && e->extent==0x7c10 &&
           e->raw_tag==0xaba00004 && e->raw_extent==0x7c20 && g_ptch.extent==0x7c20);
    returned(1);assert(e->answer_state==NS_CONT_SAMPLE_EXACT && e->answer==0 && !e->raw_seen);
    regs[24]=0x2002;ptch_exec_cb(0,NULL);
    assert(e->raw_seen && e->first_raw==0x2002 && g_vmcont.witness>0);

    fail_reg=16;arrive(0x200fd);
    assert(g_vmcont.arrivals==2 && g_vmcont.window[0].n==2);
    e=&g_vmcont.window[0].event[1];assert(!e->a0_ok && e->answer_state==NS_CONT_PENDING);
    fail_reg=8;returned(1);
    assert(e->answer_state==NS_CONT_UNREADABLE && e->answer==0 && g_vmcont_loss[CONT_ANSWER]==1);
    fail_reg=1;arrive(0x200fd);
    e=&g_vmcont.window[0].event[2];assert(!e->caller_ok && g_vmcont.arrivals==3);
    fail_reg=-1;returned(0);assert(e->answer_state==NS_CONT_SAMPLE_RELAXED);
    arrive(0x200fd);assert(g_vmcont.window[0].event[3].answer_state==NS_CONT_PENDING);
    at_exit_cb(0,NULL);
    assert(strstr(output,"[VM-CONT] SUMMARY") && strstr(output,"[QEMU-VM-CONT] LOSSES"));
    assert(strstr(output,"answer_state=0"));

    assert(strstr(output,"extent=31760 extent_unit=logical raw_tag=aba00004 raw_extent=31776"));

    /* Current shrink is valid, but the raw block's final header/padding bytes
     * are not payload. Exercise both sides using the actual plugin adapter. */
    setup();arrive(0x200fc);returned(1);put32(0x10000-8,0x6ba0);
    put32(0x5000,0x10000+0x6b88);arrive(0x200fd);
    e=&g_vmcont.window[0].event[1];
    assert(e->owner_ok && e->bytes_ok && e->extent==0x6b90 &&
           e->raw_extent==0x6ba0 && e->raw_tag==0xaba00004 && g_ptch.extent==0x7c20);
    returned(1);put32(0x5000,0x10000+0x6b90);arrive(0x200fd);
    e=&g_vmcont.window[0].event[2];
    assert(!e->owner_ok && e->bytes_ok && e->caller_ok && e->extent==0x6b90);
    assert((uint64_t)e->caller+8 <= (uint64_t)e->base+e->raw_extent);

    /* Later +0094 callers need current identity too, not the anchor's cache. */
    setup();arrive(0x200fc);returned(1);put32(0x5000,0x10094);arrive(0x200fd);
    e=&g_vmcont.window[0].event[1];
    assert(e->caller==0x10094 && e->owner_ok && e->bytes_ok);
    returned(1);memory[0x10000]^=1;arrive(0x200fd);
    e=&g_vmcont.window[0].event[2];
    assert(e->caller==0x10094 && !e->owner_ok && e->prefix!=0xd5e69250 && e->bytes_ok);
    setup();arrive(0x200fc);returned(1);put32(0x5000,0x19000);arrive(0x200fd);
    e=&g_vmcont.window[0].event[1];
    assert(e->caller_ok && !e->owner_ok && e->bytes_ok && e->base==0x10000);

    setup();memory[0x11196-8]^=1;arrive(0x200fc);
    assert(g_vmcont.n==0 && g_vmcont.rejected==1 && strstr(output,"REJECT"));
    setup();arrive(0x200fc);
    fail_reg=24;ptch_exec_cb(0,NULL);
    assert(g_vmcont_attempts==1 && g_vmcont_loss[CONT_R24]==1 && !g_vmcont.witness);
    fail_reg=-1;regs[24]=0x2002;fail_addr=0x2000;ptch_exec_cb(0,NULL);
    assert(g_vmcont_loss[CONT_OPCODE]==1 && g_vmcont.witness==1);
    fail_addr=0x2002;ptch_exec_cb(0,NULL);assert(g_vmcont_loss[CONT_NEXT]==1);
    fail_addr=0x3ffe;regs[8]=3;vmsel_census(0x4100,0x4102,0x4e71);
    vmsel_census(0x4000,0x4002,0xfe06);assert(g_vmcont_loss[CONT_AUTH]==1);
    assert(g_vmcont.losses>=4);
    /* Table authentication can fail before a recognized census arrival too. */
    setup();g_vmsel_anchored=0;fail_addr=0x3000;arrive(0x200fc);
    assert(g_vmcont_loss[CONT_AUTH]>0 && g_vmcont.arrivals==0);
    puts("qemu-continuation-wiring: PASS (off, unarmable, raw/logical metadata, current owner shrink, padding refusal, pin refusal, valid zero, invalid fields, pending, exact/relaxed, outer losses)");
    return 0;
}
