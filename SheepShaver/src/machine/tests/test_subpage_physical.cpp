/* Actual extracted predicate -> scalar helper; not a generic PPC instruction,
 * CPU-owner fixture, publisher execution, or guest-reachability claim. */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>
#include <signal.h>
#if !defined(__aarch64__)
#error This fixture qualifies the arm64 physical codec, not Apple x86 apertures.
#endif
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using uintptr = uintptr_t;
static const size_t span = 0x110000;
static uint8 *allocate(size_t n) {
    void *p = mmap(NULL, n, PROT_READ|PROT_WRITE, MAP_ANON|MAP_SHARED, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); abort(); }
    return static_cast<uint8 *>(p);
}
// Shared only with the one refusal child, so its pre-abort writes remain visible.
static uint8 *physical = allocate(span), *emu = allocate(span), *tail = allocate(0x4000);
#define REAL_ADDRESSING 0
#define DIRECT_ADDRESSING 1
#define SHEEPSHAVER 1
#define SIZEOF_VOID_P 8
#define NATMEM_OFFSET ((uintptr)physical)
#include "cpu/vm.hpp"
#include "mmio_bus.h"
#include "machine_profile.h"
#include "machine_profile.cpp" // Real resolver/state, supplied profile without prefs startup.
#include "paged_mmu_live.h"
#include "vm_shadow_map.h"
#include "ppc_memory_realm.h"
#include "vm_data_realm.h"
#include "namespace_admission.h"
#include "ns_nk_copy_access.h"
#include "ns_nk_copy_dsisr_trace.h"
#include "actual_mac2host.inc"

bool g_paged_mmu_active = true;
extern "C" {
unsigned char *ns_vm_touch_bitmap = NULL;
uint32_t ns_vm_touch_pages = 0, ns_vm_touch_base = 0;
unsigned long long ns_vm_touch_marks = 0;
uint64 ns_m18_natmem_emu_base = reinterpret_cast<uintptr>(emu);
uint64 ns_m18_natmem_logical_base = 0;
volatile uint32 ns_m18_vm_shadow_active_flag = 0;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};
}
uint32 RAMBase = 0, RAMSize = span, ROMBase = 0x50000000;
static const uint32 ROM_SIZE = 0x400000;
struct powerpc_registers {}; // Opaque pointer only; no CPU execution/state model.
static void unavailable() { fputs("UNEXPECTED inactive dependency\n", stderr); abort(); }
static bool RomCompatIsV0227() { unavailable(); return false; }
static bool ns_opcode_test_v0227_data_mmu_scope_active() { return false; }
static bool ns_opcode_test_native_vector_scope_active() { return false; }
static bool ns_opcode_test_v0227_instruction_mmu_scope_active() { unavailable(); return false; }
namespace ns_nk_copy_access {
template<class... T> void admit_or_stop(T...) { unavailable(); }
template<class... T> void retry_attempt(T...) { unavailable(); }
template<class... T> void admit_variable_width_or_stop(T...) { unavailable(); }
template<class... T> void reject_partial_aperture_or_stop(T...) { unavailable(); }
}
namespace newsheep { namespace nkdr {
namespace internal { bool guest_dsi_live_route_enabled() { unavailable(); return false; } }
admission::SpanEvaluation guest_data_mmu_live_evaluate_span(uint32, uint32, VmDataAccessKind) {
    unavailable(); return {};
}
}}
// The actual read helper calls a diagnostic receipt even when disabled. Supply
// only its inactive contract; an armed diagnostic is an invalid fixture input.
static void ppc_data_first_interp_shadow_scalar_load_receipt(uint32, uint32, uint32,
    uint32, bool, uint64, const uint8 *, const NsVmArenaShadowByteRoute *) {
    if (getenv("NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD")) unavailable();
}
#include "actual_subpage.inc"

