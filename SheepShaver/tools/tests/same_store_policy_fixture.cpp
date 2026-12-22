// Independent differential: actual observer query versus the actual classifier.
// Hidden alternatives below test pruning; they are not sampled guest inputs.
#include "ns_m18_same_store_observer.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace ns_same_store;
static unsigned checks, comparisons;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } ++checks; } while(0)
int main() {
    const uint32_t bases[]={0xf20u,0x68fecf20u};
    const MMIOBusSpanClass mmios[]={MMIO_SPAN_ABSENT,MMIO_SPAN_INVALID,MMIO_SPAN_RESOLVED};
    for (unsigned window=0;window<2;++window)
    for (unsigned offset=0;offset<16;++offset)
    for (uint32_t width : {1u,2u,4u,8u,16u,32u})
    for (int gate=-1;gate<=4;++gate)
    for (bool ready : {false,true})
    for (auto mmio:mmios)
    for (bool atomic : {false,true}) {
        Query q={0x68061414u,bases[window]+offset,width,atomic,ready,mmio,gate};
        const Query saved=q;
        Policy p=query_policy(q);
        CHECK(!memcmp(&q,&saved,sizeof(q)));
        const bool decisive_mmio=mmio!=MMIO_SPAN_ABSENT;
        const bool in_window=offset+width<=16;
        if(decisive_mmio) {
            CHECK(p.status==PolicyStatus::Decisive);
            CHECK(p.reason==Reason::MmioDecisive);
            CHECK(p.realm==(mmio==MMIO_SPAN_INVALID || atomic ? VM_DATA_FATAL:VM_DATA_MMIO_SLOW));
        } else if(!ready || !in_window || (window && (gate<0 || gate>=2))) {
            CHECK(p.status==PolicyStatus::Incomplete);
            CHECK(p.reason==(!ready?Reason::MissingArena:!in_window?Reason::OutsideWindows:
                              gate<0?Reason::GateUnresolved:Reason::GateOutsideDomain));
            if(ready && in_window) CHECK(p.htab==Knowledge::RequiredUnavailable);
            continue;
        } else {
            CHECK(p.status==PolicyStatus::Decisive && p.realm==VM_DATA_EMU_DIRECT);
            CHECK(p.reason==(window?Reason::HighGateInvariant:Reason::LowAperture));
            CHECK(p.mmu32==Knowledge::NotConsulted);
            CHECK(p.shadow==(window?Knowledge::OutcomeInvariant:Knowledge::NotConsulted));
            CHECK(p.htab==(window?Knowledge::Observed:Knowledge::NotConsulted));
        }
        // Cross varied real-classifier branches, including outcome-invariant
        // shadow alternatives, not only a zero-initialized happy request.
        for(unsigned hidden=0;hidden<128;++hidden) {
            VmDataRealmRequest r={};
            r.ea=q.ea; r.width=q.width; r.instruction_pc=q.pc;
            r.access=VM_DATA_WRITE; r.atomic=q.atomic; r.mmio=q.mmio;
            r.arena_context=q.emulator_ready; r.msr=(hidden&1)?0x10:0;
            r.arena_mmu32_available=hidden&2; r.arena_mmu32_enabled=hidden&4;
            r.logical_ready=hidden&8; r.dr1_bat_identity_span=hidden&16;
            r.shadow_active=hidden&32;
            r.shadow.mode=(hidden&64)?NS_VM_SHADOW_ACTIVE_SUBPAGE:NS_VM_SHADOW_ACTIVE_HOST_ALIAS;
            for(unsigned overlap=0;overlap<4;++overlap) {
                r.shadow.ea=overlap==0?0x300000u:overlap==1?q.ea:overlap==2?q.ea-0x100u:q.ea+2;
                r.shadow.pa=r.shadow.ea+0x4000u; r.shadow.size=0x100u;
                r.shadow.union_end=r.shadow.pa+r.shadow.size;
                r.arena_walk_htab=gate>=2 && r.shadow_active && ready;
                r.arena_walk_htab_packed=gate>=3;
                r.arena_walk_htab_shadow=gate>=4;
                CHECK(VmDataRealmClassify(r).kind==p.realm); ++comparisons;
            }
        }
    }
    for(auto base:bases) {
        VmDataRealmRequest r={};r.ea=base;r.width=4;r.instruction_pc=0x68061474;
        r.access=VM_DATA_WRITE;r.arena_context=true;r.mmio=MMIO_SPAN_ABSENT;
        CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
        CHECK(query_policy({r.instruction_pc,base,4,false,true,MMIO_SPAN_ABSENT,0}).realm==VM_DATA_EMU_DIRECT);
        r.mmio=MMIO_SPAN_RESOLVED;CHECK(VmDataRealmClassify(r).kind==VM_DATA_MMIO_SLOW);
        r.atomic=true;CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
        for(auto ea:{base-1,base+16}) {
            CHECK(query_policy({0x68061414u,ea,4,false,true,MMIO_SPAN_ABSENT,0}).reason==Reason::OutsideWindows);
        }
    }
    for(auto pc:{0x67fffffcu,0x68100000u,0x50061414u})
        CHECK(query_policy({pc,0xf20,4,false,true,MMIO_SPAN_ABSENT,0}).reason==Reason::MissingArena);
    for(auto width:{0u,33u})
        CHECK(query_policy({0x68061414,0xf20,width,false,true,MMIO_SPAN_RESOLVED,-1}).reason==Reason::InvalidSpan);
    CHECK(query_policy({0x68061414,0xfffffffeu,4,false,true,MMIO_SPAN_RESOLVED,-1}).reason==Reason::InvalidSpan);
    const auto invalid_mmio=query_policy({0x68061414,0xf20,4,false,true,static_cast<MMIOBusSpanClass>(99),0});
    CHECK(invalid_mmio.status==PolicyStatus::Incomplete && invalid_mmio.reason==Reason::InvalidMmioInput);
    printf("same-store independent policy PASS checks=%u classifier-comparisons=%u\n",checks,comparisons);
}
