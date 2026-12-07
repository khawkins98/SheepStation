#ifndef NS_SELECTION_AUTH_H
#define NS_SELECTION_AUTH_H
/* #1419 selection provenance. Included after the UI reader binding so all reads
 * use that CPU-owned EMU/shadow authority. The pin is from the retained 4008 ROM
 * dump (SHA256 4deb49a2209a590f5ed09f8e29d22954da08202e045cadcaf8d8e86592b0ec2d).
 * It admits bounded candidate bytes, not a SysError identity or caller ABI.
 * A returned PPC handler is not an instruction-retirement receipt. */
#include "source_route_access.h"
#define NS_SELECTION_EVENTS 4
#define NS_SOURCE_ACCESS_PER_PAIR 4
#define NS_SELECTION_STEPS 1024
struct NsSelectionRegs { uint32_t pc,raw,opcode,depth,gpr[32],cr,lr,msr; };
struct NsSelectionCell { uint32_t status,domain,value; };
struct NsSelectionPoint { NsSelectionRegs regs; NsUiView view; NsSelectionCell af0; };
struct NsSourceAccess { uint32_t pc,msr,ea,width,reason;uint64_t pointer; };
struct NsSelectionPair { unsigned access_n,access_overflow;NsSourceAccess access[NS_SOURCE_ACCESS_PER_PAIR]; uint64_t token,owner; unsigned route; NsSelectionPoint before,after; unsigned state; };
struct NsSelectionBrief { uint64_t ordinal; uint32_t pc,raw,opcode,r8,r1; };
struct NsSelectionFrame { NsUiView view; NsUiBytes saved,bff,stack; };
struct NsSelectionEvent {
    uint64_t ordinal,ns,anchors,cont_witness,cont_losses;
    unsigned admitted,n,end,tail,first_change,has_change,clock_ok,invalid_pairs;
    uint64_t bad_token,bad_owner;unsigned bad_route;
    unsigned source_entry,selection_seen,target_seen;uint64_t anchor_return_witness;
    NsUiBytes code_emu,code_primary,earlier_emu,earlier_primary,target_emu,target_primary,ram_code;
    NsSelectionBrief previous[64];unsigned previous_n;
    NsSelectionFrame entry,changed,last;
    NsSelectionPair pairs[NS_SELECTION_STEPS];
};
struct NsSelectionData {
    uint64_t exact[2],census[2],entries,rejected,overflow,next_token,invalid_pairs,snapshot_ns;
    uint64_t anchor_count,anchor_overflow,first_dropped,last_dropped,ring_overwrites,clock_failures;
    struct Marker { uint64_t anchors,exact[2],census[2],arrivals; } marks[8];
    unsigned source_mode,marks_n,n,active,was_band,ring_n,ring_next;
    uint64_t source_anchor_wait;
    NsSelectionBrief ring[64];
    NsSelectionEvent events[NS_SELECTION_EVENTS];
};
static NsSelectionData s_selection;
static struct { unsigned state; NsSelectionData value; } s_selection_snapshot;
static int s_selection_state=-1;
static unsigned s_selection_owner_ready;
static pthread_t s_selection_owner;
thread_local bool ns_source_route_access_active=false;
static thread_local NsSelectionPair *s_source_access_pair;
/* The actual resolver records only its selected route. An unmatched handler,
 * missing resolver call or overflow cannot be promoted to a completed access. */
void ns_source_route_note_access(uint32_t pc,uint32_t msr,uint32_t ea,
        uint32_t width,uintptr_t pointer,unsigned reason) {
    NsSelectionPair *p=s_source_access_pair;
    if(!ns_source_route_access_active || !p || p->state!=0)return;
    if(p->access_n>=NS_SOURCE_ACCESS_PER_PAIR){++p->access_overflow;return;}
    NsSourceAccess &a=p->access[p->access_n++];
    a.pc=pc;a.msr=msr;a.ea=ea;a.width=width;a.pointer=pointer;a.reason=reason;
}

