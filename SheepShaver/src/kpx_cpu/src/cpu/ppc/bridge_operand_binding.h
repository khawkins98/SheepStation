#ifndef NS_BRIDGE_OPERAND_BINDING_H
#define NS_BRIDGE_OPERAND_BINDING_H
#include "bridge_operand_capture.h"
extern bool g_paged_mmu_active;
struct NsBridgeOperandEvent {
    uint64_t ordinal,invocation,anchor_return,ns;
    unsigned admitted,clock_ok,linked;
    NsSelectionRegs regs;
    NsUiBytes earlier,target,primary;
    NsOperandCapture capture;
};
struct NsBridgeOperandData {
    uint64_t callbacks,eligible,anchor_wait,candidates,overflow,invocations,snapshot_ns;
    unsigned n,in_earlier,linked,link_remaining;
    uint64_t link_abandoned;
    uint64_t anchor_return;
    NsUiBytes earlier;
    NsBridgeOperandEvent event[4];
};
static NsBridgeOperandData s_bridge_operand;
static struct { unsigned state;NsBridgeOperandData value; } s_bridge_operand_snapshot;
static int s_bridge_operand_state=-1;
static unsigned s_bridge_operand_owner_ready;
static pthread_t s_bridge_operand_owner;
static void ns_bridge_operand_poll(void) {
    if(__atomic_load_n(&s_bridge_operand_snapshot.state,__ATOMIC_ACQUIRE)!=1)return;
    uint64_t now=0;
    if(!ns_ui_auth_wait_now(&now)){__atomic_store_n(&s_bridge_operand_snapshot.state,3,__ATOMIC_RELEASE);return;}
    s_bridge_operand.snapshot_ns=now;
    memcpy(&s_bridge_operand_snapshot.value,&s_bridge_operand,sizeof(s_bridge_operand));
    __atomic_store_n(&s_bridge_operand_snapshot.state,2,__ATOMIC_RELEASE);
}
/* Before the old bridge depth guard: depth-1 must be observable without enabling
 * host escape. The exact recipe and current bytes qualify only this invocation;
 * the observer never calls EmulOp or changes XLM/PC/register state. */
