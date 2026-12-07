#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <pthread.h>
#include "ui_auth.h"
#include "vm_caller_continuation.h"
#include "paged_mmu_live.h"
#include "ns_instrument_guard.h"
#include <cstdlib>
/* The production helper uses Darwin's mach_vm_read_overwrite() so an unmapped
 * guest-derived fault PC is never dereferenced.  This extracted Linux fixture
 * supplies a test-only ABI double and forces the same preprocessor arm.  It
 * validates the helper's status handling and explicit mapped/copy-refused
 * routes below; it does NOT claim that Linux exercised Darwin kernel VM rules.
 * Darwin's real mapped/PROT_NONE controls remain the production receipt. */
/* `-DNS_BRIDGE_TEST_FORCE_NONAPPLE=1` is an explicit extracted-source mode:
 * it takes the production helper's actual #else even when this test is built
 * on Darwin.  Keep the ABI double for declarations only; it must not cause the
 * production preprocessor predicate to see Apple/Mach. */
#if defined(NS_BRIDGE_TEST_FORCE_NONAPPLE)
# undef __APPLE__
# undef __MACH__
# define NS_BRIDGE_TEST_NONAPPLE 1
#elif !defined(__APPLE__) || !defined(__MACH__)
# define NS_BRIDGE_TEST_MACH_DOUBLE 1
# define __APPLE__ 1
# define __MACH__ 1
#endif
#if defined(NS_BRIDGE_TEST_MACH_DOUBLE)
using mach_vm_address_t = uint64_t;
using mach_vm_size_t = uint64_t;
using mach_port_t = int;
using kern_return_t = int;
static constexpr kern_return_t KERN_SUCCESS = 0;
static constexpr kern_return_t KERN_INVALID_ADDRESS = 1;
static mach_port_t mach_task_self() { return 0; }
static kern_return_t mach_vm_read_overwrite(mach_port_t, mach_vm_address_t,
                                             mach_vm_size_t, mach_vm_address_t,
                                             mach_vm_size_t *);
#elif !defined(NS_BRIDGE_TEST_NONAPPLE)
# include <mach/mach.h>
# include <mach/mach_vm.h>
#endif
static uint32_t ROMBase=0x50000000; static const uint32_t ROM_SIZE=0x400000;
static std::string output;
static void ns_vm_cont_out(const char *s){output+=s;}
static void ns_vm_cont_pause(){}
static unsigned ticks,clock_bad;
static int ns_ui_auth_wait_now(uint64_t *n){*n=++ticks*100000000ULL;return !clock_bad;}
static int no_exit(void (*)(void)){return 0;}
#define atexit no_exit
static NsContinuation s_vm_cont;
static int s_vm_cont_state=1,s_ui_auth_state=1;
extern "C" { volatile uint32_t ns_m18_vm_shadow_active_flag=1; }
/* #2336: the seam's JIT-off depth-1 admission consults this. The fixture models the
 * JIT-on build whose bridge contract it pins, so the JIT-off branch stays inert here. */
