/* Synthetic RAM/CPU publication -> actual production DMA callback. No PPC
 * opcode runner, ROM, media, guest process or live device/memory read. */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <algorithm>
#include <utility>
#include <initializer_list>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
// vm.hpp's x86 scalar path expects the platform byte-swap declarations.
#include <byteswap.h>
#endif
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using uintptr=uintptr_t;
static const uint32 kSize=0x80000, E=0x1000, P=0x21000, Q=0x41000;
static uint8 *allocate(size_t n) {
    void *p=mmap(nullptr,n,PROT_READ|PROT_WRITE,MAP_ANON|MAP_SHARED,-1,0);
    if(p==MAP_FAILED){perror("mmap");abort();}return static_cast<uint8 *>(p);
}
static uint8 *physical=allocate(kSize);
#define REAL_ADDRESSING 0
#define DIRECT_ADDRESSING 1
#define SHEEPSHAVER 1
#define SIZEOF_VOID_P 8
#define NATMEM_OFFSET ((uintptr)physical)
#include "cpu/vm.hpp"
#include "dev_dbdma.h"
#include "guest_data_mmu_live.hpp"
#include "guest_data_mmu_live_platform.h"
#include "core99_native_aperture.h"
#include "core99_native_route.hpp"
#include "core99_native_execution_live.hpp"
#include "paged_mmu_live.h"
#include "mmio_bus.h"
using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;
using namespace newsheep::core99;
using namespace newsheep::core99::internal;
static unsigned checks;
#define CHECK(x) do{++checks;if(!(x)){fprintf(stderr,"FAILED CONTROL line%d: %s\n",__LINE__,#x);abort();}}while(0)
static void unavailable(){fputs("UNEXPECTED inactive platform dependency\n",stderr);abort();}
uint32 RAMBase=0,RAMSize=kSize; uint8 *RAMBaseHost=physical;
bool g_paged_mmu_active=true;
extern "C" {
ns_lmwo_hook_fn ns_lmwo_hook_vm=nullptr;
unsigned char *ns_vm_touch_bitmap=nullptr;
uint32 ns_vm_touch_pages=0,ns_vm_touch_base=0;
unsigned long long ns_vm_touch_marks=0;
volatile uint32 ns_m18_vm_shadow_active_flag=0;
volatile uint32 ns_fl_hle_scope=0,ns_s1_low_armed=0;
uint64 ns_m18_natmem_emu_base=0;
uint32 ns_edp_redirect_live_edp=0;
uint32_t ns_kdp_inforec_alias_live_kdp=0;
uint32_t ns_irp_redirect_live_irp=0;
NsIrpRedirectStats ns_irp_redirect_stats={};
uint64 ns_edp_redirect_count[NS_EDP_REDIRECT_PATHS][2]={};
uint64 ns_edp_redirect_straddle[NS_EDP_REDIRECT_PATHS]={};
// This DMA fixture leaves EDP inactive. A Stage 6 rejection is unexpected.
bool ns_edp_stage6_armed=false;
[[noreturn]] void ns_edp_stage6_reject_span(uint32_t,uint64_t){abort();}
void ns_fl_hle_note(uint32,uint32){unavailable();}
// #1621 S3 / #2847 B-prime: XLATE stays unarmed here; every hook is unreachable.
volatile uint32 ns_xlate_hle_scope=0,ns_xlate_armed=0,ns_xlate_static_low_end=0x00bfc000u;
uint8 *ns_xlate_hle_host(uint32_t,uint32_t,uint32_t){unavailable();return nullptr;}
uint32_t ns_xlate_host_tail(uint32_t, void *){unavailable(); return 0;}
void ns_xlate_hle_bytes(uint32_t,uint8 *,size_t,int){unavailable();}
void ns_xlate_hle_copy(uint32_t,uint32_t,size_t){unavailable();}
void ns_xlate_host2mac_note(uint32_t){unavailable();}
void ns_xlate_outside_note(uint32_t,uint32_t,uint32_t,void *){unavailable();}
}
// Only the inactive diagnostic receipt contract is supplied. It produces no
// address, payload, permission or reservation answer. Armed hooks are invalid.
struct InactiveNote { int agent; uint32 ea,pa,width,pc; unsigned calls; } note={};
extern "C" void ns_lmwo_note(int agent,uint32 ea,uint32 pa,uint32 width,uint32 pc){
    if(getenv("NS_LOWMEM_WRITE_OBS") || ns_lmwo_hook_gdm || ns_lmwo_hook_vm)unavailable();
    note.agent=agent;note.ea=ea;note.pa=pa;note.width=width;note.pc=pc;++note.calls;
}
#include "actual_mac2host.inc"
#include "actual_ata_memory.inc"
static GuestDataMmuCpuSnapshot cpu;
static bool cpu_available=true;
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out){if(!cpu_available)return false;*out=cpu;return true;}
} } }
alignas(8) static uint8 rom[0x1000];
static void bat(unsigned pair,uint32 upper,uint32 lower){
    cpu.state.bat[8+pair*2]=upper;cpu.state.bat[9+pair*2]=lower;
    pml_live_notify_bat(536+pair*2,upper);pml_live_notify_bat(537+pair*2,lower);
}
static void architecture(bool identity){
    pml_live_reset();pml_set_phys_reader_flat(1);
    cpu=GuestDataMmuCpuSnapshot();cpu.owner_cookie=0x1234;cpu.scope_serial=1;cpu.pc=0x123000;
    cpu.state.msr=0x10;pml_live_notify_msr(cpu.state.msr);
    // Real BAT0: CPU publication E -> physical P. Real BAT1 reinterprets P as
    // a distinct EA -> Q only in the falsifying arm. No expected-result reader.
    bat(0,0x00000003,0x00020002);
    bat(1,0x00020003,identity?0x00020002:0x00040002);
}
static DataAccessRequest request(uint32 ea,unsigned width,bool write,uint64 value,GuestByteOrder order){
    DataAccessRequest r;r.kind=write?AccessKind::DataWrite:AccessKind::DataRead;
    r.source=GuestAddress::claim_effective(ea,write?AccessIntent::DataWrite:AccessIntent::DataRead);
    r.width=width;r.store_value=value;r.byte_order=order;r.fault_pc=cpu.pc;return r;
}
static void publish(uint32 ea,uint32 value){
    CHECK(classify_native_live(ea,4,true,cpu.pc,cpu.state.msr)==NativeGuard::CanonicalRequired);
    auto r=execute_native_live(request(ea,4,true,value,GuestByteOrder::LittleEndian));
    CHECK(r.status==DataTransactionStatus::Completed && r.witness.authenticated());
    CHECK(r.candidate.common.resolved_pa==P+(ea-E));
}
static void hex(const char *label,const uint8 *p){printf("%s=",label);for(unsigned i=0;i<16;++i)printf("%02x",p[i]);putchar('\n');}
static bool barrier(){return true;}
static bool supports(void*,uint32,unsigned,bool){unavailable();return false;}
static bool chip_read(void*,uint32,unsigned,uint64*){unavailable();return false;}
static bool chip_write(void*,uint32,unsigned,uint64){unavailable();return false;}
static bool ready(void*){return true;}
static uint64 ram_digest(){uint64 h=1469598103934665603ull;for(uint32 i=0;i<kSize;++i){h^=physical[i];h*=1099511628211ull;}return h;}
static void bounds_controls(DbdmaChannel &channel){
    const uint64 digest=ram_digest();
    uint8 before[16],buf[16];memcpy(before,physical+P,16);memset(buf,0x77,16);
    for(unsigned write=0;write<2;++write){
        for(auto span: {std::pair<uint32,size_t>(P,0),{P,65537},{kSize-8,16},{0xfffffff8,16},{RAMBase-1,16}}){
            CHECK((write?DbdmaWriteGuest(&channel,span.first,buf,span.second):DbdmaReadGuest(&channel,span.first,buf,span.second))==-1);
            CHECK(memcmp(before,physical+P,16)==0 && ram_digest()==digest);
            for(uint8 b:buf)CHECK(b==0x77);
        }
    }
    puts("BOUNDS CONTROLS PASS: refused spans leave RAM and buffer unchanged");
}
static void valid_bounds(DbdmaChannel &channel){
    // A literal full-allocation expectation also catches writes outside the
    // selected span, including the bytes below a nonzero main-RAM origin.
    uint8_t expected[kSize],buffer[65536],observed[65536];
    for(auto span: {std::pair<uint32,size_t>(RAMBase,1),{kSize-1,1},{P,65536}}){
        memcpy(expected,physical,kSize);
        for(size_t i=0;i<span.second;++i)buffer[i]=uint8_t(0x79+i*13);
        memcpy(expected+span.first,buffer,span.second);
        CHECK(DbdmaWriteGuest(&channel,span.first,buffer,span.second)==0);
        CHECK(memcmp(expected,physical,kSize)==0);
        memset(observed,0x33,sizeof observed);
        CHECK(DbdmaReadGuest(&channel,span.first,observed,span.second)==0);
        CHECK(memcmp(buffer,observed,span.second)==0);
        for(size_t i=span.second;i<sizeof observed;++i)CHECK(observed[i]==0x33);
    }
    puts("VALID BOUNDS PASS: first/last byte and 65536-byte transfer");
}
static void context_controls(DbdmaChannel &channel){
    // Publication was real E->P. Only the numeric-P CPU interpretation changes;
    // the physical allocation and DMA target remain identical in this process.
    uint8_t expected[kSize],buffer[16],observed[16];
    for(unsigned arm=0;arm<4;++arm){
        architecture(arm==0);
        if(arm==2){cpu.state.msr=0;pml_live_notify_msr(0);}
        g_paged_mmu_active=arm!=3;
        const uint32 translated=(arm==0||arm==2||arm==3)?P:Q;
        CHECK(Mac2HostAddr(P)==physical+translated);
        memcpy(expected,physical,kSize);
        for(unsigned i=0;i<16;++i)buffer[i]=uint8_t(0x40+arm*17+i);
        memcpy(expected+P,buffer,16);note={};
        CHECK(DbdmaWriteGuest(&channel,P,buffer,16)==0);
        CHECK(note.calls==1&&note.pa==P);
        CHECK(memcmp(expected,physical,kSize)==0);
        CHECK(DbdmaReadGuest(&channel,P,observed,16)==0);
        CHECK(memcmp(buffer,observed,16)==0);
        // Restore the genuine publication mapping before asking about E.
        g_paged_mmu_active=true;architecture(false);
        auto r=execute_native_live(request(E,4,false,0,GuestByteOrder::LittleEndian));
        CHECK(r.status==DataTransactionStatus::Completed&&r.witness.authenticated());
        CHECK(r.candidate.common.resolved_pa==P);
        CHECK(r.load_value==(uint32(buffer[0])|(uint32(buffer[1])<<8)|(uint32(buffer[2])<<16)|(uint32(buffer[3])<<24)));
        printf("CONTEXT PASS arm=%u CPU_numeric_P=%08x DMA_physical=%08x\n",arm,translated,P);
    }
}
int main(int argc,char **argv){
    CHECK(argc==2);
    const bool identity=!strcmp(argv[1],"identity");
    const bool nonzero=!strcmp(argv[1],"nonzero");
    const bool context=!strcmp(argv[1],"context");
    const bool bounds=!strcmp(argv[1],"bounds");
    CHECK(identity||nonzero||context||bounds||!strcmp(argv[1],"nonidentity"));
    if(nonzero||bounds){RAMBase=0x20000;RAMSize=kSize-RAMBase;RAMBaseHost=physical+RAMBase;}
    memset(physical,0xa6,kSize);memset(physical+Q,0x5c,16);
    // Register real canonical geometry over this fixture allocation; no injected
    // RAM endpoint or resolver supplies a desired DMA answer.
    GuestDataMmuPhysicalGeometry g;g.ram_count=1;
    g.ram[0]=GuestDataMmuPhysicalExtent(RAMBase,RAMSize,(uintptr)RAMBaseHost);
    g.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof rom,(uintptr)rom);
    CHECK(guest_data_mmu_live_register_geometry(g));
    void *bank=allocate(kCompatibilitySize);auto &ap=native_aperture();
    CHECK(ap.configure_backing((uintptr)bank,kCompatibilityBase,kCompatibilitySize,getpagesize()));
    CHECK(ap.set_execution_barrier(barrier));NativeDevice chip;chip.opaque=bank;chip.supports=supports;chip.read=chip_read;chip.write=chip_write;
    CHECK(ap.enable(chip));
    NativeExecutionBinding binding={physical,ready,ready,ready,nullptr};
    cpu_available=false;CHECK(bind_native_execution_owner(binding));cpu_available=true;
    architecture(identity);
    CHECK(pml_live_consult_ea(E)==P);CHECK(Mac2HostAddr(P)==physical+(identity?P:Q));
    printf("REAL RESOLVER E=%08x -> P=%08x; numeric-P-as-EA -> %08x; identity=%u\n",E,P,identity?P:Q,identity);
    // Independent LE descriptor: req16, INPUT_LAST/stream0, physical buffer5000.
    const uint8 expected[16]={0x10,0,0,0x30,0,0x50,0,0,0,0,0,0,0,0,0,0};
    publish(E,0x30000010);publish(E+4,0x00005000);publish(E+8,0);publish(E+12,0);
    CHECK(memcmp(physical+P,expected,16)==0);
    puts("NATIVE PUBLICATION PASS: actual classify/execute transaction, authenticated PA and independent LE bytes");
    hex("physical_P",physical+P);hex("decoy_Q",physical+Q);
    DbdmaChannel channel;DbdmaReset(&channel,DBDMA_ATA_CORE99_BASE);DbdmaBindMemory(&channel,ata_dbdma_memory,nullptr);
    if(bounds){bounds_controls(channel);valid_bounds(channel);}
    else if(context)context_controls(channel);
    if(bounds||context){
        cpu_available=false;CHECK(unbind_native_execution_owner());cpu_available=true;
        CHECK(ap.disable());CHECK(ap.reset());guest_data_mmu_live_reset_geometry();
        printf("RESULT GREEN case=%s controls=%u; synthetic component only, guest cause UNMEASURED\n",argv[1],checks);
        return 0;
    }
    uint8 observed[16];memset(observed,0xee,16);CHECK(DbdmaReadGuest(&channel,P,observed,16)==0);
    bool wrong_source=memcmp(observed,expected,16)!=0;hex("dma_observed",observed);
    uint8 replacement[16];for(unsigned i=0;i<16;++i)replacement[i]=0x70+i;
    uint8 priorQ[16];memcpy(priorQ,physical+Q,16);
    CHECK(DbdmaWriteGuest(&channel,P,replacement,16)==0);
    CHECK(note.calls==1 && note.agent==NS_LMWO_AGENT_DMA && note.ea==P && note.width==16 && note.pc==0);
    const bool wrong_telemetry=note.pa!=P;
    printf("INACTIVE DIAGNOSTIC scalar-only ea=%08x pa=%08x width=%u calls=%u\n",note.ea,note.pa,note.width,note.calls);
    bool wrong_write=memcmp(physical+P,replacement,16)!=0;
    hex("after_write_P",physical+P);hex("after_write_Q",physical+Q);
    const bool changed_decoy=memcmp(physical+Q,priorQ,16)!=0;
    auto readback=execute_native_live(request(E,4,false,0,GuestByteOrder::LittleEndian));
    CHECK(readback.status==DataTransactionStatus::Completed && readback.witness.authenticated());
    CHECK(readback.candidate.common.resolved_pa==P);
    const bool wrong_readback=readback.load_value!=0x73727170u;
    printf("NATIVE READBACK PA=%08x value=%08llx required=73727170\n",P,(unsigned long long)readback.load_value);
    const bool contract_failed=wrong_source||wrong_write||wrong_telemetry||changed_decoy||wrong_readback;
    cpu_available=false;CHECK(unbind_native_execution_owner());cpu_available=true;
    CHECK(ap.disable());CHECK(ap.reset());guest_data_mmu_live_reset_geometry();
    printf("RESULT %s wrong_source=%u wrong_write=%u wrong_telemetry=%u changed_decoy=%u wrong_readback=%u controls=%u; synthetic component only, guest cause UNMEASURED\n",contract_failed?"RED":"GREEN",wrong_source,wrong_write,wrong_telemetry,changed_decoy,wrong_readback,checks);
    return contract_failed?1:0;
}
