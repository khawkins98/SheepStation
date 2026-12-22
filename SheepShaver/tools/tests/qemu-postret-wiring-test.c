/* Exercise the real plugin arrival/return wiring with unavailable guest reads.
 * This is a synthetic API fixture, never a guest boot or oracle evidence. */
#include <assert.h>
#include "qemu-gestalt-observer-plugin.c"
static uint32_t regs[32];
static int fail_r8, fail_r16, callbacks;
static char output[4096];
void qemu_plugin_outs(const char *s) { strncat(output,s,sizeof(output)-strlen(output)-1); }
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id, qemu_plugin_vcpu_tb_trans_cb_t cb) { (void)id;(void)cb;++callbacks; }
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id,qemu_plugin_udata_cb_t cb,void *u) { (void)id;(void)cb;(void)u; }
bool qemu_plugin_read_register(struct qemu_plugin_register *h,GByteArray *b) {
    if ((h==g_r8 && fail_r8)||(h==g_r16 && fail_r16)) return false;
    uint32_t v=*(uint32_t *)h;g_byte_array_set_size(b,4);
    for(unsigned i=0;i<4;++i)b->data[i]=(v>>(24-8*i))&255;
    return true;
}
bool qemu_plugin_read_memory_vaddr(uint64_t a,GByteArray *b,size_t n) {
    g_byte_array_set_size(b,n);memset(b->data,0,n);
    if(a==0xffe&&n==2){b->data[0]=0x70;b->data[1]=3;}
    if(a==0x3000&&n==4){b->data[2]=0x40;}
    return true;
}
int main(void) {
    unsetenv("NS_QEMU_VM_SELECTOR_CENSUS");unsetenv("NS_QEMU_VM_POSTRET_TRAIL");
    assert(qemu_plugin_install(0,NULL,0,NULL)==0 && !callbacks && !g_vmtrail_enabled);
    setenv("NS_QEMU_VM_POSTRET_TRAIL","1",1);
    qemu_plugin_install(0,NULL,0,NULL);
    assert(!g_vmtrail_enabled && strstr(output,"UNARMABLE") && !callbacks);
    setenv("NS_QEMU_VM_SELECTOR_CENSUS","1",1);
    qemu_plugin_install(0,NULL,0,NULL);assert(g_vmtrail_enabled && callbacks==1);
    g_r8=(void *)&regs[8];g_r16=(void *)&regs[16];g_r1=(void *)&regs[1];
    regs[8]=3;regs[16]=0x200fd;regs[1]=0x3000;
    g_vmsel_anchored=1;g_vmsel_anchor=0x1000;g_ptch.state=PTCH_DONE;
    vmsel_census(0x1000,0x1002,0xfe06);
    assert(g_vmtrail.arrivals==1 && g_vmtrail.open==1 && g_vmtrail.pred[0].seen==1);
    fail_r8=1;vmsel_census(0x1002,0x1004,0x4e75);
    assert(g_vmtrail_return_failed==1 && g_vmtrail.open==0 && g_vmtrail.pred[0].occ[0].n==0);
    fail_r8=0;fail_r16=1;regs[8]=3;
    vmsel_census(0x1000,0x1002,0xfe06);
    assert(g_vmtrail.arrivals==1 && g_vmtrail.pred[0].seen==1);
    fail_r16=0;vmsel_census(0x1002,0x1004,0x4e75);
    regs[8]=3;vmsel_census(0x1000,0x1002,0xfe06);
    regs[8]=0;vmsel_census(0x1002,0x1004,0x4e75);
    assert(g_vmtrail.pred[0].occ[1].n==1 && g_vmtrail.pred[0].occ[1].ans==0);
    assert(g_vmsel_edges_done>0);
    puts("qemu-postret-wiring: PASS (disabled, UNARMABLE, failed arrival/return, valid zero, post-DONE)");
    return 0;
}
