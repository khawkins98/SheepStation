// Counter/wiring fixture: actual extracted callback, real model, scripted
// snapshot outcomes. This is not snapshot-authority or native/guest acceptance.
#include "guest_data_mmu_live.hpp"
#include "ns_copy_call_window_model.h"
#include "ns_copy_call_counters.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
using namespace newsheep::nkdr;
using namespace newsheep::copywindow;
struct Cr { uint32_t value; uint32_t get() const { return value; } };
struct powerpc_registers { uint32_t gpr[32]; Cr cr; };
struct powerpc_cpu { unsigned depth; unsigned current_execute_depth() const { return depth; } };
static powerpc_cpu cpu;
static Model copy_call_model;
static Counters copy_call_counters[2][3];
static CopyCallSnapshot copy_call_entry;
static unsigned copy_call_canonical_size=6022,copy_call_canonical_origin;
static uint8_t copy_call_canonical[6038], source_bytes[848];
static uint64_t copy_call_nonce=1,copy_call_visits;
static unsigned copy_call_candidates,copy_call_matches,copy_call_refusals;
static bool copy_call_capped;
static int ns_copy_call_observer_on;
extern "C" { volatile uint32_t ns_m18_vm_shadow_active_flag; }
static const uint32_t ROMBase=0x50000000,ROM_SIZE=0x100000;
static bool rom_ok,custody_ok,full_source_changes;
static unsigned snapshot_calls,print_calls,checks;
static NativeCopyEntryDispositionStatus statuses[3];
static unsigned requested_sizes[3];
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"FAILED %d %s\n",__LINE__,#x); abort(); } ++checks; } while(0)
static bool RomCompatIsV0227() { return rom_ok; }
static uint32_t vm_phys_read_memory_4(uint32_t pc) {
    return pc==0x500f4e20?0x2c850080:pc==0x500f5080?0x4d820020:0x4e800020;
}
static void ns_copy_call_observer_init() {}
static void ns_copy_call_observer_invalidate(const char *) { copy_call_model.invalidate(); }
static void copy_call_print(const char *,uint32_t,uint32_t,uint32_t,uint32_t,const CopyCallSnapshot &) { ++print_calls; }
namespace newsheep { namespace nkdr {
NativeCopyEntryDispositionStatus guest_data_mmu_live_copy_call_snapshot(
    uint32_t source,uint32_t destination,unsigned size,CopyCallSnapshot *out) {
    CHECK(source==0x1000 && destination==0x4000);
    const unsigned index=snapshot_calls<3?snapshot_calls:2;
    if(snapshot_calls<3)requested_sizes[snapshot_calls]=size;
    ++snapshot_calls;*out=CopyCallSnapshot();
    const auto status=statuses[index];
    if(status!=NativeCopyEntryDispositionStatus::ObservedConsistent)return status;
    out->owner=reinterpret_cast<uintptr_t>(&cpu);out->scope=7;out->lr=0x3000;out->size=size;
    memcpy(out->source,source_bytes,size);
    if(full_source_changes && size!=64)memset(out->source,0x5a,size);
    return status;
}
namespace internal {
bool guest_data_mmu_live_matches_registers(const void *,uintptr_t,uint64_t) { return custody_ok; }
} } }
#include "copy_call_counter_adapter.inc"

