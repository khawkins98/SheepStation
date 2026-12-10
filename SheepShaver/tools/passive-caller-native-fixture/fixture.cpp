#include <atomic>
#include <cmath>
// Host-only execution of the production JIT and extracted production TLS bridge.
// ROM-harness supplies inactive machine stubs; no guest, device or media exists.
#define main unused_rom_harness_main
#include "../../rom-harness/rom-harness.cpp"
#undef main
#include "sysdeps.h"
#include "cpu/ppc/ppc-registers.hpp"
#include <vector>
#include <string>
#include <fstream>
#include <cstddef>
#include "ns_passive_caller_observer.h"
#define CHECK(x) do { if(!(x)){fprintf(stderr,"NATIVE-FIXTURE FAIL line %d: %s\n",__LINE__,#x);exit(1);} } while(0)
extern "C" void ns_passive_caller_fixture_state(uint32_t,uint32_t*);
extern "C" void ns_passive_caller_fixture_limits(int,int);
static bool armed=true;
extern "C" int ns_passive_caller_armed(void) {return armed;}
#include "../passive-caller-native-fixture/program-scope-control.h"
#include "production-scope.inc"
struct Edge {uint32_t site,op,old_lr,target;int taken,published;uint32_t lr,ctr,cr;};
static std::vector<Edge> edges;
extern "C" void ns_passive_caller_native_record(uint32_t site,uint32_t op,uint32_t old_lr,
    uint32_t target,int taken,int published,void *registers) {
    CHECK(registers==s_guest_data_mmu_cpu_tls.registers);
    const auto &r=*s_guest_data_mmu_cpu_tls.registers;
    edges.push_back({site,op,old_lr,target,taken,published,r.lr,r.ctr,r.cr.get()});
    // Deliberately destroy volatile flags. The emitted wrapper must restore them.
    asm volatile("cmp xzr,xzr\n"
        "movi v0.16b,#91\n movi v1.16b,#92\n movi v2.16b,#93\n movi v3.16b,#94\n"
        "movi v4.16b,#95\n movi v5.16b,#96\n movi v6.16b,#97\n movi v7.16b,#98\n"
        "movi v16.16b,#99\n movi v17.16b,#100\n movi v18.16b,#101\n movi v19.16b,#102\n"
        "movi v20.16b,#103\n movi v21.16b,#104\n movi v22.16b,#105\n movi v23.16b,#106\n"
        "movi v24.16b,#107\n movi v25.16b,#108\n movi v26.16b,#109\n movi v27.16b,#110\n"
        "movi v28.16b,#111\n movi v29.16b,#112\n movi v30.16b,#113\n movi v31.16b,#114"
        ::: "cc","v0","v1","v2","v3","v4","v5","v6","v7","v16","v17","v18","v19",
        "v20","v21","v22","v23","v24","v25","v26","v27","v28","v29","v30","v31");
    errno=EDOM;
}
#include "production-bridge.inc"
static constexpr uint32_t BASE=0x00f10000;
static uint8_t memory[0x100000];
static void put(uint32_t pc,uint32_t word) {CHECK(pc>=BASE&&pc<BASE+sizeof memory);write_be32(memory+pc-BASE,word);}
static ppc_jit_block compile(uint32_t pc) {
    ppc_jit_block b{};CHECK(ppc_jit_aarch64_compile(pc,memory,sizeof memory,&b));CHECK(b.code&&b.complete);return b;
}
static void seed(powerpc_registers &r) {
    for(unsigned i=0;i<32;++i)r.gpr[i]=0x10f00001u+i*0x103u;
    for(unsigned i=0;i<32;++i)r.fpr[i].d=1.125+i/32.0;
    for(unsigned i=0;i<sizeof r.vr;++i)((uint8_t*)r.vr)[i]=uint8_t(i*7+13);
    r.lr=BASE+0x900;r.ctr=5;r.cr.set(0xa56a0000);r.pc=BASE;r.msr=0x02002000;
}
static void execute(const ppc_jit_block &b,powerpc_registers &r) {
    GuestDataMmuCpuExecutionScope actual_scope((const void*)0x51,&r);errno=ERANGE;
    ppc_jit_invoke((ppc_jit_entry_fn)(void*)b.code, &r);CHECK(errno==ERANGE);
}
static void dump(const char *name,const std::vector<Edge> &v) {
    for(const auto &e:v)printf("{\"owner\":\"FIXTURE\",\"cell\":\"%s\",\"site\":%u,\"opcode\":%u,\"old_lr\":%u,\"target\":%u,\"taken\":%d,\"pc_published\":%d,\"lr\":%u,\"ctr\":%u,\"cr\":%u}\n",name,e.site,e.op,e.old_lr,e.target,e.taken,e.published,e.lr,e.ctr,e.cr);
}
static void cell(const char *name,uint32_t op,uint32_t ctr,uint32_t cr,uint32_t lr,
    uint32_t target,bool taken,bool published=true) {
    ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);put(BASE,op);
    put(BASE+8,0xfc400890); // fmr f2,f1 after continuing fallthrough
    put(BASE+4,0x38630001); // fallthrough increments r3: live state after callback
    powerpc_registers r{};seed(r);r.ctr=ctr;r.cr.set(cr);r.lr=lr;
    uint32_t before[32];memcpy(before,r.gpr,sizeof before);edges.clear();auto b=compile(BASE);execute(b,r);
    CHECK(edges.size()==1);auto e=edges[0];CHECK(e.site==BASE&&e.op==op&&e.old_lr==lr);
    CHECK(e.target==target&&bool(e.taken)==taken&&bool(e.published)==published);
    CHECK(e.lr==((op&1)?BASE+4:lr));CHECK(e.cr==cr);
    const bool ctr_dec=(op>>26)!=18 && !((op>>21)&4);
    CHECK(e.ctr==ctr-unsigned(ctr_dec));
    if(!taken&&!published) {CHECK(r.gpr[3]==before[3]+1);CHECK(r.fpr[2].d==r.fpr[1].d);}
    for(unsigned i=0;i<32;++i)if(i!=3)CHECK(r.gpr[i]==before[i]);
    dump(name,edges);
}
static void off_suite(const char *path) {
    const bool prior=armed;armed=false;
    struct Vector {const char *name;uint32_t op;};
    const Vector vectors[]={{"B",0x48000100},{"BL",0x48000101},{"BC-CR",0x41820101},
        {"BDNZ",0x42000100},{"BDZ",0x42400100},{"BC-combined",0x41020100},
        {"BCLR",0x4e810020},{"BCLRL",0x4e800021},{"BCLR-cond-link",0x4d820021},
        {"BLR-exact",0x4e800020},{"BCCTR-fallback",0x4e800420},
        {"BC-combined-link-fallback",0x41020101}};
    std::ofstream metadata(std::string(path)+"/off-suite.jsonl");
    for(const auto &v:vectors) {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);put(BASE,v.op);
        auto b=compile(BASE);powerpc_registers r{};seed(r);edges.clear();
        const bool fallback=std::string(v.name).find("fallback")!=std::string::npos;
        if(fallback)bridge_regs=reinterpret_cast<PPCRegs*>(&r);
        execute(b,r);bridge_regs=nullptr;CHECK(edges.empty());
        std::ofstream(std::string(path)+"/off-"+v.name+".bin",std::ios::binary).write((char*)b.code,b.code_size);
        metadata<<"{\"name\":\""<<v.name<<"\",\"bytes\":"<<b.code_size<<",\"interpreter_helper\":"<<(uint64_t)(uintptr_t)&ppc_jit_interp_one<<"}\n";
    }
    armed=prior;
}
int main(int argc,char **argv) {
    check_program_scope_dependency(guest_data_mmu_advance_scope_serial);
    setvbuf(stdout,nullptr,_IONBF,0);CHECK(argc==2||argc==3);CHECK(sizeof(powerpc_cr_register)==4);
    CHECK(offsetof(powerpc_registers,pc)==1052);
    CHECK(ppc_jit_aarch64_init(1024));
    ppc_jit_aarch64_set_rom_range(BASE,sizeof memory,memory);
    if(argc==3&&std::string(argv[2])=="off-only") {
        armed=false;
        memset(memory,0,sizeof memory);put(BASE,0x48000101);auto b=compile(BASE);
        powerpc_registers r{};seed(r);edges.clear();execute(b,r);CHECK(edges.empty());
        std::ofstream(std::string(argv[1])+"/off-native.bin",std::ios::binary).write((char*)b.code,b.code_size);
        off_suite(argv[1]);puts("{\"gate_off\":true,\"observer_events\":0}");return 0;
    }
    CHECK(argc==3&&strlen(argv[2])==32);
    for(unsigned i=0;i<32;++i)CHECK((argv[2][i]>='0'&&argv[2][i]<='9')||(argv[2][i]>='a'&&argv[2][i]<='f'));
    printf("{\"schema\":1,\"owner\":\"FIXTURE\",\"nonce\":\"%s\",\"runtime\":\"UNMEASURED\"}\n",argv[2]);
    cell("B",0x48000100,5,0xa56a0000,BASE+0x900,BASE+0x100,true);
    cell("BL",0x48000101,5,0xa56a0000,BASE+0x900,BASE+0x100,true);
    cell("BC-taken",0x41820101,5,0x20000000,BASE+0x900,BASE+0x100,true);
    cell("BC-untaken-link",0x41820101,5,0,BASE+0x900,BASE+4,false);
    cell("BC-PCplus4-taken",0x41820005,5,0x20000000,BASE+0x900,BASE+4,true);
    cell("BDNZ-taken",0x42000100,2,0xa56a0000,BASE+0x900,BASE+0x100,true);
    cell("BDNZ-fallthrough",0x42000100,1,0xa56a0000,BASE+0x900,BASE+4,false,false);
    cell("BDZ-taken",0x42400100,1,0xa56a0000,BASE+0x900,BASE+0x100,true);
    cell("BDZ-fallthrough",0x42400100,2,0xa56a0000,BASE+0x900,BASE+4,false,false);
    cell("BC-combined-taken",0x41020100,2,0x20000000,BASE+0x900,BASE+0x100,true);
    cell("BC-combined-untaken",0x41020100,1,0x20000000,BASE+0x900,BASE+4,false);
    cell("BLR-exact",0x4e800020,5,0xa56a0000,BASE+0x902,BASE+0x900,true);
    cell("BCLRL-oldLR",0x4e800021,5,0xa56a0000,BASE+0x902,BASE+0x900,true);
    cell("BCLR-untaken-link",0x4d820021,5,0,BASE+0x902,BASE+4,false);
    cell("BCLR-PCplus4-taken",0x4d820021,5,0x20000000,BASE+6,BASE+4,true);
    // Dirty FP allocator values exist BEFORE begin and are used/reflushed
    // after completion. A following-only FMR would miss this ABI regression.
    for(bool taken:{false,true}) {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        put(BASE,0xfc400890); // fmr f2,f1: dirty cached destination V17
        put(BASE+4,0x42000100); // bdnz, including continuing untaken arm
        put(BASE+8,0xfc601090); // fmr f3,f2: uses the still-live FP cache
        put(BASE+12,0x48000200);
        auto b=compile(BASE);powerpc_registers r{};seed(r);r.ctr=taken?2:1;
        edges.clear();execute(b,r);CHECK(r.fpr[2].d==r.fpr[1].d);
        if(!taken)CHECK(r.fpr[3].d==r.fpr[1].d);
        for(unsigned i=4;i<32;++i)CHECK(r.fpr[i].d==1.125+i/32.0);
        for(unsigned i=0;i<sizeof r.vr;++i)CHECK(((uint8_t*)r.vr)[i]==uint8_t(i*7+13));
        dump(taken?"FP-dirty-taken-reflush":"FP-dirty-continue-reuse-reflush",edges);
    }
    // Public compiler + one native invocation: a second block can run only
    // through the production direct chain, never a fixture dispatcher loop.
    for(bool deferred:{false,true}) {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        put(BASE,0x48000100);put(BASE+0x100,0x38840001);put(BASE+0x104,0x48000100);
        ppc_jit_block caller{},target{};
        if(deferred) {caller=compile(BASE);target=compile(BASE+0x100);}
        else {target=compile(BASE+0x100);caller=compile(BASE);}
        powerpc_registers r{};seed(r);uint32_t old=r.gpr[4];edges.clear();execute(caller,r);
        CHECK(r.gpr[4]==old+1&&edges.size()==2&&edges[1].site==BASE+0x104);
        dump(deferred?"chain-backpatched":"chain-direct",edges);
    }
    // The arena bclr that the hard-coded v02.27 BTB fast path used to chain
    // (0x68067f80 -> 0x680d85c0) now takes the ordinary bclr exit: the BTB
    // arm was deleted by #2927 C4 stage 3b, and the arena jump-cache probe is
    // refused while this observer is armed. One completed edge, target not
    // entered. ROM mapping supplies instruction bytes only.
    {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        const uint32_t base=0x68000000,site=0x68067f80,target=0x680d85c0,end=0x680fff00;
        ppc_jit_aarch64_set_rom_range(base,sizeof memory,memory);
        write_be32(memory+site-base,0x4e810020);
        write_be32(memory+target-base,0x38a50001);
        write_be32(memory+target+4-base,0x48000000|((end-target-4)&0x03fffffc));
        auto t=compile(target);(void)t;auto b=compile(site);powerpc_registers r{};seed(r);r.lr=target;r.pc=site;
        uint32_t old=r.gpr[5];edges.clear();execute(b,r);
        CHECK(r.gpr[5]==old&&r.pc==target&&edges.size()==1&&edges[0].site==site&&edges[0].target==target);
        CHECK(edges[0].taken==1&&edges[0].published==1);
        dump("arena-bclr-standard-exit",edges);
        ppc_jit_aarch64_set_rom_range(BASE,sizeof memory,memory);
    }
    // SYNTHETIC compiler-state controls: execute the actual production
    // forward emitter, without claiming public reachability.
    {
        extern void unused();
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        put(BASE,0x42000100);put(BASE+4,0x38630001);
        put(BASE+0x100,0x38840001);put(BASE+0x104,0x48000100);
        auto target=compile(BASE+0x100);
        ns_passive_caller_fixture_state(BASE+0x100,target.chain_code);
        auto b=compile(BASE);
        ns_passive_caller_fixture_state(0,nullptr);
        powerpc_registers r{};seed(r);r.ctr=2;edges.clear();execute(b,r);
        CHECK(edges.size()==2&&edges[0].taken==1&&edges[0].published==0&&r.gpr[4]==0x10f00001u+4*0x103u+1);
        dump("SYNTHETIC-compiler-forward-taken",edges);
        seed(r);r.ctr=1;edges.clear();execute(b,r);CHECK(edges.size()==1&&edges[0].taken==0&&edges[0].published==0);
        dump("SYNTHETIC-compiler-forward-untaken",edges);
    }
    // SYNTHETIC encodability misses use the actual emitters' fallbacks.
    {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        put(BASE,0x42000100);
        put(BASE+0x100,0x38840001);put(BASE+0x104,0x48000100);
        auto target=compile(BASE+0x100);
        ns_passive_caller_fixture_state(BASE+0x100,target.chain_code);
        ns_passive_caller_fixture_limits(0,1);
        auto b=compile(BASE);ns_passive_caller_fixture_limits(0,0);ns_passive_caller_fixture_state(0,nullptr);
        powerpc_registers r{};seed(r);r.lr=BASE+0x100;r.ctr=2;edges.clear();execute(b,r);
        CHECK(edges.size()==2u&&edges[0].op!=0&&edges[0].taken==1&&edges[0].published==1);
        for(const auto &e:edges)CHECK(e.op!=0);
        dump("SYNTHETIC-forward-range-rewind",edges);
    }
    // Exactly-once completion on the surviving bclr exit. This cell used to
    // force the raw BTB chain's range miss (and before that the link-stack
    // predictor's); both raw-chain arms are deleted (#2927 C4 stages 4 and 3b),
    // so the property it guarded -- a tentative chain callback never adds a
    // second completion to the standard exit -- now rests on the forward
    // emitter's rewind (SYNTHETIC-forward-range-rewind above) and on this:
    // with the observer armed, a general bclr whose target block is live and
    // in range still completes its edge exactly once, published, no chain.
    {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);
        const uint32_t base=0x68000000,site=0x68067f80,target=0x680d85c0,end=0x680fff00;
        ppc_jit_aarch64_set_rom_range(base,sizeof memory,memory);
        write_be32(memory+site-base,0x4c880020); // bgelr cr2: the general case-16 path
        write_be32(memory+target-base,0x38a50001);
        write_be32(memory+target+4-base,0x48000000|((end-target-4)&0x03fffffc));
        auto t=compile(target);(void)t;auto b=compile(site);
        powerpc_registers r{};seed(r);r.cr.set(0);r.lr=target;r.pc=site;uint32_t old=r.gpr[5];edges.clear();execute(b,r);
        CHECK(edges.size()==1u&&edges[0].op!=0&&edges[0].site==site&&edges[0].target==target);
        CHECK(edges[0].taken==1&&edges[0].published==1&&r.pc==target&&r.gpr[5]==old);
        dump("arena-bclr-exactly-once",edges);
        ppc_jit_aarch64_set_rom_range(BASE,sizeof memory,memory);
    }
    // BCCTR remains the production backend's deliberate interpreter fallback.
    // This stub witness proves delegation only, not interpreter branch semantics.
    {
        ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);put(BASE,0x4e800420);
        auto b=compile(BASE);powerpc_registers r{};seed(r);edges.clear();uint64_t old=bridge_calls;
        bridge_regs=reinterpret_cast<PPCRegs*>(&r);execute(b,r);bridge_regs=nullptr;
        CHECK(bridge_calls==old+1&&edges.empty()&&r.pc==BASE+4);
        puts("{\"owner\":\"FIXTURE\",\"cell\":\"BCCTR-backend-delegation-stub\",\"native_edges\":0,\"interpreter_semantics\":\"UNMEASURED\"}");
    }
    // The same source is compiled with gate off/on; receipts must be present
    // only for ON and architecture must agree. Byte dump supports disassembly.
    ppc_jit_aarch64_flush();memset(memory,0,sizeof memory);put(BASE,0x48000101);
    armed=false;auto off=compile(BASE);std::vector<uint8_t> offbytes((uint8_t*)off.code,(uint8_t*)off.code+off.code_size);
    powerpc_registers a{};seed(a);edges.clear();execute(off,a);CHECK(edges.empty());
    ppc_jit_aarch64_flush();armed=true;auto on=compile(BASE);powerpc_registers b{};seed(b);edges.clear();execute(on,b);
    CHECK(edges.size()==1&&memcmp(&a,&b,sizeof a)==0);
    std::ofstream(std::string(argv[1])+"/off-native.bin",std::ios::binary).write((char*)offbytes.data(),offbytes.size());
    std::ofstream(std::string(argv[1])+"/on-native.bin",std::ios::binary).write((char*)on.code,on.code_size);
    off_suite(argv[1]);
    // Actual production bridge failure controls: same registers, changed scope.
    edges.clear();GuestDataMmuCpuExecutionScope outer((const void*)0x51,&b);
    ns_passive_caller_native_begin(BASE,0x48000101);
    { GuestDataMmuCpuExecutionScope nested_same_owner((const void*)0x51,&b); }
    ns_passive_caller_native_complete(BASE,0x48000101,b.pc,1,1);
    CHECK(edges.size()==1&&edges[0].op==0);dump("scope-loss-explicit-invalid",edges);
    // Opposing actual Core control: at PC+4 the supplied selected arm must
    // still agree with the independently decoded CR predicate.
    ns_passive_caller::Core guard;CHECK(guard.configure("1","native_fixture_nonce_20261016"));
    ns_passive_caller::Snapshot snap{};snap.available=true;snap.cpu=0x51;snap.scope=7;snap.depth=1;
    snap.pc=BASE+4;snap.lr=BASE+4;snap.cr=0x20000000;
    auto reader=[](void *p,ns_passive_caller::Snapshot &out){out=*(ns_passive_caller::Snapshot*)p;return true;};
    ns_passive_caller::branch(guard,reader,&snap,BASE,0x41820005,BASE+0x900,BASE+4,false,true,true);
    std::string refusal;auto sink=[](void *p,const char *b,size_t n){((std::string*)p)->append(b,n);return true;};
    CHECK(guard.finish(sink,&refusal));CHECK(refusal.find("branch-decision-target-or-lr")!=std::string::npos||refusal.find("branch-state-mismatch")!=std::string::npos);
    std::ofstream(std::string(argv[1])+"/wrong-taken-control.jsonl")<<refusal;
    ppc_jit_aarch64_exit();puts("{\"end\":true,\"verdict\":\"PASS\",\"runtime\":\"UNMEASURED\",\"owner\":\"FIXTURE\"}");
}