static const uint8_t ns_selection_pin[256]={
0x0b,0xff,0x4e,0xd6,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x46,0xfc,0x27,0x00,0x4a,0x38,0x0b,0xff,0x6b,0x06,0x48,0xf8,0xff,0xff,0x0c,0x30,0x41,0xfa,0x00,0x2e,0x20,0x1f,0x90,0x88,0xe2,0x48,0x4a,0x38,0x0b,0xff,0x6b,0x0c,0x31,0xdf,0x0c,0x74,0x21,0xdf,0x0c,0x70,0x60,0x00,0x00,0x56,0x5c,0x4f,0x60,0x00,0x00,0x50,0x4e,0x71,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x61,0xbe,0x61,0xbc,0x61,0xba,0x61,0xb8,0x61,0xb6,0x61,0xb4,0x61,0xb2,0x61,0xb0,0x61,0xae,0x61,0xac,0x61,0xaa,0x61,0xa8,0x61,0xa6,0x08,0xf8,0x00,0x07,0x0c,0x2c,0x67,0xf6,0x4e,0x73,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x48,0xf8,0xff,0xff,0x0c,0x30,0x40,0xf8,0x0c,0x74,0x21,0xdf,0x0c,0x70,0x42,0x67,0x4a,0x38,0x0b,0xff,0x6b,0x04,0x21,0xcf,0x0c,0x6c,0x08,0xf8,0x00,0x07,0x0b,0xff,0x0c,0x40,0x00,0x62,0x67,0x06,0x0c,0x40,0x00,0x63,0x66,0x02,0x70,0x66,0x31,0xc0,0x0a,0xf0,0x22,0x78,0x01,0x20,0x16,0x38,0x0b,0xff,0xd6,0x03,0x6a,0x02,0x66,0x0e,0x0c,0x40,0x00,0x0d,0x66,0x04,0x70,0x00,0x60,0x04,0x43,0xfa,0x00,0x72,0x22,0x09,0x67,0xf8,0x4e,0x91,0x4a,0x40,0x66,0xf2,0x08,0xb8,0x00,0x07,0x0b,0xff,0x4c,0xf8,0xff,0xff,0x0c,0x30,0x2f,0x38,0x0c,0x70,0x3f,0x38,0x0c,0x74,0x4e,0x73,0x00,0x00,0x43,0xee,0x00,0x18,0x41,0xee,0x00,0x6c,0x22,0xc8,0x58,0x48,0x22,0xc8,0x43,0xf8
};
static const uint8_t ns_source_earlier_pin[48]={0x00,0xd0,0x61,0x2a,0x30,0x38,0x0a,0x60,0x67,0x14,0x95,0xd4,0x31,0xc0,0x0a,0x60,0x91,0xc8,0x60,0x08,0x20,0x08,0x66,0x06,0x95,0xd4,0xa1,0x66,0xd5,0xd4,0x20,0x08,0x67,0x04,0x25,0x48,0x00,0x08,0xd7,0xd4,0x21,0xdf,0x01,0x18,0x4e,0x75,0xe7,0x09};
static const uint8_t ns_source_target_pin[16]={0x2f,0x03,0x20,0x78,0x07,0xf0,0x4e,0x90,0xfe,0x73,0x4e,0x75,0x6b,0x63,0x6b,0x63};