static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"FAIL line%d: %s\n",__LINE__,#x); exit(1); } } while(0)
static const uint32 pc = 0x68061474, dr1 = 0xd032;
static uint32 physical_read(uint32 a) { return vm_phys_read_memory_4(a); }
static void reset(bool mapped=true, bool gate=true) {
    memset(physical, 0xa6, span); memset(emu, 0x5c, span); memset(tail, 0x3d, 0x4000);
    emu[0xcb2] = 0; // Real admission samples this readable byte, not a stub.
    g_paged_mmu_active = gate;
    pml_live_reset(); pml_live_notify_msr(dr1);
    if (mapped) pml_record_of_map(pml_live(), 0x5000, 0x9000, 0x1000, 0);
    ns_m18_vm_shadow_geometry = {0x1000,0x5000,0x100000,0x105000,
        NS_VM_SHADOW_ACTIVE_SUBPAGE,0,reinterpret_cast<uintptr>(tail)};
    ns_m18_vm_shadow_active_flag = 1;
}
static void admission(uint32 ea, uint32 msr, VmDataAccessKind kind) {
    CHECK(!ppc_data_needs_canonical_dr1(NULL,pc,msr,ea,4,kind,false,0x90910000));
}
static void write(uint32 ea,uint32 msr,uint32 v,bool reverse=false) {
    admission(ea,msr,VM_DATA_WRITE);
    if(reverse) ppc_data_write_4_reversed(pc,msr,ea,v); else ppc_data_write_4(pc,msr,ea,v);
}
static uint32 read(uint32 ea,uint32 msr,bool reverse=false) {
    admission(ea,msr,VM_DATA_READ);
    return reverse ? ppc_data_read_4_reversed(pc,msr,ea) : ppc_data_read_4(pc,msr,ea);
}
static uint64 device_read(void *,uint32,unsigned) { unavailable(); return 0; }
static void device_write(void *,uint32,unsigned,uint64) { unavailable(); }

