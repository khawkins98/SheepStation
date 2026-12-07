#include "ns_m18_same_store_observer.h"
#include "ppc_memory_realm.h"
#include "guest_data_mmu_live.hpp"
#include "paged_mmu_live.h"
#include <cstring>

extern "C" uint64_t ns_m18_natmem_emu_base;

namespace ns_same_store {
static bool same_cpu(const newsheep::nkdr::internal::GuestDataMmuCpuSnapshot &a,
                     const newsheep::nkdr::internal::GuestDataMmuCpuSnapshot &b)
{
    return a.owner_cookie==b.owner_cookie && a.scope_serial==b.scope_serial &&
        a.state.msr==b.state.msr && a.state.sdr1==b.state.sdr1 &&
        !memcmp(a.state.sr,b.state.sr,sizeof(a.state.sr)) &&
        !memcmp(a.state.bat,b.state.bat,sizeof(a.state.bat));
}

void begin(Record &r, const Input &input)
{
    using namespace newsheep::nkdr;
    using namespace newsheep::nkdr::internal;
    r=Record{}; r.input=input; r.stage=Stage::Pending; r.htab_cached=-1;
    r.policy={PolicyStatus::Incomplete,VM_DATA_FATAL,Knowledge::RequiredUnavailable,
        Knowledge::RequiredUnavailable,Knowledge::RequiredUnavailable,Reason::MissingArena};
    r.walk.status=newsheep::admission::EvaluationStatus::InvalidInput;
    if (!guest_data_mmu_live_capture_cpu_snapshot(&r.cpu) ||
        !guest_data_mmu_live_matches_registers(input.registers,r.cpu.owner_cookie,r.cpu.scope_serial)) {
        r.failures|=Owner; return;
    }
    MMIOResolvedSpan span;
    const MMIOBusSpanClass mmio=mmio_bus_active
        ? MMIOBusClassifySpan(input.ea,4,&span) : MMIO_SPAN_ABSENT;
    r.htab_cached=ns_m18_htab_fault_cached_level();
    r.policy_attempted=true;
    r.policy=query_policy({input.pc,input.ea,4,false,ns_m18_natmem_emu_base!=0,mmio,r.htab_cached});
    if (r.policy.status!=PolicyStatus::Decisive) r.failures|=PolicyUnavailable;
    r.walk_attempted=true;
    r.walk=guest_data_mmu_live_evaluate_span(input.ea,4,VM_DATA_WRITE);
    if (r.walk.status!=newsheep::admission::EvaluationStatus::PermittedIdentity &&
        r.walk.status!=newsheep::admission::EvaluationStatus::PermittedTranslation &&
        r.walk.status!=newsheep::admission::EvaluationStatus::ArchitecturalFault)
        r.failures|=WalkUnavailable;
    GuestDataMmuCpuSnapshot current;
    if (!guest_data_mmu_live_capture_cpu_snapshot(&current) || !same_cpu(r.cpu,current) ||
        !guest_data_mmu_live_matches_registers(input.registers,r.cpu.owner_cookie,r.cpu.scope_serial))
        r.failures|=State;
    // Last guest reads before returning to the natural STR. These checked
    // physical endpoints are unrelated to the untrusted logged host address.
    for (unsigned i=0;i<4;++i) {
        if (guest_data_mmu_live_capture_be32_ram_word(0xf20u+4*i,&r.physical[i])) {
            r.before[i]=r.physical[i].value(); r.before_mask|=1u<<i;
        } else r.failures|=PhysicalBefore;
    }
}

void finish(Record &r, const Input &input)
{
    using namespace newsheep::nkdr::internal;
    if (r.stage!=Stage::Pending || r.input.registers!=input.registers ||
        r.input.site!=input.site || r.input.generation!=input.generation ||
        r.input.sequence!=input.sequence || r.input.ea!=input.ea ||
        r.input.destination!=input.destination || r.input.opcode!=input.opcode ||
        r.input.pc!=input.pc || r.input.value!=input.value || r.input.lane!=input.lane)
        r.failures|=Pair;
    GuestDataMmuCpuSnapshot current;
    if (!guest_data_mmu_live_matches_registers(input.registers,r.cpu.owner_cookie,r.cpu.scope_serial) ||
        !guest_data_mmu_live_capture_cpu_snapshot(&current) || !same_cpu(r.cpu,current))
        r.failures|=State;
    if (r.failures & (Owner|State|Pair)) { r.stage=Stage::Incomplete; return; }
    // Authenticate the bracket before attributing any after read to it.
    for (unsigned i=0;i<4;++i) {
        GuestDataMmuBe32RamWordReceipt after;
        if ((r.before_mask&(1u<<i)) &&
            guest_data_mmu_live_writable_ram_span_current(&r.physical[i].span()) &&
            guest_data_mmu_live_capture_be32_ram_word(0xf20u+4*i,&after)) {
            r.after[i]=after.value(); r.after_mask|=1u<<i;
        } else r.failures|=PhysicalAfter;
    }
    // Complete denotes the observation bracket only, never a direct-RAM
    // execution certificate: cold fault emulation/hot backpatch may intervene.
    r.stage=r.failures ? Stage::Incomplete : Stage::Complete;
}

size_t format_record(char *buffer,size_t capacity,const Record &r)
{
    size_t n=0; bool overflow=false;
    const auto put=[&](char c) { if(n<capacity) buffer[n++]=c; else overflow=true; };
    const auto text=[&](const char *s) { while(*s) put(*s++); };
    const auto field=[&](const char *name,uint64_t value) {
        text(" "); text(name); text("=0x");
        for(int shift=60;shift>=0;shift-=4) put("0123456789abcdef"[(value>>shift)&15]);
    };
    text("ROUTINGv1");
    field("gen",r.input.generation); field("seq",r.input.sequence); field("bracket_site",r.input.site);
    field("pc",r.input.pc); field("op",r.input.opcode); field("ea",r.input.ea);
    field("value",r.input.value); field("width",4); field("lane",r.input.lane);
    field("host",r.input.destination); field("stage",uint32_t(r.stage)); field("fail",r.failures);
    field("policy_attempted",r.policy_attempted); field("policy_status",uint32_t(r.policy.status));
    field("policy_realm",r.policy.realm); field("reason",uint32_t(r.policy.reason));
    field("mmu32_provenance",uint32_t(r.policy.mmu32));
    field("shadow_provenance",uint32_t(r.policy.shadow)); field("htab_provenance",uint32_t(r.policy.htab));
    field("htab_cached",uint64_t(int64_t(r.htab_cached)));
    field("walk_attempted",r.walk_attempted); field("walk_status",uint32_t(r.walk.status));
    field("walk_ranges",r.walk.range_count);
    for(unsigned i=0;i<r.walk.range_count && i<2;++i) {
        const auto status=r.walk.ranges[i].walk.status;
        const bool pa_valid=r.walk_attempted &&
            (status==PAGED_MMU_DATA_RESOLVED_REAL || status==PAGED_MMU_DATA_RESOLVED_BAT ||
             status==PAGED_MMU_DATA_RESOLVED_PTE);
        field(i ? "pa1_valid":"pa0_valid",pa_valid);
        if(pa_valid) field(i ? "pa1":"pa0",r.walk.ranges[i].walk.pa);
        field(i ? "walk1":"walk0",r.walk.ranges[i].walk.status);
    }
    field("owner",r.cpu.owner_cookie); field("scope_serial",r.cpu.scope_serial);
    field("msr",r.cpu.state.msr); field("sdr1",r.cpu.state.sdr1);
    static const char *const sr_names[]={"sr0","sr1","sr2","sr3","sr4","sr5","sr6","sr7","sr8","sr9","sr10","sr11","sr12","sr13","sr14","sr15"};
    static const char *const bat_names[]={"bat0","bat1","bat2","bat3","bat4","bat5","bat6","bat7","bat8","bat9","bat10","bat11","bat12","bat13","bat14","bat15"};
    for(unsigned i=0;i<16;++i) { field(sr_names[i],r.cpu.state.sr[i]); field(bat_names[i],r.cpu.state.bat[i]); }
    field("before_mask",r.before_mask); field("after_mask",r.after_mask);
    static const char *const before_names[]={"before0","before1","before2","before3"};
    static const char *const after_names[]={"after0","after1","after2","after3"};
    for(unsigned i=0;i<4;++i) { field(before_names[i],r.before[i]); field(after_names[i],r.after[i]); }
    text(" observation_scope=natural-word-lane direct_ram_execution=unproven intended_68k_authority=unproven\n");
    return overflow ? 0 : n;
}
}