static void ns_source_rom_window(const NsUiView &v,uint32_t address,unsigned width,
        NsUiBytes &emu,NsUiBytes &primary) {
    emu=ns_ui_read(v,address,width,ns_ui_auth_copy,NULL,1);
    primary.address=address;primary.length=width;primary.status=NS_UI_UNAVAILABLE;
    if(v.rom_host && ns_ui_contains(v.rom_base,v.rom_size,address,width)) {
        const uint64_t off=(uint64_t)address-v.rom_base;
        if(v.rom_host<=UINT64_MAX-off-width)
            primary.status=ns_ui_auth_copy(NULL,v.rom_host+off,primary.bytes,width)?NS_UI_OK:NS_UI_READ_FAILED;
    }
}
static bool ns_source_second_return(uint64_t *witness) {
    if(s_vm_cont.n<2 || s_vm_cont.anchors<2 || s_vm_cont.overflow || !s_vm_cont.window[1].n)return false;
    const NsContEvent &e=s_vm_cont.window[1].event[0];
    if(e.answer_state!=NS_CONT_BRIDGE || !e.returned_witness || !e.owner_ok || !e.bytes_ok || !e.caller_ok || !e.a0_ok)return false;
    *witness=e.returned_witness;return true;
}
static NsSelectionRegs ns_selection_regs(powerpc_registers *r,uint32_t pc,uint32_t opcode,unsigned depth) {
    NsSelectionRegs v={};v.pc=pc;v.raw=(uint32_t)r->gpr[24];v.opcode=opcode;v.depth=depth;
    for(unsigned i=0;i<32;++i)v.gpr[i]=(uint32_t)r->gpr[i];
    v.cr=r->cr.get();v.lr=(uint32_t)r->lr;v.msr=(uint32_t)r->msr;return v;
}
static NsSelectionPoint ns_selection_point(powerpc_registers *r,uint32_t pc,uint32_t op,unsigned depth) {
    NsSelectionPoint p={};p.regs=ns_selection_regs(r,pc,op,depth);p.view=ns_ui_auth_view();
    const NsUiBytes a=ns_ui_read(p.view,0xaf0,2,ns_ui_auth_copy,NULL);
    p.af0.status=a.status;p.af0.domain=a.domain;p.af0.value=(unsigned)a.bytes[0]*256+a.bytes[1];return p;
}
static NsSelectionFrame ns_selection_frame(powerpc_registers *r) {
    NsSelectionFrame f={};f.view=ns_ui_auth_view();
    f.saved=ns_ui_read(f.view,0xc30,72,ns_ui_auth_copy,NULL);
    f.bff=ns_ui_read(f.view,0xbff,1,ns_ui_auth_copy,NULL);
    f.stack=ns_ui_pointer(f.view,(uint32_t)r->gpr[1],64,ns_ui_auth_copy,NULL);return f;
}
static void ns_selection_snapshot_poll(void) {
    if(__atomic_load_n(&s_selection_snapshot.state,__ATOMIC_ACQUIRE)!=1)return;
    uint64_t now=0;
    if(!ns_ui_auth_wait_now(&now)){++s_selection.clock_failures;__atomic_store_n(&s_selection_snapshot.state,3,__ATOMIC_RELEASE);return;}
    s_selection.snapshot_ns=now;
    memcpy(&s_selection_snapshot.value,&s_selection,sizeof(s_selection));
    __atomic_store_n(&s_selection_snapshot.state,2,__ATOMIC_RELEASE);
}
/* Census witnesses include legacy dispatch observations; exact pairs below use
 * only the raw interpreter seam. They are deliberately separate units. */
