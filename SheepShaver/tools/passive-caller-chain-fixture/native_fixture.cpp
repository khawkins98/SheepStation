// HOST ONLY. Real initialized register storage; CPU owner and PML are fixtures.
#include <atomic>
#include <cmath>
#define main unused_rom_harness_main
#define ppc_jit_interp_one unused_fixture_fallback
#include "../../rom-harness/rom-harness.cpp"
#undef ppc_jit_interp_one
#undef main
#include "sysdeps.h"
#include "cpu/ppc/ppc-registers.hpp"
#include "guest_data_mmu_live_platform.h"
#include "ns_passive_caller_observer.h"
#include "ns_native_transition_observer.h"
#include <fstream>
#include <string>
#include <new>
#include <vector>
#include <libproc.h>
#include "fixture-identity.h"
#include "chain_core.hpp"
#define CHECK(x) do {if(!(x)){fprintf(stderr,"NATIVE-CHAIN FAIL %d %s\n",__LINE__,#x);exit(1);}}while(0)
static constexpr uint32_t E1=0xf0ff00,OUTER=0xf10000,E2=0xf10018,INNER=0xf104a8,W=0xf10604;
static const char *nonce,*cell;
static unsigned ordinal=0,writer_reads=0;
static bool adversary=false,inside_writer=false;
static std::ofstream ledger;
static void note(const char *,uint32_t,uint32_t=0,uint32_t=0);
static bool poll_control=false;
static void candidate(ns_chain::Kind,uint32_t,uint32_t=0,uint32_t=0,bool=false);
static ns_chain::Core *candidate_core,*gap_omission_mutant;
static uint64_t invocation=0,epoch=0;
static std::ofstream candidate_events;
static uint32_t actual_writer_opcode=0;
static ppc_jit_block compiled_blocks[4]{};
static uint32_t block_id(uint32_t pc){
    for(unsigned i=0;i<4;++i)if(pc>=compiled_blocks[i].ppc_start_pc&&pc<compiled_blocks[i].ppc_end_pc)return i+1;
    if(pc==W+4)return 1;CHECK(false);return 0;
}
static void clobber_volatile(){
    asm volatile("cmp xzr,xzr\n movi v16.16b,#91\n movi v17.16b,#92\n movi v18.16b,#93\n movi v19.16b,#94\n movi v20.16b,#95\n movi v21.16b,#96\n movi v22.16b,#97\n movi v23.16b,#98" ::: "cc","v16","v17","v18","v19","v20","v21","v22","v23");
}
class powerpc_cpu {
public:
    powerpc_registers r{};
    int current_execute_depth() const {return 1;}
    powerpc_registers &regs(){return r;}
    uint32_t pc(){return r.pc;}
    void writer(uint32_t);
};
#include "../passive-caller-native-fixture/program-scope-control.h"
#include "production-scope.inc"
static powerpc_cpu *fixture_cpu;
static void note(const char *kind,uint32_t pc,uint32_t op,uint32_t target) {
    const auto &tls=s_guest_data_mmu_cpu_tls;
    const auto &r=fixture_cpu->r;
    const uint32_t block=block_id(pc);
    ledger<<"{\"kind\":\""<<kind<<"\",\"ordinal\":"<<++ordinal
      <<",\"pc\":"<<pc<<",\"opcode\":"<<op<<",\"target\":"<<target
      <<",\"block_instance\":"<<block<<",\"scope\":"<<tls.scope_serial
      <<",\"cpu\":"<<tls.owner_cookie<<",\"lr\":"<<r.lr<<",\"sp\":"<<r.gpr[1]
      <<",\"msr\":"<<r.msr<<",\"sdr1\":"<<r.sdr1
      <<",\"run\":\""<<FIXTURE_RUN<<"\",\"pid\":"<<getpid()<<",\"nonce\":\""<<nonce<<"\",\"cell\":\""<<cell<<"\"}"<<std::endl;
}
static ns_chain::Identity actual_identity(){
    const auto &tls=s_guest_data_mmu_cpu_tls;
    return {tls.owner_cookie,std::hash<std::thread::id>{}(std::this_thread::get_id()),tls.scope_serial,1};
}
static const char *kind_name(ns_chain::Kind kind){
    switch(kind){case ns_chain::Kind::EDGE:return "EDGE";case ns_chain::Kind::ARRIVAL:return "ARRIVAL";
    case ns_chain::Kind::PRE:return "PRE";case ns_chain::Kind::POST_ASSIGN:return "POST_ASSIGN";
    case ns_chain::Kind::POST_NOTIFY:return "POST_NOTIFY";case ns_chain::Kind::GAP:return "GAP";
    default:CHECK(false);return "UNKNOWN";}
}
static void write_owner(std::ostream &out,ns_chain::Identity owner){
    out<<"{\"cpu\":"<<owner.cpu<<",\"thread\":"<<owner.thread<<",\"scope\":"<<owner.scope<<",\"depth\":"<<owner.depth<<"}";
}
static void candidate(ns_chain::Kind kind,uint32_t pc,uint32_t opcode,uint32_t target,bool taken){
    ns_passive_caller::ErrnoGuard guard;
    ns_chain::Event event{kind,actual_identity(),invocation,block_id(pc),1000+block_id(pc),epoch,pc,opcode,target,taken};
    // Separate raw candidate stream survives refusal; Core's bounded reduction
    // must not make later actual writer execution disappear from evidence.
    candidate_events<<"{\"kind\":\""<<kind_name(kind)<<"\",\"owner\":";write_owner(candidate_events,event.owner);
    candidate_events<<",\"invocation\":"<<event.invocation<<",\"instance\":"<<event.instance<<",\"decode\":"<<event.decode
      <<",\"epoch\":"<<event.epoch<<",\"pc\":"<<pc<<",\"opcode\":"<<opcode<<",\"target\":"<<target<<",\"taken\":"<<(taken?"true":"false")<<"}"<<std::endl;
    candidate_core->observe(event);
    // Deliberately broken adapter: omit the measured gap and its epoch. This
    // opposing control must falsely accept the executed adversary, demonstrating
    // why identical old numerical packets alone do not establish continuity.
    if(kind!=ns_chain::Kind::GAP){auto ignored=event;ignored.epoch=0;gap_omission_mutant->observe(ignored);}
}
static void begin_candidate(ns_chain::Core &core,ns_chain::Core &mutant,const std::string &dir){
    candidate_core=&core;gap_omission_mutant=&mutant;epoch=0;++invocation;
    ns_chain::Code codes[4];for(unsigned i=0;i<4;++i)codes[i]={i+1,i+1001,compiled_blocks[i].ppc_start_pc,compiled_blocks[i].ppc_end_pc};
    CHECK(core.begin(actual_identity(),invocation,codes,4));CHECK(mutant.begin(actual_identity(),invocation,codes,4));candidate_events.open(dir+"/candidate-events.jsonl");CHECK(candidate_events.good());
}
static void end_candidate(const std::string &dir){
    candidate_events.close();CHECK(candidate_events.good());std::ofstream meta(dir+"/candidate-meta.json");
    meta<<"{\"owner\":";write_owner(meta,actual_identity());meta<<",\"invocation\":"<<invocation<<",\"cpp_verdict\":\""<<candidate_core->verdict()<<"\",\"gap_omission_mutant_verdict\":\""<<gap_omission_mutant->verdict()<<"\",\"codes\":[";
    for(unsigned i=0;i<4;++i){if(i)meta<<",";meta<<"{\"instance\":"<<i+1<<",\"decode\":"<<i+1001<<",\"begin\":"<<compiled_blocks[i].ppc_start_pc<<",\"end\":"<<compiled_blocks[i].ppc_end_pc<<"}";}
    meta<<"]}"<<std::endl;
}
static paged_mmu_arch_state_t pml={};
static int pml_live_try_arch_state(paged_mmu_arch_state_t *s){*s=pml;return 1;}
static void pml_live_notify_sdr1(uint32_t s){CHECK(fixture_cpu->r.sdr1==s);note("PML_NOTIFY",W);pml.sdr1=s;++pml.mapping_generation;}
static bool PagedMmuEnabled(){return true;}
static bool nk_mmu_trace_enabled(){return false;}
static void nk_mmu_trace_record(int,uint32_t,uint32_t,uint32_t,uint32_t){CHECK(false);}
static constexpr int NK_MMU_MTSDR1=1;
namespace newsheep {namespace nkdr {namespace internal {
bool guest_isi_live_route_requested(){return false;}
}}}
static ns_passive_caller::Core *active_core;
static ns_passive_caller::Core &ns_passive_caller_core(){return *active_core;}
extern "C" int ns_passive_caller_armed(){return 1;}
static bool ns_passive_caller_read(void *,ns_passive_caller::Snapshot &);
#define ns_passive_caller_read production_reader
#define ns_passive_caller_native_record production_record
#include "production-adapter.inc"
#undef ns_passive_caller_read
#undef ns_passive_caller_native_record
static bool ns_passive_caller_read(void *c,ns_passive_caller::Snapshot &s){
    bool ok=production_reader(c,s);
    if(inside_writer){
        static const char *phases[]={"PRE_ASSIGN","POST_ASSIGN","POST_NOTIFY"};
        CHECK(writer_reads<3);note(phases[writer_reads],s.pc);
        const ns_chain::Kind kinds[]={ns_chain::Kind::PRE,ns_chain::Kind::POST_ASSIGN,ns_chain::Kind::POST_NOTIFY};
        candidate(kinds[writer_reads++],s.pc,actual_writer_opcode);
        if(writer_reads==1)CHECK(s.sdr1==0);else CHECK(s.sdr1==0xfe0001f);
    }
    return ok;
}
// The production record adapter's Reader binding is preserved. The wrapper
// records the actual callback independently before feeding the old observer.
extern "C" void ns_passive_caller_native_record(uint32_t site,uint32_t op,uint32_t lr,uint32_t target,int taken,int published,void *r){
    note("EDGE",site,op,target);production_record(site,op,lr,target,taken,published,r);
    candidate(ns_chain::Kind::EDGE,site,op,target,taken!=0);
    if(poll_control&&site==E1)fixture_cpu->r.spcflags.set(SPCFLAG_CPU_EXEC_RETURN);
    clobber_volatile();
}
// #2847 B-prime: the merged mtsdr1 notify gate also opens for NS_M18_XLATE and the handler
// flushes its TLB; both are inert (unarmed) in this fixture.
[[maybe_unused]] static volatile uint32_t ns_xlate_requested = 0;
[[maybe_unused]] static inline void ns_xlate_flush(const char *) {}
#include "production-bridge.inc"
#include "production-transition.inc"
void powerpc_cpu::writer(uint32_t opcode){
    const uint32_t s=r.gpr[(opcode>>21)&31];
    inside_writer=true;actual_writer_opcode=opcode;switch(powerpc_registers::SPR_SDR1){
#include "production-writer.inc"
      break;}}
    inside_writer=false;
}
extern "C" void ppc_jit_interp_one(uint32_t opcode,uint32_t pc){
    CHECK(pc==W&&opcode==0x7d9903a6&&fixture_cpu->r.pc==W);
    note("FALLBACK_WRITER",pc,opcode);fixture_cpu->writer(opcode);
    fixture_cpu->r.pc=pc+4;
}
// This is called ONLY by bytes inserted in the isolated emitter's common
// post-poll/pre-body entry. Its PC is compiled into that block, never copied
// from a pending expected target or supplied by a fixture dispatch loop.
extern "C" void ns_chain_fixture_arrive(uint32_t pc,uint32_t){
    CHECK(pc==E1||pc==OUTER||pc==INNER||pc==W);note("ARRIVAL",pc);
    if(pc!=E1)candidate(ns_chain::Kind::ARRIVAL,pc);
    if(pc==W&&adversary){
        // Explicit synthetic same-scope hidden transfer, no exception/RFI claim.
        // Injection restores synthetic numerical cells, never guest state.
        unsigned char saved[sizeof(powerpc_registers)];memcpy(saved,&fixture_cpu->r,sizeof saved);
        const uint32_t lr=fixture_cpu->r.lr,sp=fixture_cpu->r.gpr[1];
        fixture_cpu->r.lr^=0x100;fixture_cpu->r.gpr[1]^=0x40;
        note("SYNTHETIC_TRANSFER_GAP",pc);++epoch;candidate(ns_chain::Kind::GAP,pc);fixture_cpu->r.lr=lr;fixture_cpu->r.gpr[1]=sp;
        CHECK(memcmp(saved,&fixture_cpu->r,sizeof saved)==0);
    }
    clobber_volatile();
}
static void seed(powerpc_registers &r){
    for(unsigned i=0;i<32;++i){r.gpr[i]=0x10203040+i*0x103;r.fpr[i].d=1.125+i/32.0;}
    for(unsigned i=0;i<sizeof r.vr;++i)((uint8_t*)r.vr)[i]=uint8_t(i*7+13);
    r.gpr[12]=0xfe0001f;r.lr=0xf10900;r.ctr=5;r.cr.set(0xa56a0000);r.pc=E1;r.msr=0x02002000;r.sdr1=0;
    r.fpr[2].d=r.fpr[1].d; // FMR dirties native FP cache without changing expected numerical state.
    pml={};pml.msr=r.msr;r.spcflags.init();
}
static bool packet_sink(void *p,const char *b,size_t n){((std::ofstream*)p)->write(b,n);return bool(*(std::ofstream*)p);}
int main(int argc,char **argv){
    check_program_scope_dependency(guest_data_mmu_advance_scope_serial);
    CHECK(argc==3);nonce=argv[2];if(strlen(nonce)!=32||strcmp(nonce,FIXTURE_NONCE)!=0){fprintf(stderr,"FATAL_HARNESS_IDENTITY compiled nonce mismatch\n");return 4;}
    struct proc_bsdinfo info{};CHECK(proc_pidinfo(getpid(),PROC_PIDTBSDINFO,0,&info,sizeof info)==sizeof info);
    char executable[PROC_PIDPATHINFO_MAXSIZE]={};CHECK(proc_pidpath(getpid(),executable,sizeof executable)>0);
    std::ofstream identity(std::string(argv[1])+"/process-identity.json");
    identity<<"{\"pid\":"<<getpid()<<",\"start_sec\":"<<info.pbi_start_tvsec<<",\"start_usec\":"<<info.pbi_start_tvusec
      <<",\"nonce\":\""<<nonce<<"\",\"run\":\""<<FIXTURE_RUN<<"\",\"output\":\""<<argv[1]<<"\",\"executable\":\""<<executable<<"\"}"<<std::endl;identity.close();
    unsetenv("NS_NATIVE_TRANSITION_OBSERVER");unsetenv("NS_NATIVE_TRANSITION_NONCE");
    CHECK(ppc_jit_aarch64_init(1024));static uint8_t memory[0x20000]={};
    ppc_jit_aarch64_set_rom_range(0xf00000,sizeof memory,memory);
    auto put=[&](uint32_t pc,uint32_t op){write_be32(memory+pc-0xf00000,op);};
    put(E1,0x48000100);for(uint32_t pc=OUTER;pc<E2;pc+=4)put(pc,0x60000000);
    put(OUTER,0xfc400890); // real fmr f2,f1 before E2; dirty FP cache across callback.
    put(E2,0x48000490);put(INNER,0x4800015c);put(W,0x7d9903a6);
    // All compiled program bytes are immutable across every interleaved cell.
    auto &b=compiled_blocks;uint32_t pcs[]={W,INNER,OUTER,E1};
    std::ofstream instances(std::string(argv[1])+"/compiled-instances.jsonl");
    for(unsigned i=0;i<4;++i){CHECK(ppc_jit_aarch64_compile(pcs[i],memory,sizeof memory,&b[i]));CHECK(b[i].code&&b[i].complete);
        std::ofstream(std::string(argv[1])+"/block-"+std::to_string(pcs[i])+".bin",std::ios::binary).write((char*)b[i].code,b[i].code_size);
        instances<<"{\"instance\":"<<i+1<<",\"pc\":"<<pcs[i]<<",\"end_pc\":"<<b[i].ppc_end_pc<<",\"code\":"<<(uintptr_t)b[i].code<<",\"chain_code\":"<<(uintptr_t)b[i].chain_code<<",\"size\":"<<b[i].code_size<<",\"n_insns\":"<<b[i].n_insns<<",\"nonce\":\""<<nonce<<"\",\"run\":\""<<FIXTURE_RUN<<"\"}"<<std::endl;
    }
    std::vector<uint8_t> emitted[4];
    for(unsigned i=0;i<4;++i)emitted[i].assign((uint8_t*)b[i].code,(uint8_t*)b[i].code+b[i].code_size);
    powerpc_cpu cpu;fixture_cpu=&cpu;
    GuestDataMmuCpuExecutionScope scope(&cpu,&cpu.r);
    const char *cells[]={"positive1","adversary1","positive2","adversary2"};
    for(const char *name:cells){
        cell=name;adversary=std::string(cell).find("adversary")==0;ordinal=writer_reads=0;
        std::string dir=std::string(argv[1])+"/"+cell;CHECK(mkdir(dir.c_str(),0700)==0);
        ledger.open(dir+"/ledger.jsonl");CHECK(ledger.good());
        // Synthetic initialization of local fixture cells and PML dependency.
        // The real CPU pointer, thread, TLS scope and compiled code never reset.
        seed(cpu.r);ns_passive_caller::Core core;CHECK(core.configure("1",nonce));active_core=&core;
        ns_chain::Core chain,mutant;begin_candidate(chain,mutant,dir);
        unsigned char before[sizeof(powerpc_registers)];memcpy(before,&cpu.r,sizeof before);
        note("ENTER_NATIVE",E1);errno=ERANGE;
        ppc_jit_invoke((ppc_jit_entry_fn)(void*)b[3].code, &cpu.r);CHECK(errno==ERANGE);
        CHECK(writer_reads==3&&cpu.r.sdr1==0xfe0001f&&cpu.r.pc==W+4);
        unsigned char after[sizeof(powerpc_registers)];memcpy(after,&cpu.r,sizeof after);
        memcpy(after+offsetof(powerpc_registers,pc),before+offsetof(powerpc_registers,pc),4);
        memcpy(after+offsetof(powerpc_registers,sdr1),before+offsetof(powerpc_registers,sdr1),4);
        CHECK(memcmp(before,after,sizeof before)==0);
        note("DRAIN",cpu.r.pc);std::ofstream packet(dir+"/old-packet.jsonl");CHECK(core.finish(packet_sink,&packet));packet.flush();CHECK(packet.good());
        end_candidate(dir);
        CHECK(strcmp(chain.verdict(),adversary?"REFUSED_TRANSFER_GAP":"HOST_CHAIN_ONLY")==0);
        ledger.close();printf("{\"owner\":\"FIXTURE\",\"caller_ready\":false,\"runtime\":\"UNMEASURED\",\"pid\":%d,\"nonce\":\"%s\",\"cell\":\"%s\",\"state_equal\":true}\n",getpid(),nonce,cell);
    }
    // Opposing native control: E1 selects outer, but its completion callback
    // raises the real production entry-poll flag before the chained outer body.
    // The target-side arrival must be absent; pending target is insufficient.
    cell="poll-refused-target";adversary=false;poll_control=true;ordinal=writer_reads=0;
    std::string dir=std::string(argv[1])+"/"+cell;CHECK(mkdir(dir.c_str(),0700)==0);
    ledger.open(dir+"/ledger.jsonl");seed(cpu.r);ns_passive_caller::Core control;active_core=&control;CHECK(control.configure("1",nonce));
    ns_chain::Core chain_control,mutant_control;begin_candidate(chain_control,mutant_control,dir);
    note("ENTER_NATIVE",E1);ppc_jit_invoke((ppc_jit_entry_fn)(void*)b[3].code, &cpu.r);
    CHECK(cpu.r.pc==OUTER&&writer_reads==0&&ordinal==3);
    note("POLL_REFUSED_DRAIN",cpu.r.pc);end_candidate(dir);CHECK(strcmp(chain_control.verdict(),"REFUSED_COVERAGE")==0);ledger.close();
    std::ofstream packet(dir+"/old-packet.jsonl");CHECK(control.finish(packet_sink,&packet));
    for(unsigned i=0;i<4;++i)CHECK(memcmp(emitted[i].data(),b[i].code,b[i].code_size)==0);
    ppc_jit_aarch64_exit();
}