static void ns_bridge_operand_before(powerpc_registers *r,uint32_t pc,uint32_t opcode,unsigned depth,unsigned route) {
    if(s_bridge_operand_state!=1 || !pthread_equal(pthread_self(),s_bridge_operand_owner))return;
    ns_bridge_operand_poll();++s_bridge_operand.callbacks;
    if(depth!=1 || route || !ns_m18_vm_shadow_active_flag) {
        if(s_bridge_operand.linked)++s_bridge_operand.link_abandoned;
        s_bridge_operand.linked=0;s_bridge_operand.in_earlier=0;return;
    }
    if(s_bridge_operand.linked && !s_bridge_operand.link_remaining--) {
        s_bridge_operand.linked=0;++s_bridge_operand.link_abandoned;
    }
    ++s_bridge_operand.eligible;
    uint64_t anchor=0;
    if(!ns_source_second_return(&anchor)){++s_bridge_operand.anchor_wait;return;}
    const uint32_t raw=(uint32_t)r->gpr[24];
    const bool earlier=raw>=0x50066650u && raw<0x50066680u;
    if(earlier && !s_bridge_operand.in_earlier) {
        ++s_bridge_operand.invocations;s_bridge_operand.anchor_return=anchor;s_bridge_operand.link_remaining=2048;
        s_bridge_operand.earlier=ns_ui_read(ns_ui_auth_view(),0x50066650,48,ns_ui_auth_copy,NULL,1);
        s_bridge_operand.linked=s_bridge_operand.earlier.status==NS_UI_OK &&
            !memcmp(s_bridge_operand.earlier.bytes,ns_source_earlier_pin,48);
    }
    s_bridge_operand.in_earlier=earlier;
    if(pc!=s_interp_emulop_raise_pc || !s_interp_emulop_raise_pc || raw!=0x502fcf0au)return;
    ++s_bridge_operand.candidates;
    if(s_bridge_operand.n>=4){++s_bridge_operand.overflow;return;}
    NsBridgeOperandEvent &e=s_bridge_operand.event[s_bridge_operand.n++];
    for(unsigned d=0;d<3;++d)for(unsigned f=0;f<NS_OPERAND_FIELDS;++f)
        e.capture.domain[d].field[f].data.status=NS_UI_NOT_CAPTURED;
    e.ordinal=s_bridge_operand.candidates;e.invocation=s_bridge_operand.invocations;
    e.anchor_return=anchor;e.linked=s_bridge_operand.linked && s_bridge_operand.anchor_return==anchor;
    s_bridge_operand.linked=0; /* a later target cannot inherit this invocation */
    e.clock_ok=ns_ui_auth_wait_now(&e.ns);e.earlier=s_bridge_operand.earlier;
    e.regs=ns_selection_regs(r,pc,opcode,depth);
    const NsUiView view=ns_ui_auth_view();
    ns_source_rom_window(view,0x502fcf00,16,e.target,e.primary);
    e.admitted=opcode==0x38c0002cu && e.clock_ok && e.linked && e.target.status==NS_UI_OK && e.primary.status==NS_UI_OK &&
        !memcmp(e.target.bytes,ns_source_target_pin,16) && !memcmp(e.primary.bytes,ns_source_target_pin,16);
    if(!e.admitted)return;
    e.capture.pml_ok=pml_live_capture(&e.capture.pml);e.capture.pml_active=g_paged_mmu_active!=0;
    e.capture.metadata_ok=1;
    ns_operand_collect(e.capture,view,(uint32_t)r->gpr[1],(uint32_t)r->gpr[18],(uint32_t)r->gpr[16],ns_ui_auth_copy,NULL,raw-2);
    const NsUiView after=ns_ui_auth_view();
    if(memcmp(&view,&after,sizeof(view)) || e.capture.pml_active!=(unsigned)(g_paged_mmu_active!=0) ||
       (e.capture.pml_ok && !pml_live_capture_matches(&e.capture.pml)))e.capture.metadata_ok=0;
}
static void ns_bridge_operand_report(const NsBridgeOperandData &d) {
    char b[1800];
    snprintf(b,sizeof(b),"[BRIDGE-OPERAND] BEGIN endpoint=CPU_SNAPSHOT ns=%llu state_per_copy=%zu callbacks=%llu eligible=%llu anchor_wait=%llu candidates=%llu stored=%u overflow=%llu invocations=%llu link_abandoned=%llu association=earlier-band-to-target-max2048-callbacks-not-caller-proof lifetime=instant-observation-no-ABA-proof legacy-nonidentity=UNKNOWN extent=RAW-HEADER-ONLY\n",
        (unsigned long long)d.snapshot_ns,sizeof(d),(unsigned long long)d.callbacks,(unsigned long long)d.eligible,
        (unsigned long long)d.anchor_wait,(unsigned long long)d.candidates,d.n,(unsigned long long)d.overflow,(unsigned long long)d.invocations,(unsigned long long)d.link_abandoned);ns_vm_cont_out(b);
    for(unsigned i=0;i<d.n;++i) {
        const NsBridgeOperandEvent &e=d.event[i];const NsOperandCapture &c=e.capture;
        snprintf(b,sizeof(b),"[BRIDGE-OPERAND] EVENT index=%u ordinal=%llu invocation=%llu anchor_return=%llu linked=%u admitted=%u clock_ok=%u ns=%llu pc=%08x raw=%08x depth=%u a7=%08x a2=%08x a0=%08x pml_ok=%u active=%u verify_identity=%u consistent=%u pte_n=%u pte_overflow=%u pte_changed=%u generation=%llu msr=%08x sdr1=%08x\n",
            i,(unsigned long long)e.ordinal,(unsigned long long)e.invocation,(unsigned long long)e.anchor_return,e.linked,e.admitted,e.clock_ok,(unsigned long long)e.ns,
            e.regs.pc,e.regs.raw,e.regs.depth,e.regs.gpr[1],e.regs.gpr[18],e.regs.gpr[16],c.pml_ok,c.pml_active,c.pml.verify_identity,c.metadata_ok,c.pte_n,c.pte_overflow,c.pte_changed,
            (unsigned long long)c.pml.arch.mapping_generation,c.pml.arch.msr,c.pml.arch.sdr1);ns_vm_cont_out(b);
        snprintf(b,sizeof(b),"[BRIDGE-OPERAND] CONTEXT event=%u opcode=%08x cr=%08x lr=%08x native_msr=%08x emu=%llx nat=%llx ram=%08x:%08x rom=%08x:%08x shadow=%u geometry=%08x,%08x,%08x,%08x,%u,%llx\n",
            i,e.regs.opcode,e.regs.cr,e.regs.lr,e.regs.msr,(unsigned long long)c.view.emu,(unsigned long long)c.view.nat,c.view.ram_base,c.view.ram_size,c.view.rom_base,c.view.rom_size,c.view.shadow,c.view.geometry.ea,c.view.geometry.pa,c.view.geometry.size,c.view.geometry.union_end,c.view.geometry.mode,(unsigned long long)c.view.geometry.tail_host_base);ns_vm_cont_out(b);
        for(unsigned j=0;j<16;++j) {
            snprintf(b,sizeof(b),"[BRIDGE-OPERAND] PML_REG event=%u index=%u sr=%08x bat=%08x\n",i,j,c.pml.arch.sr[j],c.pml.arch.bat[j]);ns_vm_cont_out(b);
        }
        for(unsigned j=0;j<c.pml.n_ext;++j){snprintf(b,sizeof(b),"[BRIDGE-OPERAND] EXT event=%u index=%u ea=%08x size=%08x\n",i,j,c.pml.ext[j][0],c.pml.ext[j][1]);ns_vm_cont_out(b);}
        for(unsigned j=0;j<c.pml.n_maps;++j){snprintf(b,sizeof(b),"[BRIDGE-OPERAND] OF event=%u index=%u ea=%08x pa=%08x size=%08x mode=%08x\n",i,j,c.pml.maps[j][0],c.pml.maps[j][1],c.pml.maps[j][2],c.pml.maps[j][3]);ns_vm_cont_out(b);}
        const NsUiBytes *pins[3]={&e.earlier,&e.target,&e.primary};
        for(unsigned j=0;j<3;++j) {
            const NsUiBytes &p=*pins[j];int n=snprintf(b,sizeof(b),"[BRIDGE-OPERAND] PIN event=%u index=%u address=%08x status=%u hex=",i,j,p.address,p.status);
            if(p.status==NS_UI_OK)for(unsigned k=0;k<p.length;++k)n+=snprintf(b+n,sizeof(b)-(size_t)n,"%02x",p.bytes[k]);
            snprintf(b+n,sizeof(b)-(size_t)n,"\n");ns_vm_cont_out(b);
        }
        for(unsigned domain=0;domain<3;++domain)for(unsigned j=0;j<NS_OPERAND_FIELDS;++j) {
            const NsOperandField &f=c.domain[domain].field[j];
            int n=snprintf(b,sizeof(b),"[BRIDGE-OPERAND] FIELD event=%u domain=%u domains=0:DR,1:LEGACY_HOST,2:ARCH_DATA field=%u fields=0:TYPE,1:ID,2:MASTER,3:HEADER12,4:OPAQUE_PREFIX64,5:MASTER_RECHECK,6:BRIDGE_CODE16 ea=%08x width=%u status=%u dr_domain=%u host=%llx host_route=%u walk=%u,%u pa=%08x,%08x hex=",
                i,domain,j,f.data.address,f.data.length,f.data.status,f.data.domain,(unsigned long long)f.host,f.host_route,(unsigned)f.first.status,(unsigned)f.last.status,f.first.pa,f.last.pa);
            if(f.data.status==NS_UI_OK)for(unsigned k=0;k<f.data.length;++k)n+=snprintf(b+n,sizeof(b)-(size_t)n,"%02x",f.data.bytes[k]);
            snprintf(b+n,sizeof(b)-(size_t)n,"\n");ns_vm_cont_out(b);
            const paged_mmu_data_walk_t *walks[2]={&f.first,&f.last};
            for(unsigned k=0;k<2;++k) {
                const paged_mmu_data_walk_t &w=*walks[k];
                snprintf(b,sizeof(b),"[BRIDGE-OPERAND] WALK event=%u domain=%u field=%u edge=%u status=%u ea=%08x pa=%08x sr=%08x key=%u pp=%u bat_pair=%u bat=%08x,%08x pte_slot=%u pte_addr=%08x,%08x pte=%08x,%08x secondary=%u\n",i,domain,j,k,(unsigned)w.status,w.ea,w.pa,w.relevant_sr,w.selected_key,w.pp,w.bat_pair,w.bat_upper,w.bat_lower,w.pte_slot,w.pte0_address,w.pte1_address,w.pte0,w.pte1,w.pte_secondary);ns_vm_cont_out(b);
            }
        }
        for(unsigned j=0;j<c.pte_n;++j) {
            const NsOperandPte &p=c.pte[j];snprintf(b,sizeof(b),"[BRIDGE-OPERAND] PTE event=%u index=%u pa=%08x before=%08x after=%08x status=%u\n",i,j,p.address,p.value,p.again,p.status);ns_vm_cont_out(b);
        }
    }
    ns_vm_cont_out("[BRIDGE-OPERAND] END no-bridge-invocation=1 no-state-forcing=1 full-output-required=1\n");
}
static void ns_bridge_operand_summary(void) {
    if(!__atomic_load_n(&s_bridge_operand_owner_ready,__ATOMIC_ACQUIRE))return;
    unsigned empty=0;__atomic_compare_exchange_n(&s_bridge_operand_snapshot.state,&empty,1,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    if(pthread_equal(pthread_self(),s_bridge_operand_owner))ns_bridge_operand_poll();
    uint64_t start=0;
    if(!ns_ui_auth_wait_now(&start)){ns_vm_cont_out("[BRIDGE-OPERAND] SNAPSHOT UNAVAILABLE clock no-live-fallback\n");return;}
    while(__atomic_load_n(&s_bridge_operand_snapshot.state,__ATOMIC_ACQUIRE)!=2) {
        uint64_t now=0;
        if(__atomic_load_n(&s_bridge_operand_snapshot.state,__ATOMIC_ACQUIRE)==3 || !ns_ui_auth_wait_now(&now) || now<start || now-start>=250000000ULL) {
            ns_vm_cont_out("[BRIDGE-OPERAND] SNAPSHOT UNAVAILABLE timeout-or-clock no-live-fallback\n");return;
        }
        ns_vm_cont_pause();
    }
    ns_bridge_operand_report(s_bridge_operand_snapshot.value);
}
static void ns_bridge_operand_arm(const char *flag) {
    if(s_bridge_operand_state>=0)return;
    s_bridge_operand_state=flag && !strcmp(flag,"1");if(!s_bridge_operand_state)return;
    if(s_ui_auth_state!=1 || s_vm_cont_state!=1 || !ns_m18_interp_emulop_bridge_enabled()){s_bridge_operand_state=0;ns_vm_cont_out("[BRIDGE-OPERAND] UNARMABLE requires UI_AUTH, CALLER_CONTINUATION and published bridge recipe\n");return;}
    s_bridge_operand_owner=pthread_self();__atomic_store_n(&s_bridge_operand_owner_ready,1,__ATOMIC_RELEASE);
    atexit(ns_bridge_operand_summary);ns_vm_cont_out("[BRIDGE-OPERAND] ARMED read-only pre-guard snapshot max-candidates=4\n");
}
#endif