static void ns_selection_census(void) {
    if(s_selection_state!=1)return;
    ns_selection_snapshot_poll();++s_selection.census[ns_m18_vm_shadow_active_flag!=0];
}
static uint64_t ns_selection_before(powerpc_registers *r,uint32_t pc,uint32_t opcode,unsigned depth,unsigned route=0) {
    if(s_selection_state!=1)return 0;
    if(!pthread_equal(pthread_self(),s_selection_owner))return 0;
    ns_source_route_access_active=false;s_source_access_pair=NULL;
    ns_selection_snapshot_poll();
    const bool eligible=pc>=0x68000000u && pc<0x68100000u;
    if(!eligible && !s_selection.active)return 0;
    const unsigned phase=ns_m18_vm_shadow_active_flag!=0;
    if(eligible)++s_selection.exact[phase];
    if(s_selection.anchor_count!=s_vm_cont.anchors) {
        s_selection.anchor_count=s_vm_cont.anchors;
        if(s_selection.marks_n<8) {
            NsSelectionData::Marker &m=s_selection.marks[s_selection.marks_n++];m.anchors=s_vm_cont.anchors;m.arrivals=s_vm_cont.arrivals;
            for(unsigned i=0;i<2;++i){m.exact[i]=s_selection.exact[i];m.census[i]=s_selection.census[i];}
        } else ++s_selection.anchor_overflow;
    }
    const uint32_t raw=(uint32_t)r->gpr[24];
    const bool selection_band=eligible && raw>=0x50004960u && raw<0x50004a50u;
    const bool earlier_band=eligible && raw>=0x50066650u && raw<0x50066680u;
    const bool target_band=eligible && raw>=0x502fcf00u && raw<0x502fcf10u;
    uint64_t anchor_return=0;
    const bool ready=!s_selection.source_mode || ns_source_second_return(&anchor_return);
    if(s_selection.source_mode && eligible && !ready)++s_selection.source_anchor_wait;
    const bool band=s_selection.source_mode ? ready && (earlier_band || target_band) : selection_band;
    if(band && !s_selection.was_band && !s_selection.active) {
        ++s_selection.entries;
        if(s_selection.n<NS_SELECTION_EVENTS) {
            NsSelectionEvent &e=s_selection.events[s_selection.n++];
            e.ordinal=s_selection.entries;e.clock_ok=ns_ui_auth_wait_now(&e.ns);if(!e.clock_ok)++s_selection.clock_failures;
            e.anchors=s_vm_cont.anchors;e.cont_witness=s_vm_cont.witness;e.cont_losses=s_vm_cont.losses;
            e.previous_n=s_selection.ring_n;
            for(unsigned i=0;i<e.previous_n;++i)e.previous[i]=s_selection.ring[(s_selection.ring_next+64-e.previous_n+i)%64];
            const NsUiView v=ns_ui_auth_view();e.code_emu=ns_ui_read(v,0x50004960,256,ns_ui_auth_copy,NULL,1);
            e.code_primary.address=0x50004960;e.code_primary.length=256;e.code_primary.status=NS_UI_UNAVAILABLE;
            if(v.rom_host && ns_ui_contains(v.rom_base,v.rom_size,0x50004960,256)) {
                const uint64_t off=UINT64_C(0x50004960)-v.rom_base;
                if(v.rom_host<=UINT64_MAX-off-256)e.code_primary.status=ns_ui_auth_copy(NULL,v.rom_host+off,e.code_primary.bytes,256)?NS_UI_OK:NS_UI_READ_FAILED;
            }
            e.admitted=e.code_emu.status==NS_UI_OK && e.code_primary.status==NS_UI_OK &&
              !memcmp(e.code_emu.bytes,ns_selection_pin,256) && !memcmp(e.code_primary.bytes,ns_selection_pin,256);
            if(s_selection.source_mode) {
                e.source_entry=earlier_band?1:2;e.anchor_return_witness=anchor_return;
                ns_source_rom_window(v,0x50066650,48,e.earlier_emu,e.earlier_primary);
                ns_source_rom_window(v,0x502fcf00,16,e.target_emu,e.target_primary);
                e.admitted=e.admitted && e.earlier_emu.status==NS_UI_OK && e.earlier_primary.status==NS_UI_OK &&
                    e.target_emu.status==NS_UI_OK && e.target_primary.status==NS_UI_OK &&
                    !memcmp(e.earlier_emu.bytes,ns_source_earlier_pin,48) && !memcmp(e.earlier_primary.bytes,ns_source_earlier_pin,48) &&
                    !memcmp(e.target_emu.bytes,ns_source_target_pin,16) && !memcmp(e.target_primary.bytes,ns_source_target_pin,16);
            }
            e.entry=ns_selection_frame(r);
            if(e.admitted && e.clock_ok)s_selection.active=s_selection.n;
            else {e.end=e.clock_ok?4:5;++s_selection.rejected;}
        } else {
            ++s_selection.overflow;if(!s_selection.first_dropped)s_selection.first_dropped=s_selection.entries;
            s_selection.last_dropped=s_selection.entries;
        }
    }
    s_selection.was_band=band;
    if(eligible && (!s_selection.ring_n || s_selection.ring[(s_selection.ring_next+63)%64].raw!=raw)) {
        NsSelectionBrief &b=s_selection.ring[s_selection.ring_next];
        b.ordinal=s_selection.exact[0]+s_selection.exact[1];b.pc=pc;b.raw=raw;b.opcode=opcode;b.r8=(uint32_t)r->gpr[8];b.r1=(uint32_t)r->gpr[1];
        s_selection.ring_next=(s_selection.ring_next+1)%64;if(s_selection.ring_n<64)++s_selection.ring_n;else ++s_selection.ring_overwrites;
    }
    if(!s_selection.active)return 0;
    NsSelectionEvent &e=s_selection.events[s_selection.active-1];
    if(e.n && e.pairs[e.n-1].state==0) {e.pairs[e.n-1].state=2;++s_selection.invalid_pairs;++e.invalid_pairs;}
    if(e.n>=NS_SELECTION_STEPS){e.end=2;e.last=ns_selection_frame(r);s_selection.active=0;return 0;}
    NsSelectionPair &p=e.pairs[e.n++];p.token=++s_selection.next_token;p.owner=(uint64_t)(uintptr_t)r;p.route=route;p.before=ns_selection_point(r,pc,opcode,depth);
    if(s_selection.source_mode) {
        if(target_band)e.target_seen=1;
        if(selection_band)e.selection_seen=1;
        if(!e.ram_code.length && raw<0x50000000u && raw>=16u)
            e.ram_code=ns_ui_pointer(p.before.view,raw&~15u,32,ns_ui_auth_copy,NULL);
        /* The known target-to-selection gap exceeds32 callbacks. Do not end
         * the earlier capture until selection has actually appeared. */
        if(selection_band)e.tail=0;else if(e.selection_seen)++e.tail;
        s_source_access_pair=&p;ns_source_route_access_active=true;
    } else {if(band)e.tail=0;else ++e.tail;}
    return p.token;
}
static void ns_selection_after(uint64_t token,powerpc_registers *r,uint32_t pc,unsigned depth,unsigned route=0) {
    ns_source_route_access_active=false;s_source_access_pair=NULL;
    if(!token || s_selection_state!=1 || !s_selection.active)return;
    if(!pthread_equal(pthread_self(),s_selection_owner))return;
    NsSelectionEvent &e=s_selection.events[s_selection.active-1];NsSelectionPair &p=e.pairs[e.n-1];
    if(p.token!=token || p.before.regs.depth!=depth || p.state!=0 || p.owner!=(uint64_t)(uintptr_t)r || p.route!=route) {
        ++s_selection.invalid_pairs;++e.invalid_pairs;e.bad_token=token;e.bad_owner=(uint64_t)(uintptr_t)r;e.bad_route=route;
        if(p.token==token && p.state==0)p.state=3;
        return;
    }
    p.after=ns_selection_point(r,pc,p.before.regs.opcode,depth);p.state=1;
    if(!e.has_change && p.before.af0.status==NS_UI_OK && p.after.af0.status==NS_UI_OK && p.before.af0.value!=p.after.af0.value) {
        e.has_change=1;e.first_change=e.n-1;e.changed=ns_selection_frame(r);
    }
    if(e.tail>=32 || e.n==NS_SELECTION_STEPS) {e.end=e.n==NS_SELECTION_STEPS?2:1;e.last=ns_selection_frame(r);s_selection.active=0;}
}

