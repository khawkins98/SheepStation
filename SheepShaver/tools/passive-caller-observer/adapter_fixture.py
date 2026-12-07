"""Generate a host fixture containing byte-exact production adapter/writer seams."""
def source(cpu_source):
    start = cpu_source.index('// This adapter samples named initialized registers')
    end = cpu_source.index('\n#endif\n\n/**\n *\tIllegal', start)
    adapter = cpu_source[start:end]
    start = cpu_source.index('static ns_native_transition::Core &ns_native_transition_core();')
    end = cpu_source.index('\n#endif\n\nvoid powerpc_cpu::set_msr_architectural', start)
    v1_adapter = cpu_source[start:end]
    start = cpu_source.index('case powerpc_registers::SPR_SDR1: {', cpu_source.index('void powerpc_cpu::execute_mtspr'))
    end = cpu_source.index('caller_writer.notified(caller_notify);', start) + len('caller_writer.notified(caller_notify);')
    writer = cpu_source[start:end]
    return r'''
#include "ns_passive_caller_observer.h"
#include "ns_native_transition_observer.h"
#include "paged_mmu.h"
#include <assert.h>
#include <new>
#include <stdlib.h>
#include <unistd.h>
#define SHEEPSHAVER 1
using uint32=uint32_t;
struct Cr { uint32_t value=0; uint32_t get() const {return value;} };
struct powerpc_registers {
    enum { SPR_SDR1=25 };
    uint32_t pc=0xf10604,lr=0xf1001c,ctr=0,msr=0,sdr1=0;
    uint32_t gpr[32]={},sr[16]={},bat[16]={}; Cr cr;
};
class powerpc_cpu {
public:
    powerpc_registers r;
    int depth=1;
    int current_execute_depth() const {return depth;}
    powerpc_registers &regs(){return r;}
    uint32_t pc(){return r.pc;}
    void writer(uint32_t opcode);
};
static thread_local powerpc_cpu *owner=nullptr;
static thread_local uint64_t serial=1;
static bool pml_available=true,notify_enabled=true,invalidate_final_read=false;
static unsigned reads=0;
static paged_mmu_arch_state_t pml={};
static int pml_live_try_arch_state(paged_mmu_arch_state_t *out) {if(!pml_available)return 0;*out=pml;if(++reads==3 && invalidate_final_read)++serial;return 1;}
[[maybe_unused]] static void pml_live_notify_sdr1(uint32_t s){pml.sdr1=s;++pml.mapping_generation;}
static bool PagedMmuEnabled(){return notify_enabled;}
// Inactive native-owner contract only; this is not a native CPU/device fixture.
static bool ns_core99_native_engine_active(){return false;}
// #2847 B-prime: the merged mtsdr1 notify gate also opens for NS_M18_XLATE and the
// handler flushes its TLB; both are inert (unarmed) in this fixture.
[[maybe_unused]] static volatile uint32_t ns_xlate_requested = 0;
[[maybe_unused]] static inline void ns_xlate_flush(const char *) {}
static bool nk_mmu_trace_enabled(){return false;}
static void nk_mmu_trace_record(int,uint32_t,uint32_t,uint32_t,uint32_t){assert(false);}
static constexpr int NK_MMU_MTSDR1=1;
namespace newsheep { namespace nkdr { namespace internal {
struct GuestDataMmuCpuSnapshot {uintptr_t owner_cookie=0;uint64_t scope_serial=0;};
static bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *s) {
    if (!owner) {
        return false;
    }
    s->owner_cookie = reinterpret_cast<uintptr_t>(owner);
    s->scope_serial = serial;
    return true;
}
static bool guest_data_mmu_live_matches_registers(const void *r,uintptr_t o,uint64_t s){
 return owner && r==&owner->r && o==reinterpret_cast<uintptr_t>(owner) && s==serial;}
static bool guest_dsi_live_route_enabled(){return false;}
static bool guest_isi_live_route_requested(){return false;}
}}}
''' + adapter + '\n' + v1_adapter + '\nvoid powerpc_cpu::writer(uint32_t opcode) {const uint32_t s=r.gpr[12]; switch(25) {\n' + writer + '\nbreak; } } }\n' + r'''
int main(int argc,char **argv){
 assert(argc==2);int mode=atoi(argv[1]);
 assert(setenv("NS_PASSIVE_CALLER_OBSERVER",mode==5?"0":"1",1)==0);
 assert(setenv("NS_PASSIVE_CALLER_NONCE","host_fixture_20261016",1)==0);
 unsetenv("NS_NATIVE_TRANSITION_OBSERVER");unsetenv("NS_NATIVE_TRANSITION_NONCE");
 powerpc_cpu cpu;owner=&cpu;cpu.r.gpr[12]=0xfe0001f;cpu.r.gpr[1]=0x1000;
 if(mode==1)pml_available=false;
 if(mode==2)notify_enabled=false;
 if(mode==6)invalidate_final_read=true;
 errno=E2BIG;
 cpu.writer(mode==4?0x60000000:0x7d9903a6);
 assert(cpu.r.sdr1==cpu.r.gpr[12] && errno==E2BIG);
 cpu.r.pc=0xf104a8;cpu.r.lr=0xf1001c;cpu.r.cr.value=0x20000000;
 if(mode!=6) ns_passive_caller_native_record(0xf10018,0x41820491,0x888,0xf104a8,1,1,mode==3?reinterpret_cast<void*>(1):&cpu.r);
 assert(errno==E2BIG);
 return 0;
}
'''
