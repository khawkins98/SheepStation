/* Synthetic backing distinguishes actual selected accessor paths. These are
 * boundary stubs, never a simulated guest or current ROM identity. */
typedef uint8_t uint8;typedef uint16_t uint16;typedef uint32_t uint32;typedef uint64_t uint64;
/* #1620 forge EDP redirect seam at the top of ppc_data_shadow_address: boundary state
 * only, held INACTIVE (live pages 0), so every route below is exercised exactly as with the
 * gates off. The redirected branch itself is covered by test_edp_redirect. */
#include "edp_redirect.h"
typedef uintptr_t uintptr;static const uintptr VMBaseDiff=0;
uint32_t ns_edp_redirect_live_edp=0;
uint64_t ns_edp_redirect_count[NS_EDP_REDIRECT_PATHS][2],ns_edp_redirect_straddle[NS_EDP_REDIRECT_PATHS];
bool ns_edp_stage6_armed=false;
[[noreturn]] void ns_edp_stage6_reject_span(uint32_t,uint64_t){abort();}
/* #2871 Coherent VM-on KDP InfoRecord alias seam at the top of ppc_data_shadow_address:
 * boundary state only, held INACTIVE (live_kdp 0), so every route below is exercised
 * unchanged. The alias mapping itself is covered by test_kdp_inforec_alias. */
#include "ns_kdp_inforec_alias.h"
uint32_t ns_kdp_inforec_alias_live_kdp=0;
/* #2927/#2871 WP3-K Stage 8 IRP XLATE aperture redirect seam at the top of
 * ppc_data_shadow_address: boundary state only, held INACTIVE (live_irp 0),
 * so every route below is exercised unchanged. The redirect mapping itself
 * is covered by test_irp_redirect. */
#include "ns_irp_redirect.h"
uint32_t ns_irp_redirect_live_irp=0;
NsIrpRedirectStats ns_irp_redirect_stats={};
/* #2041 IRP-alias collateral route in ppc_data_shadow_address: boundary state only, held
 * INACTIVE (unpublished record), so every route below is exercised exactly as with no
 * widened IRP alias. The collateral verdicts are covered by test_vm_data_realm and
 * test_host_subpage_alias. */
#include "vm_irp_aperture.h"
/* Block linkage-spec form: GCC's -Werror rejects `extern "C" T x = {};` as
 * "initialized and declared extern"; inside a block it is a plain definition. */
extern "C" {
NsVmAliasCollateral ns_m18_irp_collateral={};
volatile uint64_t ns_m18_irp_collateral_routes[2]={};
}
static bool source_newworld=true,source_mmio=false,source_subpage=false;
static unsigned source_direct_reads,source_fallback_reads;
static bool MachineProfileIsNewWorld(){return source_newworld;}
static uint32 pml_live_consult_ea(uint32 ea){return ea;}
static bool ppc_data_mmio_read(uint32,uint32,uint32,unsigned,bool,uint64 *v){if(!source_mmio)return false;*v=0x55;return true;}
static bool ppc_data_mmio_write(uint32,uint32,unsigned,bool,uint64){return source_mmio;}
static bool ppc_data_arena_shadow_read(uint32,uint32,uint32,unsigned,bool,uint64 *v){if(!source_subpage)return false;*v=0x66;return true;}
static bool ppc_data_arena_shadow_write(uint32,uint32,uint32,unsigned,bool,uint64){return source_subpage;}
static uint32 source_read(uintptr_t host,unsigned n,bool reverse){
    ++source_direct_reads;assert(host>=ns_m18_natmem_emu_base && host+n<=ns_m18_natmem_emu_base+sizeof(ram));
    unsigned off=host-ns_m18_natmem_emu_base;uint32 v=0;
    for(unsigned i=0;i<n;++i){v=(v<<8)|ram[off+(reverse?n-i-1:i)];}
    return v;
}
static void source_write(uintptr_t host,unsigned n,uint32 v,bool reverse){
    assert(host>=ns_m18_natmem_emu_base && host+n<=ns_m18_natmem_emu_base+sizeof(ram));
    unsigned off=host-ns_m18_natmem_emu_base;
    for(unsigned i=0;i<n;++i)ram[off+(reverse?i:n-i-1)]=(uint8)(v>>(8*i));
}
#define SOURCE_PRIMITIVES(S,T) \
inline uint32 vm_do_read_memory_##S(T *p){return source_read((uintptr_t)p,S,false);} \
inline uint32 vm_do_read_memory_##S##_reversed(T *p){return source_read((uintptr_t)p,S,true);} \
inline uint32 vm_read_memory_##S(uint32){++source_fallback_reads;return 0x33;} \
inline uint32 vm_read_memory_##S##_reversed(uint32){++source_fallback_reads;return 0x33;} \
inline void vm_do_write_memory_##S(T *p,uint32 v){source_write((uintptr_t)p,S,v,false);} \
inline void vm_do_write_memory_##S##_reversed(T *p,uint32 v){source_write((uintptr_t)p,S,v,true);} \
inline void vm_write_memory_##S(uint32,uint32){} \
inline void vm_write_memory_##S##_reversed(uint32,uint32){}
SOURCE_PRIMITIVES(1,uint8)
SOURCE_PRIMITIVES(2,uint16)
SOURCE_PRIMITIVES(4,uint32)
/* The fallback stubs have no backing word. Keep the receipt overloads distinct
 * from the ordinary calls so the extracted accessors exercise both contracts. */