/* Only ordinary D-form scalar access recipes are classified here. Unknown
 * opcodes remain raw evidence; this never guesses a route for an unobserved
 * accessor or equates selected backing with architectural retirement. */
static unsigned ns_source_access_status(const NsSelectionPair &p) {
    const uint32_t op=p.before.regs.opcode,primary=op>>26;
    unsigned width=0;
    if(primary==32 || primary==33 || primary==36 || primary==37)width=4;
    if(primary==34 || primary==35 || primary==38 || primary==39)width=1;
    if(primary>=40 && primary<=45)width=2;
    if(!width)return 0;
    if(p.state!=1)return 5;
    if(p.access_overflow || p.access_n>1)return 3;
    if(!p.access_n)return 2;
    const NsSourceAccess &a=p.access[0];
    const unsigned ra=(op>>16)&31;
    const uint32_t ea=(ra?p.before.regs.gpr[ra]:0)+(int32_t)(int16_t)op;
    if(a.pc!=p.before.regs.pc || a.msr!=p.before.regs.msr || a.ea!=ea || a.width!=width)return 4;
    if(a.reason==NS_SOURCE_FALLBACK || a.reason==NS_SOURCE_SUBPAGE_FALLTHROUGH)return 6;
    if(!a.pointer || a.reason>NS_SOURCE_SUBPAGE_FALLTHROUGH)return 4;
    return 1;
}

