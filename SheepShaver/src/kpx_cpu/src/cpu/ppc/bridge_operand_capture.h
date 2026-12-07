#ifndef NS_BRIDGE_OPERAND_CAPTURE_H
#define NS_BRIDGE_OPERAND_CAPTURE_H
/* #1444 read-only operand evidence. DR, legacy host classification and the pure
 * architectural data walk are separate questions. A successful diagnostic copy
 * never grants execute_emul_op a pointer or a lifetime across guest reentry. */
#include "paged_mmu_live.h"
#include "ui_auth.h"
#define NS_OPERAND_PTES 512
#define NS_OPERAND_FIELDS 7
struct NsOperandPte { uint32_t address,value,again; unsigned status; };
struct NsOperandField {
    NsUiBytes data;
    uint64_t host;
    unsigned host_route;
    paged_mmu_data_walk_t first,last;
};
struct NsOperandDomain { NsOperandField field[NS_OPERAND_FIELDS]; };
struct NsOperandCapture {
    NsUiView view;
    pml_capture_state_t pml;
    unsigned pml_ok,pml_active,pte_n,pte_overflow,pte_changed,metadata_ok;
    NsOperandPte pte[NS_OPERAND_PTES];
    NsOperandDomain domain[3];
};
struct NsOperandReader { NsOperandCapture *capture; NsUiCopy copy; void *opaque; };
/* This is backing-range authority only. Checked OS copying still refuses an
 * inaccessible allocation; neither RAM range nor a PML PA is a raw pointer. */