int main(int argc,char **argv) {
    setvbuf(stdout,NULL,_IONBF,0);
    struct rlimit no_core = {0,0}; setrlimit(RLIMIT_CORE,&no_core);
    const char *warning=NULL;
    const MachineConfigInputs inputs={"newworld",NULL,NULL};
    g_config=MachineConfigResolve(inputs,&warning);
    CHECK(!warning && MachineProfileIsNewWorld());
    CHECK(!NsNkCopyAccessRequested() && !NsNkCopyDsisrForceAdmitRequested());
    CHECK(!ns_m18_nk_namespace_early_authority_armed() && !ns_m18_htab_fault_armed());
    puts("ENTRY actual predicate/request/classifier -> actual scalar helper; NO generic PPC execution/publisher/guest");
    reset();
    NsVmShadowHostPlan plan = {};
    CHECK(NsVmShadowHostPlanFor(0x1000,0x5000,0x100000,0x1000,0x4000,&plan));
    CHECK(plan.kind == NS_VM_SHADOW_SUBPAGE_REQUIRED);
    CHECK(Mac2HostAddr(0x5020) == physical+0x9020);
    puts("EA-CODEC LIVE 5020 -> 9020 (real PML map/consult)");
    vm_phys_write_memory_4(0x5020,0x12345678);
    vm_phys_write_memory_4(0x9020,0x91a2b3c4);
    const uint32 observed = read(0x1020,dr1);
    write(0x1020,dr1,0x11223344);
    const uint32 a=physical_read(0x5020), b=physical_read(0x9020);
    printf("BODY READ actual=%08x required=12345678; WRITE PA5020=%08x PA9020=%08x required=11223344/91a2b3c4\n",observed,a,b);
    if(argc==2 && !strcmp(argv[1],"--expect-red")) {
        CHECK(observed==0x91a2b3c4 && a==0x12345678 && b==0x11223344);
        CHECK(emu[0x1020]==0x5c && tail[0]==0x3d);
        puts("RED CONFIRMED: wrong-source read and wrong-location write (conditional host composition)");
        return 0;
    }
    CHECK(argc==1); CHECK(observed==0x12345678 && a==0x11223344 && b==0x91a2b3c4);
    CHECK(Mac2HostAddr(0x5020)==physical+0x9020);
    for (int c=0;c<2;++c) {
        reset(c==0,c!=0); // mapping/gate-off; no mapping/gate-on identity.
        vm_phys_write_memory_4(0x5020,0x12345678);
        CHECK(read(0x1020,dr1)==0x12345678);
        write(0x1020,dr1,0x91a2b3c4); CHECK(physical_read(0x5020)==0x91a2b3c4);
        CHECK(physical_read(0x9020)==0xa6a6a6a6);
    }
    reset(); write(0x1020,dr1 & ~0x10u,0x12345678);
    CHECK(vm_do_read_memory_4((uint32 *)(emu+0x1020))==0x12345678);
    CHECK(read(0x1020,dr1 & ~0x10u)==0x12345678 && physical_read(0x5020)==0xa6a6a6a6);
    reset(); write(0x1020,dr1,0x91a2b3c4,true);
    CHECK(physical_read(0x5020)==0xc4b3a291);
    CHECK(read(0x1020,dr1,true)==0x91a2b3c4 && read(0x1020,dr1)==0xc4b3a291);
    CHECK(physical_read(0x9020)==0xa6a6a6a6);
    // Each independently expected four-byte span straddles one owner boundary.
    const uint32 boundaries[]={0xffe,0x100ffe,0x104ffe};
    for (uint32 ea:boundaries) {
        reset(); write(ea,dr1,0x11223344); CHECK(read(ea,dr1)==0x11223344);
        if(ea==0xffe) { CHECK(emu[0xffe]==0x11 && emu[0xfff]==0x22); CHECK(physical[0x5000]==0x33 && physical[0x5001]==0x44); }
        if(ea==0x100ffe) { CHECK(physical[0x104ffe]==0x11 && physical[0x104fff]==0x22); CHECK(tail[0]==0x33 && tail[1]==0x44); CHECK(emu[0x101000]==0x5c); }
        if(ea==0x104ffe) { CHECK(tail[0x3ffe]==0x11 && tail[0x3fff]==0x22); CHECK(emu[0x105000]==0x33 && emu[0x105001]==0x44); }
    }
    const uint32 starts[]={0x1000,0x101000,0x105000};
    for (uint32 ea:starts) {
        reset(); write(ea,dr1,0x91a2b3c4,true); CHECK(read(ea,dr1,true)==0x91a2b3c4);
        if(ea==0x1000) CHECK(physical_read(0x5000)==0xc4b3a291 && emu[ea]==0x5c);
        if(ea==0x101000) CHECK(vm_do_read_memory_4((uint32 *)tail)==0xc4b3a291 && physical_read(ea)==0xa6a6a6a6);
        if(ea==0x105000) CHECK(vm_do_read_memory_4((uint32 *)(emu+ea))==0xc4b3a291 && physical_read(ea)==0xa6a6a6a6);
    }
    reset(); write(0x101020,dr1,0x11223344);
    CHECK(vm_do_read_memory_4((uint32 *)(tail+0x20))==0x11223344);
    CHECK(physical_read(0x101020)==0xa6a6a6a6 && emu[0x101020]==0x5c);
    write(0x101020,dr1 & ~0x10u,0x91a2b3c4);
    CHECK(read(0x101020,dr1 & ~0x10u)==0x91a2b3c4);
    CHECK(vm_do_read_memory_4((uint32 *)(tail+0x20))==0x91a2b3c4 && physical_read(0x101020)==0xa6a6a6a6);
    for(int active=0;active<2;++active) {
        reset(); ns_m18_vm_shadow_active_flag=active;
        write(0xf20,dr1,0x11223344); CHECK(read(0xf20,dr1)==0x11223344);
        CHECK(vm_do_read_memory_4((uint32 *)(emu+0xf20))==0x11223344 && physical_read(0xf20)==0xa6a6a6a6);
    }
    reset(); ns_m18_vm_shadow_geometry.mode=NS_VM_SHADOW_ACTIVE_HOST_ALIAS;
    ns_m18_vm_shadow_geometry.ea=0; ns_m18_vm_shadow_geometry.pa=0x4000;
    ns_m18_vm_shadow_geometry.union_end=0x104000;
    // Supplied already-published alias: EMU base views physical+4000. This does
    // not execute Mach publication or establish real guest construction.
    ns_m18_natmem_emu_base=reinterpret_cast<uintptr>(physical+0x4000);
    write(0xf20,dr1,0x11223344); CHECK(physical_read(0x4f20)==0x11223344);
    CHECK(read(0xf20,dr1)==0x11223344 && physical_read(0xf20)==0xa6a6a6a6);
    ns_m18_natmem_emu_base=reinterpret_cast<uintptr>(emu);
    reset();
    MMIODevice dev={"later-body-byte",NULL,device_read,device_write,NULL};
    CHECK(MMIOBusRegister(0x5022,1,MMIO_TRAPPED,&dev)); MMIOBusActivate();
    CHECK(vm_is_mmio(0x5022) && !vm_is_mmio(0x5020));
    CHECK(ppc_data_mmio_span(0x1020,4,NULL)==MMIO_SPAN_ABSENT);
    const pid_t child=fork(); CHECK(child>=0);
    if(child==0) { write(0x1020,dr1,0x11223344); _exit(90); }
    int status=0; CHECK(waitpid(child,&status,0)==child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status)==SIGABRT);
    CHECK(physical_read(0x5020)==0xa6a6a6a6 && physical_read(0x9020)==0xa6a6a6a6);
    CHECK(emu[0x1020]==0x5c && tail[0]==0x3d);
    printf("GREEN PASS checks=%d; later-byte real MMIO SIGABRT child reaped, no prior writes\n",checks);
    munmap(physical,span); munmap(emu,span); munmap(tail,0x4000);
    return 0;
}