static void ns_selection_emit_point(unsigned ev,unsigned step,const char *edge,const NsSelectionPoint &p) {
    char b[1900];const NsSelectionRegs &r=p.regs;const NsUiView &v=p.view;
    int n=snprintf(b,sizeof(b),"[SELECTION] POINT event=%u step=%u edge=%s pc=%08x raw_r24=%08x opcode=%08x depth=%u cr=%08x lr=%08x msr=%08x af0_status=%u af0_domain=%u af0=%04x emu=%llx nat=%llx shadow=%u geometry=%08x,%08x,%08x,%08x,%u,%llx regs=",ev,step,edge,r.pc,r.raw,r.opcode,r.depth,r.cr,r.lr,r.msr,p.af0.status,p.af0.domain,p.af0.value,(unsigned long long)v.emu,(unsigned long long)v.nat,v.shadow,v.geometry.ea,v.geometry.pa,v.geometry.size,v.geometry.union_end,v.geometry.mode,(unsigned long long)v.geometry.tail_host_base);
    for(unsigned i=0;i<32;++i)n+=snprintf(b+n,sizeof(b)-(size_t)n,"%s%08x",i?",":"",r.gpr[i]);
    snprintf(b+n,sizeof(b)-(size_t)n,"\n");ns_vm_cont_out(b);
}
static void ns_selection_emit_frame(const char *which,const NsSelectionFrame &f) {
    char b[400];snprintf(b,sizeof(b),"[SELECTION] FRAME kind=%s identity=OPAQUE raw-r1-is-not-proven-A7 emu=%llx nat=%llx shadow=%u geometry=%08x,%08x,%08x,%08x,%u,%llx\n",which,(unsigned long long)f.view.emu,(unsigned long long)f.view.nat,f.view.shadow,f.view.geometry.ea,f.view.geometry.pa,f.view.geometry.size,f.view.geometry.union_end,f.view.geometry.mode,(unsigned long long)f.view.geometry.tail_host_base);ns_vm_cont_out(b);
    ns_ui_auth_bytes("selection_raw_C30_C77",f.saved);ns_ui_auth_bytes("selection_raw_BFF",f.bff);ns_ui_auth_bytes("selection_raw_r1_stack",f.stack);
}
static void ns_selection_report(const NsSelectionData *d) {
    char b[700];snprintf(b,sizeof(b),"[SELECTION] BEGIN end=CPU_SNAPSHOT ns=%llu state_bytes=%zu exact_interp_pre=%llu,%llu census_callbacks=%llu,%llu entries=%llu stored=%u rejected=%llu overflow=%llu dropped=%llu:%llu invalid_pairs=%llu active=%u marker_overflow=%llu semantics=handler-return-not-retirement other-writer-lanes=UNCOVERED\n",(unsigned long long)d->snapshot_ns,sizeof(*d),(unsigned long long)d->exact[0],(unsigned long long)d->exact[1],(unsigned long long)d->census[0],(unsigned long long)d->census[1],(unsigned long long)d->entries,d->n,(unsigned long long)d->rejected,(unsigned long long)d->overflow,(unsigned long long)d->first_dropped,(unsigned long long)d->last_dropped,(unsigned long long)d->invalid_pairs,d->active,(unsigned long long)d->anchor_overflow);ns_vm_cont_out(b);
    snprintf(b,sizeof(b),"[SELECTION] LIMITS predecessor_overwrites=%llu predecessor_unit=adjacent-distinct-raw-at-exact-interpreter-seam clock_failures=%llu opcode_scope=prefetched-current-instruction legacy-native-host-predecessors=UNCOVERED\n",(unsigned long long)d->ring_overwrites,(unsigned long long)d->clock_failures);ns_vm_cont_out(b);
    snprintf(b,sizeof(b),"[SELECTION] MODE source_route=%u anchor_wait_callbacks=%llu access_scope=PRE_ACCESS-selected-backing-not-completion-or-PA fallback=null-not-dereferenced subpage-MMIO-canonical-bypass=UNMEASURED\n",d->source_mode,(unsigned long long)d->source_anchor_wait);ns_vm_cont_out(b);
    for(unsigned i=0;i<d->marks_n;++i) {
        const NsSelectionData::Marker &m=d->marks[i];snprintf(b,sizeof(b),"[SELECTION] MARK index=%u observed_anchors=%llu arrivals=%llu exact_interp_pre=%llu,%llu census_callbacks=%llu,%llu ordering=first-observed-after-continuation-update\n",i,(unsigned long long)m.anchors,(unsigned long long)m.arrivals,(unsigned long long)m.exact[0],(unsigned long long)m.exact[1],(unsigned long long)m.census[0],(unsigned long long)m.census[1]);ns_vm_cont_out(b);
    }
    for(unsigned i=0;i<d->n;++i) {
        const NsSelectionEvent &e=d->events[i];snprintf(b,sizeof(b),"[SELECTION] EVENT index=%u ordinal=%llu ns=%llu admitted=%u pairs=%u end=%u end_codes=0:CPU_SNAPSHOT,1:POST_BAND32,2:CAP1024,4:PIN_REFUSED,5:CLOCK_REFUSED anchors=%llu cont_witness=%llu cont_losses=%llu has_change=%u first_change=%u pin_scope=entry256bytes-only\n",i,(unsigned long long)e.ordinal,(unsigned long long)e.ns,e.admitted,e.n,e.end,(unsigned long long)e.anchors,(unsigned long long)e.cont_witness,(unsigned long long)e.cont_losses,e.has_change,e.first_change);ns_vm_cont_out(b);
        snprintf(b,sizeof(b),"[SELECTION] EVENT_VALIDITY index=%u clock_ok=%u invalid_pairs=%u bad_token=%llu bad_owner=%llx bad_route=%u no-unbroken-event-claim-if-invalid\n",i,e.clock_ok,e.invalid_pairs,(unsigned long long)e.bad_token,(unsigned long long)e.bad_owner,e.bad_route);ns_vm_cont_out(b);
        ns_ui_auth_bytes("selection_code_EMU",e.code_emu);ns_ui_auth_bytes("selection_code_PRIMARY",e.code_primary);
        if(d->source_mode) {
            snprintf(b,sizeof(b),"[SELECTION] SOURCE event=%u entry=%u entry_codes=1:EARLIER_CANDIDATE,2:TARGET_FALLBACK_MISSING_HISTORY anchor_return_witness=%llu target_seen=%u selection_seen=%u pin_scope=entry256+48+16bytes ram_code=UNOWNED\n",i,e.source_entry,(unsigned long long)e.anchor_return_witness,e.target_seen,e.selection_seen);ns_vm_cont_out(b);
            ns_ui_auth_bytes("source_earlier_EMU",e.earlier_emu);ns_ui_auth_bytes("source_earlier_PRIMARY",e.earlier_primary);
            ns_ui_auth_bytes("source_target_EMU",e.target_emu);ns_ui_auth_bytes("source_target_PRIMARY",e.target_primary);
            ns_ui_auth_bytes("source_RAM_UNOWNED",e.ram_code);
        }
        for(unsigned j=0;j<e.previous_n;++j) {const NsSelectionBrief &r=e.previous[j];snprintf(b,sizeof(b),"[SELECTION] PREDECESSOR index=%u ordinal=%llu pc=%08x raw=%08x opcode=%08x raw_r8=%08x raw_r1=%08x meaning=sample-not-caller\n",j,(unsigned long long)r.ordinal,r.pc,r.raw,r.opcode,r.r8,r.r1);ns_vm_cont_out(b);}
        ns_selection_emit_frame("ENTRY",e.entry);
        for(unsigned j=0;j<e.n;++j) {
            const NsSelectionPair &p=e.pairs[j];snprintf(b,sizeof(b),"[SELECTION] PAIR event=%u step=%u token=%llu state=%u state_codes=0:PENDING,1:HANDLER_RETURNED,2:ABANDONED,3:INVALID owner=%llx route=%u\n",i,j,(unsigned long long)p.token,p.state,(unsigned long long)p.owner,p.route);ns_vm_cont_out(b);
            ns_selection_emit_point(i,j,"BEFORE",p.before);
            if(p.state==1)ns_selection_emit_point(i,j,"AFTER",p.after);
            if(d->source_mode) {
                snprintf(b,sizeof(b),"[SELECTION] ACCESS_COUNT event=%u step=%u n=%u overflow=%u status=%u status_codes=0:NOT_D_SCALAR,1:MATCHED_PRE_ACCESS,2:MISSING,3:OVERFLOW,4:MISMATCH,5:UNRETURNED,6:FALLBACK_UNMEASURED\n",i,j,p.access_n,p.access_overflow,ns_source_access_status(p));ns_vm_cont_out(b);
                for(unsigned k=0;k<p.access_n;++k) {const NsSourceAccess &a=p.access[k];
                    snprintf(b,sizeof(b),"[SELECTION] ACCESS event=%u step=%u index=%u pc=%08x msr=%08x ea=%08x width=%u selected_pointer=%llx reason=%u reasons=0:FALLBACK,1:ARENA_EMU,2:TAIL,3:FORGE,4:LOWMEM,5:SHADOW_EMU,6:SUBPAGE_FALLTHROUGH status=PRE_ACCESS\n",i,j,k,a.pc,a.msr,a.ea,a.width,(unsigned long long)a.pointer,a.reason);ns_vm_cont_out(b);
                }
            }
        }
        if(e.has_change)ns_selection_emit_frame("FIRST_CHANGE",e.changed);
        if(e.end==1 || e.end==2)ns_selection_emit_frame("END",e.last);
    }
    ns_vm_cont_out("[SELECTION] END end=CPU_SNAPSHOT no-forge=1 complete-output-required writer-or-caller-identity=REQUIRES-OFFLINE-PROOF\n");
}
static void ns_selection_summary(void) {
    if(!__atomic_load_n(&s_selection_owner_ready,__ATOMIC_ACQUIRE))return;
    unsigned empty=0;__atomic_compare_exchange_n(&s_selection_snapshot.state,&empty,1,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    if(pthread_equal(pthread_self(),s_selection_owner))ns_selection_snapshot_poll();
    if(__atomic_load_n(&s_selection_snapshot.state,__ATOMIC_ACQUIRE)==3){ns_vm_cont_out("[SELECTION] SNAPSHOT UNAVAILABLE producer-clock-failed no-live-fallback\n");return;}
    uint64_t start=0;if(!ns_ui_auth_wait_now(&start)){ns_vm_cont_out("[SELECTION] SNAPSHOT UNAVAILABLE clock-failed no-live-fallback\n");return;}
    while(__atomic_load_n(&s_selection_snapshot.state,__ATOMIC_ACQUIRE)!=2) {
        uint64_t now=0;if(__atomic_load_n(&s_selection_snapshot.state,__ATOMIC_ACQUIRE)==3 || !ns_ui_auth_wait_now(&now) || now<start || now-start>=250000000ULL) {
            ns_vm_cont_out("[SELECTION] SNAPSHOT UNAVAILABLE timeout-or-clock-failed no-live-fallback\n");return;
        }
        ns_vm_cont_pause();
    }
    ns_selection_report(&s_selection_snapshot.value);
}
static void ns_selection_arm(const char *e,const char *source=NULL) {
    if(s_selection_state>=0)return;
    const bool ordinary=e && !strcmp(e,"1");
    s_selection.source_mode=source && !strcmp(source,"1");
    s_selection_state=ordinary || s_selection.source_mode;if(!s_selection_state)return;
    if(ordinary && s_selection.source_mode){s_selection_state=0;ns_vm_cont_out("[SELECTION] UNARMABLE conflicting selection/source-route modes\n");return;}
    if(s_ui_auth_state!=1 || s_vm_cont_state!=1) {
        s_selection_state=0;ns_vm_cont_out("[SELECTION] UNARMABLE needs UI_AUTH and CALLER_CONTINUATION; NOT-MEASURED\n");return;
    }
    s_selection_owner=pthread_self();__atomic_store_n(&s_selection_owner_ready,1,__ATOMIC_RELEASE);
    atexit(ns_selection_summary);
    ns_vm_cont_out("[SELECTION] ARMED candidate-only exact-interpreter-pairs current-pin-required phases=shadow-active no-state-forcing\n");
}
#endif