static inline int ns_operand_physical(NsOperandReader &r,uint32_t pa,unsigned n,void *out,uint64_t *host,bool allow_rom=false) {
    const NsUiView &v=r.capture->view;
    if(!v.nat || !(ns_ui_contains(v.ram_base,v.ram_size,pa,n) ||
        (allow_rom && ns_ui_contains(v.rom_base,v.rom_size,pa,n))) || v.nat>UINT64_MAX-pa-n)return 0;
    *host=v.nat+pa;return r.copy(r.opaque,*host,out,n);
}
static inline bool ns_operand_pte(void *opaque,uint32_t pa,uint32_t *out) {
    NsOperandReader &r=*(NsOperandReader *)opaque;NsOperandCapture &c=*r.capture;
    if(c.pte_n>=NS_OPERAND_PTES){++c.pte_overflow;return false;}
    NsOperandPte &p=c.pte[c.pte_n++];p.address=pa;
    uint8_t b[4]={};uint64_t host=0;
    if(!ns_operand_physical(r,pa,4,b,&host)){p.status=2;return false;}
    p.value=((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
    p.status=1;*out=p.value;return true;
}
static inline bool ns_operand_resolved(paged_mmu_data_walk_status_t s) {
    return s==PAGED_MMU_DATA_RESOLVED_REAL || s==PAGED_MMU_DATA_RESOLVED_BAT || s==PAGED_MMU_DATA_RESOLVED_PTE;
}
static inline NsOperandField ns_operand_read(NsOperandReader &r,unsigned domain,uint32_t ea,unsigned n,bool code=false) {
    NsOperandField f={};f.data.address=ea;f.data.length=n;f.data.status=NS_UI_UNAVAILABLE;f.data.domain=domain;
    NsOperandCapture &c=*r.capture;
    if(!ea){f.data.status=NS_UI_NULL;return f;}
    if(!n || n>64 || (uint64_t)ea+n>UINT64_C(0x100000000)){f.data.status=NS_UI_BOUNDS;return f;}
    if(domain==0){f.data=ns_ui_read(c.view,ea,n,r.copy,r.opaque,code);return f;}
    uint32_t pa=ea,last=ea+n-1;
    if(domain==1) {
        if(c.pml_active && !c.pml_ok)return f;
        f.host_route=c.pml_active ? pml_capture_classify(&c.pml,ea,&pa) : PML_CAPTURE_IDENTITY;
        if(f.host_route==PML_CAPTURE_UNAVAILABLE || f.host_route==PML_CAPTURE_WALK_REQUIRED)return f;
        // Check every byte: equal endpoints can conceal a short OF-map island.
        for(unsigned i=1;i<n;++i) {
            uint32_t next=ea+i;
            const int route=c.pml_active ? pml_capture_classify(&c.pml,ea+i,&next) : PML_CAPTURE_IDENTITY;
            if((unsigned)route!=f.host_route || (uint64_t)pa+i!=next){f.data.status=NS_UI_CROSSING;return f;}
        }
    } else {
        if(!c.pml_ok)return f;
        /* Refuse cross-page spans explicitly. One page plus its two endpoint
         * walks bounds the consulted PTE set and detects inconsistent results. */
        if((ea>>12)!=((ea+n-1)>>12)){f.data.status=NS_UI_CROSSING;return f;}
        paged_mmu_walk_data(&c.pml.arch,ea,false,ns_operand_pte,&r,&f.first);
        paged_mmu_walk_data(&c.pml.arch,ea+n-1,false,ns_operand_pte,&r,&f.last);
        if(!ns_operand_resolved(f.first.status) || !ns_operand_resolved(f.last.status))return f;
        pa=f.first.pa;last=f.last.pa;
        if((uint64_t)pa+n-1!=last){f.data.status=NS_UI_CROSSING;return f;}
    }
    if(!(ns_ui_contains(c.view.ram_base,c.view.ram_size,pa,n) ||
         (code && ns_ui_contains(c.view.rom_base,c.view.rom_size,pa,n)))){f.data.status=NS_UI_BOUNDS;return f;}
    if(!ns_operand_physical(r,pa,n,f.data.bytes,&f.host,code)){f.data.status=NS_UI_READ_FAILED;return f;}
    f.data.status=NS_UI_OK;return f;
}
static inline void ns_operand_collect(NsOperandCapture &c,const NsUiView &v,
        uint32_t a7,uint32_t a2,uint32_t a0,NsUiCopy copy,void *opaque,uint32_t code_ea=0) {
    c.view=v;NsOperandReader r={&c,copy,opaque};
    for(unsigned d=0;d<3;++d) {
        NsOperandDomain &o=c.domain[d];
        o.field[0]=ns_operand_read(r,d,a7,4);o.field[1]=ns_operand_read(r,d,a2,2);
        o.field[2]=ns_operand_read(r,d,a0,4);
        for(unsigned i=3;i<NS_OPERAND_FIELDS;++i)o.field[i].data.status=NS_UI_NOT_CAPTURED;
        o.field[6]=ns_operand_read(r,d,code_ea,2,true);
        if(o.field[2].data.status!=NS_UI_OK)continue;
        const uint32_t mp=ns_ui_be32(o.field[2].data);
        if(!mp){o.field[3].data.status=NS_UI_NULL;continue;}
        if(mp<12){o.field[3].data.status=NS_UI_BOUNDS;continue;}
        o.field[3]=ns_operand_read(r,d,mp-12,12);
        /* Raw header bytes are not a validated live Figment handle: no free-tree
         * or zone proof here. Prefix is opaque allocated-RAM bytes, NOT an extent
         * claim. Do not apply raw-(12+correction) to an unauthenticated grammar. */
        o.field[4]=ns_operand_read(r,d,mp,64);
        o.field[5]=ns_operand_read(r,d,a0,4); /* same-domain master recheck */
        if(o.field[5].data.status!=NS_UI_OK || ns_ui_be32(o.field[5].data)!=mp)c.metadata_ok=0;
    }
    for(unsigned i=0;i<c.pte_n;++i) {
        NsOperandPte &p=c.pte[i];uint8_t b[4]={};uint64_t host=0;
        if(p.status!=1 || !ns_operand_physical(r,p.address,4,b,&host)){p.status=2;++c.pte_changed;continue;}
        p.again=((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
        if(p.again!=p.value){p.status=3;++c.pte_changed;}
    }
    if(c.pte_changed || c.pte_overflow)c.metadata_ok=0;
}
#endif