inline uint32 vm_read_memory_4(uint32 ea,const void **served){*served=nullptr;return vm_read_memory_4(ea);}
inline void vm_write_memory_4(uint32 ea,uint32 value,const void **served){*served=nullptr;vm_write_memory_4(ea,value);}
/* The extracted resolver is tested with diagnostic observers off. Its new
 * shadow-access census is owned by the full emulator and has separate live
 * phase witnesses; this fixture supplies only the disabled boundary so route
 * mutations still compile the actual resolver and cannot alter guest data. */
static uint64_t s_shadow_access_interp_address[2];
static inline bool ns_shadow_access_interp_enabled() { return false; }
/* The candidate journal has its own production-endpoint fixture. Keeping it
 * off here preserves every selected-pointer/flat-read route mutation. */
struct NsVmArenaShadowByteRoute;
static inline bool ns_lodr_value_enabled() { return false; }
static inline void ns_lodr_value_return(uint32,uint32,uint32,uint32,bool,uint64,
    const uint8 *,uint8 *const *,const NsVmArenaShadowByteRoute *) {}
/* ACTUAL_SOURCE_ACCESSORS */
static void source_ready(){
    selection_reset();s_selection_state=-1;ns_selection_arm("0","1");assert(s_selection.source_mode && s_selection_state==1);
    memcpy(source_earlier_emu,ns_source_earlier_pin,48);memcpy(source_earlier_rom,ns_source_earlier_pin,48);
    memcpy(source_target_emu,ns_source_target_pin,16);memcpy(source_target_rom,ns_source_target_pin,16);
    s_vm_cont.n=2;s_vm_cont.anchors=2;s_vm_cont.window[1].n=1;
    NsContEvent &a=s_vm_cont.window[1].event[0];a.answer_state=NS_CONT_BRIDGE;a.returned_witness=99;
    a.owner_ok=a.bytes_ok=a.caller_ok=a.a0_ok=1;
    source_newworld=true;source_mmio=source_subpage=false;source_direct_reads=source_fallback_reads=0;
    ns_m18_vm_shadow_active_flag=1;ns_m18_vm_shadow_geometry={0x2000,0x3000,0x2000,0x5000,NS_VM_SHADOW_ACTIVE_HOST_ALIAS,0,0};
}
static void source_controls(){
    source_ready();
    const uint32 pc=0x68001000,msr=0xd032,ea=0x100;
    ppc_data_write_1(pc,msr,ea,0x12);assert(ppc_data_read_1(pc,msr,ea)==0x12);
    ppc_data_write_1_reversed(pc,msr,ea,0x34);assert(ppc_data_read_1_reversed(pc,msr,ea)==0x34);
    ppc_data_write_2(pc,msr,ea,0x1234);assert(ppc_data_read_2(pc,msr,ea)==0x1234);
    ppc_data_write_2_reversed(pc,msr,ea,0x5678);assert(ppc_data_read_2_reversed(pc,msr,ea)==0x5678 && ram[ea]==0x78);
    ppc_data_write_4(pc,msr,ea,0x12345678);assert(ppc_data_read_4(pc,msr,ea)==0x12345678);
    ppc_data_write_4_reversed(pc,msr,ea,0xabcdef01);assert(ppc_data_read_4_reversed(pc,msr,ea)==0xabcdef01 && ram[ea]==1);
    // A completed direct word reports the pointer used; device, shadow and
    // fallback routes cannot inherit a pointer from an earlier operation.
    const void *served=(const void *)1;
    ppc_data_write_4(pc,msr,ea,0x12345678,&served);
    assert(served==(const void *)(ns_m18_natmem_emu_base+ea));
    served=(const void *)1;
    assert(ppc_data_read_4(pc,msr,ea,&served)==0x12345678);
    assert(served==(const void *)(ns_m18_natmem_emu_base+ea));
    for(unsigned route=0;route<3;++route){
        source_mmio=route==0;source_subpage=route==1;source_newworld=route!=2;
        served=(const void *)1;
        assert(ppc_data_read_4(pc,0,ea,&served)==(route==0?0x55u:route==1?0x66u:0x33u));
        assert(!served);
        served=(const void *)1;ppc_data_write_4(pc,0,ea,0,&served);assert(!served);
    }
    source_ready();powerpc_registers r={};r.gpr[24]=0x50066670;r.gpr[1]=0x2000;r.gpr[27]=0xaf0;r.msr=0xd032;
    uint64_t t=ns_selection_before(&r,0x68001000,0xa09b0000,1);assert(t && s_selection.events[0].source_entry==1);
    ram[0xaf0]=0x12;ram[0xaf1]=0x34;r.gpr[4]=ppc_data_read_2(0x68001000,r.msr,0xaf0);
    ns_selection_after(t,&r,0x68001004,1);NsSelectionPair &p=s_selection.events[0].pairs[0];
    assert(r.gpr[4]==0x1234 && source_direct_reads==1 && !source_fallback_reads);
    assert(ns_source_access_status(p)==1 && p.access[0].reason==NS_SOURCE_ARENA_EMU && p.access[0].pointer==ns_m18_natmem_emu_base+0xaf0);
    p.access_n=0;assert(ns_source_access_status(p)==2);p.access_n=1;p.access_overflow=1;assert(ns_source_access_status(p)==3);p.access_overflow=0;
    p.access[0].ea^=2;assert(ns_source_access_status(p)==4);p.access[0].ea^=2;p.state=0;assert(ns_source_access_status(p)==5);p.state=1;
    // Target alone must not start the32-tail and truncate the known68-callback gap.
    r.gpr[24]=0x502fcf08;
    for(unsigned i=0;i<68;++i){t=ns_selection_before(&r,0x68001000,0x60000000,1);ns_selection_after(t,&r,0x68001004,1);}
    assert(s_selection.active && s_selection.events[0].target_seen && !s_selection.events[0].selection_seen);
    r.gpr[24]=0x500049c2;t=ns_selection_before(&r,0x68001000,0x60000000,1);ns_selection_after(t,&r,0x68001004,1);
    r.gpr[24]=0x50010000;for(unsigned i=0;i<32;++i){t=ns_selection_before(&r,0x68001000,0x60000000,1);ns_selection_after(t,&r,0x68001004,1);}
    assert(!s_selection.active && s_selection.events[0].end==1);
    source_ready();s_vm_cont.window[1].event[0].answer_state=NS_CONT_PENDING;r.gpr[24]=0x50066670;
    assert(!ns_selection_before(&r,0x68001000,0x60000000,1) && !s_selection.entries && s_selection.source_anchor_wait);
    source_ready();source_target_emu[0]^=1;assert(!ns_selection_before(&r,0x68001000,0x60000000,1));assert(s_selection.rejected==1);
    source_ready();r.gpr[24]=0x502fcf08;t=ns_selection_before(&r,0x68001000,0xa09b0000,1);assert(t && s_selection.events[0].source_entry==2);
    source_subpage=true;r.gpr[4]=ppc_data_read_2(0x68001000,r.msr,0xaf0);ns_selection_after(t,&r,0x68001004,1);
    assert(r.gpr[4]==0x66 && !source_direct_reads && ns_source_access_status(s_selection.events[0].pairs[0])==2);
    source_ready();t=ns_selection_before(&r,0x68001000,0xa09b0000,1);source_newworld=false;
    r.gpr[4]=ppc_data_read_2(0x68001000,0,0xaf0);ns_selection_after(t,&r,0x68001004,1);
    assert(r.gpr[4]==0x33 && source_fallback_reads==1 && s_selection.events[0].pairs[0].access[0].reason==NS_SOURCE_FALLBACK);
    // TLS must exclude an unrelated thread even while the CPU pair is open.
    source_ready();t=ns_selection_before(&r,0x68001000,0xa09b0000,1);
    std::thread other([&](){(void)ppc_data_read_2(0x68001000,r.msr,0xaf0);});other.join();
    assert(!s_selection.events[0].pairs[0].access_n);
    (void)ppc_data_read_2(0x68001000,r.msr,0xaf0);ns_selection_after(t,&r,0x68001004,1);
    assert(s_selection.events[0].pairs[0].access_n==1);
    // Actual resolver branches; these calls are PRE_ACCESS, with no dereference.
    source_ready();t=ns_selection_before(&r,0x68001000,0xa09b0000,1);
    (void)ppc_data_shadow_address(0x50000000,0,0x100,2);
    (void)ppc_data_shadow_address(0x50000000,0,0x68ffe000,4);
    ns_m18_vm_shadow_geometry={0x2000,0x2010,0x100,0x2110,NS_VM_SHADOW_ACTIVE_SUBPAGE,0,0x300000000ULL};
    (void)ppc_data_shadow_address(0x68001000,0x10,0x2100,4);
    const NsSelectionPair &routes=s_selection.events[0].pairs[0];
    assert(routes.access_n==3 && routes.access[0].reason==NS_SOURCE_LOWMEM && routes.access[1].reason==NS_SOURCE_FORGE);
    assert(routes.access[2].reason==NS_SOURCE_TAIL && routes.access[2].pointer==0x300000000ULL);
    (void)ppc_data_shadow_address(0x68001000,0,0x2100,4);
    assert(routes.access[3].reason==NS_SOURCE_ARENA_EMU && routes.access[3].pointer==ns_m18_natmem_emu_base+0x2100);
    (void)ppc_data_shadow_address(0x68001000,0x10,0x2102,4);
    assert(routes.access_n==4 && routes.access_overflow==1);
    ns_selection_after(t,&r,0x68001004,1);assert(ns_source_access_status(routes)==3);
    source_ready();s_selection_state=-1;ns_selection_arm("1","1");assert(s_selection_state==0);
    // Full source-mode formatter, not the old selection-only output bound.
    source_ready();NsSelectionEvent &e=s_selection.events[0];e.n=NS_SELECTION_STEPS;e.admitted=1;e.end=2;e.source_entry=1;
    for(unsigned j=0;j<e.n;++j){NsSelectionPair &p=e.pairs[j];p.token=p.owner=UINT64_MAX;p.route=UINT32_MAX;p.state=1;
        memset(&p.before,255,sizeof(p.before));memset(&p.after,255,sizeof(p.after));
        p.access_n=NS_SOURCE_ACCESS_PER_PAIR;p.access_overflow=UINT32_MAX;memset(p.access,255,sizeof(p.access));}
    e.previous_n=64;memset(e.previous,255,sizeof(e.previous));
    NsUiBytes *windows[]={&e.code_emu,&e.code_primary,&e.earlier_emu,&e.earlier_primary,&e.target_emu,&e.target_primary,&e.ram_code};
    for(auto *w:windows){w->address=UINT32_MAX;w->length=256;w->status=NS_UI_OK;memset(w->bytes,255,256);}
    for(unsigned i=1;i<NS_SELECTION_EVENTS;++i)s_selection.events[i]=e;
    s_selection.n=NS_SELECTION_EVENTS;s_selection.marks_n=8;memset(s_selection.marks,255,sizeof(s_selection.marks));
    output.clear();ns_selection_report(&s_selection);
    assert(sizeof(s_selection)<3*1024*1024 && output.size()<16*1024*1024);
    printf("source bounds per_copy=%zu aggregate=%zu output=%zu\n",sizeof(s_selection),sizeof(s_selection)+sizeof(s_selection_snapshot),output.size());
    printf("source-route: PASS\n");
}