static bool jit_runtime_enabled(void) { return true; }
static uint64_t ns_m18_natmem_emu_base=0x200000;
static uint32_t s_interp_emulop_raise_pc=0x6806d764,s_interp_emulop_loop_top_pc=0x6806e9d8;
static bool ns_m18_interp_emulop_bridge_enabled(){return true;}
static unsigned bridge_calls;
static bool ns_m18_emulop_fline_bridge(){++bridge_calls;return true;}
bool g_paged_mmu_active=false;
struct TestCr{uint32_t get() const{return 0x12345678;}};
struct powerpc_registers{uint64_t gpr[32];TestCr cr;uint32_t lr,msr;};
static unsigned char ram[65536];
#if defined(NS_BRIDGE_TEST_MACH_DOUBLE)
static kern_return_t mach_vm_read_overwrite(mach_port_t, mach_vm_address_t source,
                                             mach_vm_size_t count,
                                             mach_vm_address_t destination,
                                             mach_vm_size_t *copied) {
    const uint64_t first=(uint64_t)(uintptr_t)ram, last=first+sizeof(ram);
    if(source<first || source>last || count>last-source) { *copied=0; return KERN_INVALID_ADDRESS; }
    memcpy((void *)(uintptr_t)destination,(const void *)(uintptr_t)source,(size_t)count);
    *copied=count; return KERN_SUCCESS;
}
#endif
static unsigned bad_pin, change_metadata;
static int ns_ui_auth_copy(void *,uint64_t h,void *out,unsigned n);
static NsUiView ns_ui_auth_view(){NsUiView v={};v.emu=0x200000;v.nat=0x100000;v.rom_host=0x300000;v.ram_size=sizeof(ram);v.rom_base=0x50000000;v.rom_size=0x400000;v.shadow=1;return v;}
/* EXTRACTED_SELECTION_DEPENDENCIES */
static int ns_ui_auth_copy(void *,uint64_t h,void *out,unsigned n){
    if(change_metadata && n==4){pml_live_notify_msr(0);change_metadata=0;}
    if(h>=0x100000 && h+n<=0x110000){memcpy(out,ram+h-0x100000,n);return 1;}
    if(h>=0x200000 && h+n<=0x210000){memcpy(out,ram+h-0x200000,n);return 1;}
    if(n==2 && h==0x200000+0x502fcf08ULL){((uint8_t*)out)[0]=0xfe;((uint8_t*)out)[1]=0x73;return 1;}
    if(n==2 && h==0x100000+0x502fcf08ULL){((uint8_t*)out)[0]=0xa1;((uint8_t*)out)[1]=0xb2;return 1;}
    if(n==48 && h==0x200000+0x50066650ULL){memcpy(out,ns_source_earlier_pin,n);return 1;}
    if(n==16 && (h==0x200000+0x502fcf00ULL || h==0x300000+0x2fcf00ULL)){
        memcpy(out,ns_source_target_pin,n);if(bad_pin)((uint8_t*)out)[0]^=1;return 1;
    }
    return 0;
}
/* EXTRACTED_DEPTH1_ADMIT_CHAIN */
#include "bridge_operand_binding.h"
struct Flags{bool empty(){return true;}};
struct Driver {
    powerpc_registers r={};uint32_t current=0x68060000,opcode=0x38c0002c;
    unsigned execute_depth=1;
    uint32_t &pc(){return current;} powerpc_registers *regs_ptr(){return &r;}
    uint64_t gpr(int i){return r.gpr[i];}
    Flags spcflags(){return Flags();}bool spcflags_needs_check(){return !spcflags().empty();}bool check_spcflags(){return true;}
    void run(){for(unsigned once=0;once<1;++once){
        /* ACTUAL_PRE_GUARD_SEAM */
    } return_site:;}
};
static void reset(){
    memset(&s_bridge_operand,0,sizeof(s_bridge_operand));memset(&s_bridge_operand_snapshot,0,sizeof(s_bridge_operand_snapshot));
    s_bridge_operand_state=-1;s_bridge_operand_owner_ready=0;clock_bad=bad_pin=bridge_calls=change_metadata=0;output.clear();
    memset(&s_vm_cont,0,sizeof(s_vm_cont));s_vm_cont.n=s_vm_cont.anchors=2;s_vm_cont.window[1].n=1;
    NsContEvent &e=s_vm_cont.window[1].event[0];e.answer_state=NS_CONT_BRIDGE;e.returned_witness=123;e.owner_ok=e.bytes_ok=e.caller_ok=e.a0_ok=1;
    pml_live_reset();pml_live_notify_sr(0,1);pml_live_notify_msr(0x10);
    pml_set_identity_verify(pml_live(),1);
    pml_record_of_map(pml_live(),0x800,0x900,16,7);
    memset(ram,0,sizeof(ram));ram[0x40]=0x80;ram[0x43]=0x80;ram[0x47]=2;
    ns_bridge_operand_arm("1");
}
static void enter(Driver &d){d.r.gpr[24]=0x50066650;d.current=0x68061000;d.run();d.r.gpr[24]=0x502fcf0a;d.current=s_interp_emulop_raise_pc;}
int main(){
    (void)&ns_bridge_operand_before;
    reset();Driver d;d.r.gpr[1]=0x100;d.r.gpr[18]=0x180;d.r.gpr[16]=0x200;
    struct pml_verify_counts counts_before={},counts_after={};pml_identity_verify_counts(pml_live(),&counts_before);
    const powerpc_registers prior=d.r;
    pml_capture_state_t before={};assert(pml_live_capture(&before));
    unsigned char saved[sizeof(ram)];memcpy(saved,ram,sizeof(ram));
    enter(d);d.run();assert(s_bridge_operand.n==1 && s_bridge_operand.event[0].admitted && !bridge_calls);
    assert(d.current==s_interp_emulop_raise_pc && d.r.gpr[1]==0x100);
    assert(d.r.gpr[1]==prior.gpr[1] && d.r.gpr[18]==prior.gpr[18] && d.r.gpr[16]==prior.gpr[16]);
    assert(!memcmp(saved,ram,sizeof(ram)) && pml_live_capture_matches(&before));
    pml_identity_verify_counts(pml_live(),&counts_after);assert(!memcmp(&counts_before,&counts_after,sizeof(counts_before)));
    ns_bridge_operand_summary();
    assert(output.find("[BRIDGE-OPERAND] END")!=std::string::npos);
    assert(output.find("[BRIDGE-OPERAND] CONTEXT event=0 opcode=38c0002c")!=std::string::npos);
    assert(output.find("[BRIDGE-OPERAND] WALK event=0 domain=2 field=0 edge=0 status=3 ea=00000100")!=std::string::npos);
    assert(output.find("[BRIDGE-OPERAND] PTE event=0 index=0 pa=00000040 before=80000080 after=80000080 status=1")!=std::string::npos);
    assert(output.find("[BRIDGE-OPERAND] OF event=0 index=0 ea=00000800 pa=00000900 size=00000010 mode=00000007")!=std::string::npos);
    assert(output.find("[BRIDGE-OPERAND] PML_REG event=0 index=0 sr=00000001")!=std::string::npos);
    assert(output.find("verify_identity=1")!=std::string::npos);
    assert(s_bridge_operand.event[0].capture.domain[0].field[6].data.bytes[0]==0xfe);
    assert(s_bridge_operand.event[0].capture.domain[1].field[6].data.bytes[0]==0xa1);
    assert(s_bridge_operand.event[0].capture.domain[2].field[6].data.status==NS_UI_UNAVAILABLE);
    assert(output.find("6:BRIDGE_CODE16 ea=502fcf08 width=2 status=1")!=std::string::npos);
    const size_t complete_output=output.size();
    fputs(output.c_str(),stdout);
    reset();enter(d);change_metadata=1;d.run();assert(!s_bridge_operand.event[0].capture.metadata_ok);
    reset();s_vm_cont_state=0;s_bridge_operand_state=-1;ns_bridge_operand_arm("1");assert(!s_bridge_operand_state);s_vm_cont_state=1;
    // Terminal failed-publication state must not fall back to reporting live data.
    reset();s_bridge_operand_snapshot.state=3;ns_bridge_operand_summary();
    assert(output.find("SNAPSHOT UNAVAILABLE")!=std::string::npos && output.find("[BRIDGE-OPERAND] END")==std::string::npos);
    reset();d.r.gpr[24]=0x502fcf0a;d.current=s_interp_emulop_raise_pc;d.run();assert(s_bridge_operand.n==1 && !s_bridge_operand.event[0].admitted);
    reset();for(unsigned i=0;i<6;++i){enter(d);d.run();}assert(s_bridge_operand.n==4 && s_bridge_operand.overflow==2);
    reset();enter(d);d.execute_depth=2;d.run();assert(!s_bridge_operand.n && bridge_calls==1);d.execute_depth=1;
    // #1451 depth-1 admit chain (ACTUAL code, extracted): the fault-PC opcode fetch must never
    // dereference a kernel-copy-refused address, on the default-OFF path or the gate-ON path, and an
    // unreadable fetch must land in its own bucket -- never as opcode 0000. enter() sets gpr[24]=
    // 0x502fcf0a, so fault_pc=0x502fcf08 resolves to NATMEM_OFFSET+pc, outside this test RAM.
    {   // #1883 default flip: pin every row of the parse table (unset/empty ON default, 1 ON env,
        // 0 OFF env = the temporary opt-out, anything else ON default-unrecognised-env).
        const char *src = "unset";
        assert(ns_m18_interp_emulop_depth1_parse(NULL, &src) == 1 && !strcmp(src, "default"));
        assert(ns_m18_interp_emulop_depth1_parse("", &src) == 1 && !strcmp(src, "default"));
        assert(ns_m18_interp_emulop_depth1_parse("1", &src) == 1 && !strcmp(src, "env"));
        assert(ns_m18_interp_emulop_depth1_parse("0", &src) == 0 && !strcmp(src, "env"));
        assert(ns_m18_interp_emulop_depth1_parse("00", &src) == 1 && !strcmp(src, "default-unrecognised-env"));
        assert(ns_m18_interp_emulop_depth1_parse("yes", &src) == 1 && !strcmp(src, "default-unrecognised-env"));
    }
#ifdef NS_BRIDGE_TEST_NONAPPLE
    {   // Compile the production helper's actual non-Apple #else, not the test double branch.
        fputs("[BRIDGE-OPERAND] TEST-NONAPPLE-BRANCH\n", stderr);
        const uint64_t unread0=s_interp_emulop_depth1_refused_unreadable, wit0=s_interp_emulop_depth1_measure.witness_count();
        reset();enter(d);d.run();
        assert(!bridge_calls && s_interp_emulop_depth1_state<0
               && s_interp_emulop_depth1_refused_unreadable==unread0+1
               && s_interp_emulop_depth1_measure.witness_count()==wit0+1);
        setenv("NS_M18_INTERP_EMULOP_DEPTH1","1",1);reset();enter(d);d.run();
        assert(!bridge_calls && s_interp_emulop_depth1_state<0
               && s_interp_emulop_depth1_refused_unreadable==unread0+2);
        ns_m18_interp_emulop_depth1_summary();
        unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");
    }
#else
    {
        const uint64_t unread0=s_interp_emulop_depth1_refused_unreadable, wit0=s_interp_emulop_depth1_measure.witness_count();
        const uint64_t gate_off0=s_interp_emulop_depth1_refused; char rend[512];
        { uint16_t w=0x1234; assert(!ns_m18_host_read16(0,&w) && !ns_m18_host_read16(ns_m18_guest_host_addr(0x502fcf08),&w) && w==0x1234); }
        // (a) gate explicitly OFF (the `=0` opt-out): unreadable -> refused_unreadable, no bridge call,
        //     not counted as gate-off (the gate is never parsed for an unreadable fetch).
        setenv("NS_M18_INTERP_EMULOP_DEPTH1","0",1);
        reset();enter(d);d.run();
        assert(!bridge_calls && s_interp_emulop_depth1_refused_unreadable==unread0+1 && s_interp_emulop_depth1_refused==gate_off0
               && s_interp_emulop_depth1_measure.witness_count()==wit0+1 && s_interp_emulop_depth1_last_opc==0xffff);
        // (b) gate ON, same unmapped fault PC: still refused, still no dereference, no bridge call.
        setenv("NS_M18_INTERP_EMULOP_DEPTH1","1",1);s_interp_emulop_depth1_state=-1;
        reset();enter(d);d.run();
        assert(ns_m18_interp_emulop_depth1_enabled() && !bridge_calls && s_interp_emulop_depth1_refused_unreadable==unread0+2);
        // (c) positive control: gate ON, fault PC on a MAPPED page (the fixture's own ram[] via the EMU
        //     low-mem base) holding fe73 -> admitted, bridged once, histogram bucket fe73 incremented.
        const uint64_t saved_emu=ns_m18_natmem_emu_base;ns_m18_natmem_emu_base=(uint64_t)(uintptr_t)ram;
        const uint64_t fe73_0=s_d1_hist_opc[0xfe73-0xfe40];
        reset();ram[0x1000]=0xfe;ram[0x1001]=0x73;   /* after reset(): it memsets ram[] */
        d.r.gpr[24]=0x1002;d.current=s_interp_emulop_raise_pc;d.run();
        assert(bridge_calls==1 && s_interp_emulop_depth1_last_opc==0xfe73
               && s_d1_hist_opc[0xfe73-0xfe40]==fe73_0+1 && s_interp_emulop_depth1_refused_unreadable==unread0+2);
        // The Measure exposes no integer (zero rule); the ONLY bridged hit in this process is (c), so it renders as exactly 1.
        assert(s_interp_emulop_depth1_measure.render(rend,sizeof rend,"bridged") && strstr(rend,"bridged = 1 "));
        // (c2) #1883 default: env UNSET, same readable fe73 -> admitted and bridged, source=default.
        unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");s_interp_emulop_depth1_state=-1;
        reset();ram[0x1000]=0xfe;ram[0x1001]=0x73;
        d.r.gpr[24]=0x1002;d.current=s_interp_emulop_raise_pc;d.run();
        assert(bridge_calls==1 && s_interp_emulop_depth1_state==1
               && !strcmp(s_interp_emulop_depth1_source,"default"));
        // (c3) `=0` opt-out: same readable fe73 -> refused (counted gate-off), no bridge call.
        setenv("NS_M18_INTERP_EMULOP_DEPTH1","0",1);s_interp_emulop_depth1_state=-1;
        const uint64_t gate_off1=s_interp_emulop_depth1_refused;
        reset();ram[0x1000]=0xfe;ram[0x1001]=0x73;
        d.r.gpr[24]=0x1002;d.current=s_interp_emulop_raise_pc;d.run();
        assert(!bridge_calls && s_interp_emulop_depth1_state==0 && s_interp_emulop_depth1_refused==gate_off1+1
               && !strcmp(s_interp_emulop_depth1_source,"env"));
        // (d) the summary names the unreadable class as its own bucket, not as an opcode.
        ns_m18_interp_emulop_depth1_summary();
        ns_m18_natmem_emu_base=saved_emu;unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");s_interp_emulop_depth1_state=0;
        ram[0x1000]=ram[0x1001]=0;
    }
#endif
    reset();s_ui_auth_state=0;s_bridge_operand_state=-1;ns_bridge_operand_arm("1");assert(!s_bridge_operand_state);s_ui_auth_state=1;
    reset();s_bridge_operand_state=-1;ns_bridge_operand_arm("0");enter(d);d.run();assert(!s_bridge_operand.n);
    reset();enter(d);d.opcode^=1;d.run();assert(s_bridge_operand.n==1 && !s_bridge_operand.event[0].admitted);d.opcode^=1;
    ns_bridge_operand_summary();assert(output.find("field=0 fields=0:TYPE,1:ID,2:MASTER,3:HEADER12,4:OPAQUE_PREFIX64,5:MASTER_RECHECK,6:BRIDGE_CODE16 ea=00000000 width=0 status=7")!=std::string::npos);
    reset();enter(d);ns_bridge_operand_before(&d.r,d.current,d.opcode,1,1);d.run();assert(s_bridge_operand.n==1 && !s_bridge_operand.event[0].admitted);
    reset();enter(d);bad_pin=1;d.run();assert(!s_bridge_operand.event[0].admitted);bad_pin=0;
    reset();enter(d);s_bridge_operand.link_remaining=0;d.run();assert(!s_bridge_operand.event[0].admitted);
    reset();s_vm_cont.window[1].event[0].returned_witness=0;enter(d);d.run();assert(s_bridge_operand.n==0);
    reset();enter(d);clock_bad=1;d.run();assert(!s_bridge_operand.event[0].admitted);clock_bad=0;
    // Serialization stress only: maximum admitted row/PTE/byte counts, not a guest observation.
    reset();s_bridge_operand.n=4;
    for(unsigned i=0;i<4;++i){NsBridgeOperandEvent &e=s_bridge_operand.event[i];
        e.capture.pte_n=NS_OPERAND_PTES;e.capture.pml.n_maps=32;e.capture.pml.n_ext=8;
        e.earlier.status=e.target.status=e.primary.status=NS_UI_OK;e.earlier.length=e.target.length=e.primary.length=64;
        for(unsigned dom=0;dom<3;++dom)for(unsigned f=0;f<NS_OPERAND_FIELDS;++f){e.capture.domain[dom].field[f].data.status=NS_UI_OK;e.capture.domain[dom].field[f].data.length=64;}
    }
    output.clear();ns_bridge_operand_report(s_bridge_operand);
    assert(output.size()<1024*1024 && output.find("PTE event=3 index=511")!=std::string::npos);
    printf("PASS binding_per_copy=%zu aggregate=%zu baseline_output=%zu maximal_shape_output=%zu\n",sizeof(s_bridge_operand),sizeof(s_bridge_operand)+sizeof(s_bridge_operand_snapshot),complete_output,output.size());
}