static powerpc_registers reset() {
    copy_call_model=Model();copy_call_entry=CopyCallSnapshot();
    for(unsigned p=0;p<2;++p)for(unsigned l=0;l<3;++l)copy_call_counters[p][l]=Counters();
    copy_call_visits=copy_call_candidates=copy_call_matches=copy_call_refusals=0;
    copy_call_capped=false;ns_copy_call_observer_on=1;ns_m18_vm_shadow_active_flag=0;
    cpu.depth=1;rom_ok=custody_ok=true;full_source_changes=false;snapshot_calls=print_calls=0;
    memset(requested_sizes,0,sizeof(requested_sizes));
    memset(copy_call_canonical,0,sizeof(copy_call_canonical));
    for(unsigned i=0;i<256;++i)copy_call_canonical[i]=uint8_t(i+1);
    memcpy(source_bytes,copy_call_canonical,sizeof(source_bytes));
    for(auto &s:statuses)s=NativeCopyEntryDispositionStatus::ObservedConsistent;
    powerpc_registers r={};r.gpr[3]=0x1000;r.gpr[4]=0x4000;r.gpr[5]=129;return r;
}
static void entry(powerpc_registers &r,unsigned lane=0) { ns_copy_call_observe(&r,0x500f4e20,0x2c850080,lane); }
static void conserved() {
    for(unsigned p=0;p<2;++p)for(unsigned l=0;l<3;++l)CHECK(copy_call_counters[p][l].conserved());
}
int main() {
    unsetenv("NS_TEST_COPY_CALL_HOOK");unsetenv("NS_TEST_JIT");
    auto r=reset();ns_copy_call_observer_on=0;entry(r);
    CHECK(snapshot_calls==0 && copy_call_visits==0);conserved();
    r=reset();ns_copy_call_observe(&r,0x500f4e24,0x60000000,0);
    CHECK(snapshot_calls==0 && copy_call_visits==0);conserved();
    r=reset();rom_ok=false;entry(r);
    CHECK(copy_call_counters[0][0].site_auth[0]==1 && copy_call_refusals==1 && snapshot_calls==0);conserved();
    r=reset();r.gpr[5]=128;entry(r);r.gpr[5]=65537;entry(r);
    r.gpr[5]=129;r.gpr[3]=0xfffffff0;entry(r);r.gpr[3]=r.gpr[4];entry(r);
    CHECK(copy_call_visits==4 && copy_call_candidates==0 && snapshot_calls==0);
    for(unsigned i=0;i<4;++i)CHECK(copy_call_counters[0][0].cheap[i]==1);conserved();
    // Every returned status, including an unknown future status, is retained.
    for(unsigned s=1;s<=10;++s) {
        r=reset();ns_m18_vm_shadow_active_flag=1;statuses[0]=static_cast<NativeCopyEntryDispositionStatus>(s);entry(r,1);
        const auto &c=copy_call_counters[1][1];
        CHECK(c.prefilter_attempts==1 && c.prefilter_status[s]==1 && snapshot_calls==1);
        CHECK(requested_sizes[0]==64 && c.full_attempts==0 && copy_call_refusals==1);conserved();
    }
    r=reset();memset(source_bytes,0x5a,sizeof(source_bytes));entry(r);
    CHECK(copy_call_counters[0][0].prefix[0]==1 && snapshot_calls==1 && copy_call_refusals==0);conserved();
    r=reset();memcpy(copy_call_canonical+1000,copy_call_canonical,64);entry(r);
    CHECK(copy_call_counters[0][0].prefix[1]==1 && snapshot_calls==1 && copy_call_refusals==0);conserved();
    for(unsigned s=1;s<=10;++s) {
        r=reset();statuses[1]=static_cast<NativeCopyEntryDispositionStatus>(s);entry(r);
        const auto &c=copy_call_counters[0][0];
        CHECK(c.prefix[2]==1 && c.full_attempts==1 && c.full_status[s]==1);
        CHECK(snapshot_calls==2 && requested_sizes[0]==64 && requested_sizes[1]==129);
        CHECK(c.custody==0 && c.model_refused==0 && copy_call_refusals==1);conserved();
    }
    r=reset();custody_ok=false;entry(r);
    CHECK(copy_call_counters[0][0].custody==1 && copy_call_counters[0][0].full_status[0]==1);
    CHECK(snapshot_calls==2 && copy_call_model.phase==idle && copy_call_refusals==1);conserved();
    r=reset();cpu.depth=0;entry(r);
    CHECK(copy_call_counters[0][0].model_refused==1 && copy_call_matches==0 && snapshot_calls==2);conserved();
    r=reset();full_source_changes=true;entry(r);
    CHECK(copy_call_counters[0][0].model_refused==1 && snapshot_calls==2);conserved();
    r=reset();entry(r);
    CHECK(copy_call_counters[0][0].matched==1 && copy_call_matches==1 && copy_call_model.phase==pending);
    ns_copy_call_observe(&r,0x500f5080,0x4d820020,0); // Untaken: no new read.
    CHECK(snapshot_calls==2 && copy_call_model.phase==pending);
    ns_copy_call_observe(&r,0x500f5098,0x4e800020,0);
    CHECK(snapshot_calls==3 && print_calls==2 && copy_call_model.phase==pre_return);
    CHECK(copy_call_counters[0][0].endpoint_status[0]==1);conserved();
    r=reset();entry(r);statuses[2]=NativeCopyEntryDispositionStatus::Changed;
    ns_copy_call_observe(&r,0x500f5098,0x4e800020,0);
    CHECK(copy_call_counters[0][0].endpoint_status[3]==1 && copy_call_model.phase==incomplete);conserved();
    r=reset();statuses[0]=NativeCopyEntryDispositionStatus::BackendFailure;entry(r);
    ns_m18_vm_shadow_active_flag=1;statuses[1]=NativeCopyEntryDispositionStatus::Unavailable;entry(r,1);
    CHECK(copy_call_counters[0][0].prefilter_status[9]==1 && copy_call_counters[1][1].prefilter_status[1]==1);
    CHECK(copy_call_counters[0][1].visits==0 && copy_call_counters[1][0].visits==0);conserved();
    r=reset();statuses[0]=NativeCopyEntryDispositionStatus::BackendFailure;entry(r,7);
    CHECK(copy_call_counters[0][2].prefilter_status[9]==1);conserved();
    // Failed attempts still consume the original finite cap. Tiny copies do not.
    r=reset();for(auto &s:statuses)s=NativeCopyEntryDispositionStatus::BackendFailure;
    for(unsigned i=0;i<16384;++i)entry(r);
    CHECK(snapshot_calls==16384 && copy_call_candidates==16384 && !copy_call_capped);
    entry(r);CHECK(snapshot_calls==16384 && copy_call_capped && copy_call_counters[0][0].after_cap==1);
    r.gpr[5]=1;entry(r);CHECK(snapshot_calls==16384 && copy_call_counters[0][0].cheap[0]==1);conserved();
    printf("COPY-CALL-COUNTERS PASS checks=%u actual_callback=1 provider=SCRIPTED guest=UNRUN\n",checks);
}
