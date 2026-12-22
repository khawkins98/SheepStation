/* Actual plugin callbacks over synthetic memory/time. No guest or performance
 * claim; byte content is fixture data, including the inherited FNV control. */
#include <time.h>
static int map_clock(clockid_t,struct timespec *);
#define clock_gettime map_clock
#define main continuation_fixture_main
#include "qemu-continuation-wiring-test.c"
#undef main
#undef clock_gettime
static uint64_t test_ns;
static int clock_bad;
static int map_clock(clockid_t id,struct timespec *ts) {
    (void)id;if(clock_bad)return -1;
    ts->tv_sec=test_ns/1000000000;ts->tv_nsec=test_ns%1000000000;return 0;
}
struct qemu_plugin_tb {uint64_t pc;};
struct qemu_plugin_insn {uint64_t pc;};
struct Hook {qemu_plugin_vcpu_udata_cb_t cb;void *data;enum qemu_plugin_cb_flags flags;};
static struct Hook hook[8];static unsigned hook_n;
size_t qemu_plugin_tb_n_insns(const struct qemu_plugin_tb *tb) {(void)tb;return 1;}
struct qemu_plugin_insn *qemu_plugin_tb_get_insn(const struct qemu_plugin_tb *tb,size_t i) {(void)i;return (struct qemu_plugin_insn *)tb;}
uint64_t qemu_plugin_insn_vaddr(const struct qemu_plugin_insn *i) {return i->pc;}
void qemu_plugin_register_vcpu_insn_exec_cb(struct qemu_plugin_insn *i,qemu_plugin_vcpu_udata_cb_t cb,
                                          enum qemu_plugin_cb_flags flags,void *data) {
    (void)i;assert(hook_n<8);hook[hook_n++]=(struct Hook){cb,data,flags};
}
static qemu_info_t info(void) {
    qemu_info_t i;memset(&i,0,sizeof(i));i.target_name="ppc";i.system_emulation=true;
    i.system.smp_vcpus=i.system.max_vcpus=1;return i;
}
static void translate(uint64_t pc) {struct qemu_plugin_tb t={pc};hook_n=0;tb_trans_cb(0,&t);}
static void execute(void) {for(unsigned i=0;i<hook_n;++i)hook[i].cb(0,hook[i].data);}
static void reset_map(void) {
    setenv("NS_QEMU_VM_CALLER_CONTINUATION","1",1);setenv("NS_QEMU_VM_EXECUTION_MAP","1",1);
    setup();test_ns=UINT64_C(10000000000);clock_bad=0;qemu_info_t q=info();vmmap_configure(&q);
    assert(g_vmmap_enabled && !g_vmmap.started);
}
static void anchor(int exact) {arrive(0x200fc);assert(g_vmmap_pending);returned(exact);assert(g_vmmap.started);}
static void native_samples(unsigned n,uint32_t pc) {translate(pc);for(unsigned i=0;i<n;++i)execute();}
int main(void) {
    unsetenv("NS_QEMU_VM_EXECUTION_MAP");unsetenv("NS_QEMU_VM_CALLER_CONTINUATION");
    unsetenv("NS_QEMU_VM_SELECTOR_CENSUS");unsetenv("NS_QEMU_PTCH420_FAST_ACTIVATION");
    qemu_info_t q=info();qemu_plugin_install(0,&q,0,NULL);translate(0x6000);
    assert(!g_vmmap_enabled && hook_n==0); /* OFF adds no PPC callback. */
    setenv("NS_QEMU_VM_EXECUTION_MAP","1",1);qemu_plugin_install(0,&q,0,NULL);
    assert(!g_vmmap_enabled && strstr(output,"UNARMABLE"));
    setenv("NS_QEMU_VM_CALLER_CONTINUATION","1",1);setenv("NS_QEMU_VM_SELECTOR_CENSUS","1",1);
    q.system.max_vcpus=2;qemu_plugin_install(0,&q,0,NULL);assert(!g_vmmap_enabled);
    q=info();qemu_plugin_install(0,&q,0,NULL);assert(g_vmmap_enabled);
    translate(0x6000);assert(hook_n==1 && hook[0].cb==vmmap_ppc_exec && hook[0].flags==QEMU_PLUGIN_CB_NO_REGS);
    execute();assert(!g_vmmap.started && !g_vmmap.witness[0]);

    reset_map();arrive(0x200fc);assert(!g_vmmap.started);
    fail_reg=8;returned(1);assert(!g_vmmap.started && g_vmmap_invalid_returns==1);
    reset_map();clock_bad=1;arrive(0x200fc);returned(1);
    assert(!g_vmmap.started && g_vmmap_clock_fail==1);
    reset_map();memory[0x11196-8]^=1;arrive(0x200fc);returned(1);
    assert(!g_vmmap.started && g_vmmap_refused==1);
    reset_map();arrive(0x200fc);regs[24]=0;ptch_exec_cb(0,NULL);returned(1);
    assert(!g_vmmap.started && g_vmmap_blind==1);
    reset_map();arrive(0x200fc);
    vmsel_census(0x4010,0x4012,0xfe06); /* Ambiguous next FE06 is not our return. */
    assert(!g_vmmap.started && g_vmmap_abandoned==1);

    reset_map();anchor(0);assert(g_vmmap.marker_n==1 && !g_vmmap_marker[0].exact);
    put32(0x6000-8,0x01020304);native_samples(1,0x6000);
    assert(g_vmmap.bin[0][0].first[0].key.words[0]==0x01020304);
    uint64_t clocks=g_vmmap_clock_calls;
    native_samples(4096*3,0x6000); /* Frozen clock: no tight-loop clock storm. */
    assert(g_vmmap_clock_calls-clocks==3 && g_vmmap.bin[0][0].samples==1);
    test_ns+=UINT64_C(100000000);put32(0x6000-8,0x05060708);native_samples(4096,0x6000);
    assert(g_vmmap.bin[0][0].nfreq==2 && g_vmmap.bin[0][0].tail[1].key.words[0]==0x05060708);
    assert(g_vmmap.witness[0]>4096 && g_vmmap.bin[0][0].samples==2);

    /* Fill continuation storage and row census, but later return markers and
     * all-TB sampling still run. No fabricated direct accumulator calls. */
    for(unsigned n=0;n<5;++n){test_ns+=1000000;arrive(0x200fc);returned(1);}
    assert(g_vmcont.n==NS_CONT_WINDOWS && g_vmcont.overflow>0 && g_vmmap.marker_n==6);
    for(unsigned n=0;n<40;++n){arrive(0x200fd);returned(1);}
    assert(!ns_cont_collecting(&g_vmcont));
    g_vmsel_n=VMSEL_CAP; /* Existing row capacity cannot authorize/stop our pending return. */
    for(unsigned n=0;n<VMSEL_CAP;++n){g_vmsel[n].selector=99;g_vmsel[n].stub_off=n;}
    arrive(0x200fc);assert(g_vmmap_pending && !g_vmsel_pending);
    returned(1);assert(g_vmmap.marker_n==7);
    clocks=g_vmmap_clock_calls;
    for(unsigned n=0;n<20;++n){arrive(0x200fc);returned(1);}
    assert(g_vmmap.marker_n==NS_EXEC_MARKERS && g_vmmap.marker_overflow==11);
    assert(g_vmmap_clock_calls-clocks==9); /* Full marker storage stops anchor clock work. */
    test_ns=UINT64_C(138000000000);native_samples(4096,0x7000);
    assert(g_vmmap.bin[64][0].samples>0 && g_vmmap.bin[64][0].first[0].key.pc==0x7000);

    /* Arena callback gives raw r24 (not r24-2); native callbacks include its
     * PPC implementation as a distinct unit. Nonarena TBs never read r24. */
    regs[24]=0x2002;translate(0x68060010);assert(hook_n==2);execute();
    assert(g_vmmap.witness[1]==1 && g_vmmap.bin[64][1].first[0].key.pc==0x2002);
    assert(g_vmmap.bin[64][1].first[0].key.pc!=0x2000);
    g_vmmap_countdown[1]=1;fail_reg=24;test_ns+=VMMAP_SAMPLE_NS;execute();
    assert(g_vmmap_raw_fail==1 && g_vmmap.bin[64][1].pc_unreadable==1);
    fail_reg=-1;regs[24]=1;g_vmmap_countdown[1]=1;test_ns+=VMMAP_SAMPLE_NS;execute();
    assert(g_vmmap_raw_fail==1 && g_vmmap_raw_invalid==1 && g_vmmap.bin[64][1].pc_unknown==1);
    test_ns=UINT64_C(160500000000);output[0]=0;at_exit_cb(0,NULL);
    assert(g_vmmap.finished && strstr(output,"end=QEMU-VCPU-QUIESCENT"));
    assert(strstr(output,"lane=1 state=UNOBSERVED") && strstr(output,"pending_anchor=0"));
    assert(strstr(output,"ALL-PPC-TB-entries-including-DR") && strstr(output,"byte_window=pc-8..pc+8-exclusive"));
    assert(strstr(output,"units=0:ppc-callback") && !strstr(output,"ppc-native-block"));
    assert(strstr(output,"END structural_complete=1") && strstr(output,"partial=1"));

    reset_map();anchor(1);clock_bad=1;native_samples(1,0x6000);at_exit_cb(0,NULL);
    assert(g_vmmap_clock_fail==2 && !g_vmmap.finished && strstr(output,"END structural_complete=0"));
    puts("qemu-execution-map-wiring: PASS (off, SMP refusal, real anchor/return, blind-read refusal, caps, clocks, live bytes, late native/raw samples, shutdown)");
    return 0;
}
