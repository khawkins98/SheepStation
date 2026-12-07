#ifndef NS_UI_AUTH_H
#define NS_UI_AUTH_H
/* #1419 discovery reads, not Toolbox type or instruction identity. Every window
 * uses one CPU-owned geometry snapshot. Refusing a domain crossing prevents a
 * whole-width shadow miss from accidentally selecting the ordinary EMU view. */
#include <stdint.h>
#include <string.h>
#include "vm_shadow_map.h"
enum NsUiStatus { NS_UI_OK=1, NS_UI_UNAVAILABLE, NS_UI_BOUNDS, NS_UI_CROSSING,
                  NS_UI_READ_FAILED, NS_UI_NULL, NS_UI_NOT_CAPTURED };
struct NsUiView {
    uint64_t emu,nat,rom_host;
    uint32_t ram_base,ram_size,rom_base,rom_size,rom_area,shadow;
    NsVmShadowActiveGeometry geometry;
};
typedef int (*NsUiCopy)(void *,uint64_t,void *,unsigned);
struct NsUiBytes { uint32_t address,length,status,domain; uint8_t bytes[256]; };
static inline int ns_ui_contains(uint32_t base,uint32_t size,uint32_t address,unsigned n) {
    return n && (uint64_t)address+n<=UINT64_C(0x100000000) &&
      address>=base && (uint64_t)address+n<=(uint64_t)base+size;
}
static inline uint64_t ns_ui_host(const NsUiView &v,uint32_t ea,unsigned *domain) {
    *domain=1;
    if(v.shadow && NsVmShadowSubpageBodyContains(v.geometry,0x10,ea,1)) {
        *domain=2;const uint64_t offset=(uint64_t)v.geometry.pa+(ea-v.geometry.ea);
        if(!v.nat || v.nat>UINT64_MAX-offset)return 0;
        return v.nat+offset;
    }
    if(v.shadow && v.geometry.mode==NS_VM_SHADOW_ACTIVE_SUBPAGE &&
       v.geometry.pa>=v.geometry.ea &&
       NsVmDirectRamContains(v.geometry.ea+v.geometry.size,v.geometry.pa-v.geometry.ea,ea,1)) {
        *domain=3;const uint64_t offset=ea-(v.geometry.ea+v.geometry.size);
        if(!v.geometry.tail_host_base || v.geometry.tail_host_base>UINT64_MAX-offset)return 0;
        return v.geometry.tail_host_base+offset;
    }
    return v.emu<=UINT64_MAX-ea ? v.emu+ea : 0;
}
static inline NsUiBytes ns_ui_read(const NsUiView &v,uint32_t ea,unsigned n,
                                   NsUiCopy copy,void *opaque,int rom=0) {
    NsUiBytes b={};b.address=ea;b.length=n;b.status=NS_UI_UNAVAILABLE;
    if(!v.emu || !n || n>sizeof(b.bytes))return b;
    if(!(rom ? ns_ui_contains(v.rom_base,v.rom_size,ea,n)
             : ns_ui_contains(v.ram_base,v.ram_size,ea,n))) {b.status=NS_UI_BOUNDS;return b;}
    unsigned domain=0;const uint64_t host=ns_ui_host(v,ea,&domain);b.domain=domain;
    if(!host)return b;
    if(host>UINT64_MAX-n){b.status=NS_UI_BOUNDS;return b;}
    for(unsigned i=1;i<n;++i) {
        unsigned d=0;const uint64_t next=ns_ui_host(v,ea+i,&d);
        if(d!=domain || next!=host+i){b.status=NS_UI_CROSSING;return b;}
    }
    if(!copy(opaque,host,b.bytes,n)) {
        memset(b.bytes,0,sizeof(b.bytes));b.status=NS_UI_READ_FAILED;return b;
    }
    b.status=NS_UI_OK;return b;
}
static inline uint32_t ns_ui_be32(const NsUiBytes &b,unsigned offset=0) {
    return ((uint32_t)b.bytes[offset]<<24)|((uint32_t)b.bytes[offset+1]<<16)|
           ((uint32_t)b.bytes[offset+2]<<8)|b.bytes[offset+3];
}
static inline NsUiBytes ns_ui_pointer(const NsUiView &v,uint32_t p,unsigned n,NsUiCopy copy,void *opaque) {
    if(!p){NsUiBytes b={};b.length=n;b.status=NS_UI_NULL;return b;}
    return ns_ui_read(v,p,n,copy,opaque);
}
/* Historical offsets are discovery candidates only. A fixed 256-byte title
 * window can refuse near an allocation/RAM boundary; that is not empty text.
 * None of these internal field names authenticates a current Toolbox object. */
struct NsUiState {
    NsUiView view;
    NsUiBytes error,table_slot,window_slot,table,window,title_handle,title;
};
static inline NsUiState ns_ui_capture(const NsUiView &v,NsUiCopy copy,void *opaque) {
    NsUiState s={};s.view=v;
    s.error=ns_ui_read(v,0xaf0,2,copy,opaque);
    s.table_slot=ns_ui_read(v,0x2ba,4,copy,opaque);
    s.window_slot=ns_ui_read(v,0x9d6,4,copy,opaque);
    s.table.status=s.window.status=s.title_handle.status=s.title.status=NS_UI_NOT_CAPTURED;
    if(s.table_slot.status==NS_UI_OK)s.table=ns_ui_pointer(v,ns_ui_be32(s.table_slot),256,copy,opaque);
    if(s.window_slot.status==NS_UI_OK)s.window=ns_ui_pointer(v,ns_ui_be32(s.window_slot),144,copy,opaque);
    if(s.window.status==NS_UI_OK) {
        s.title_handle=ns_ui_pointer(v,ns_ui_be32(s.window,0x86),4,copy,opaque);
        if(s.title_handle.status==NS_UI_OK)
            s.title=ns_ui_pointer(v,ns_ui_be32(s.title_handle),256,copy,opaque);
    }
    return s;
}
struct NsUiRom { NsUiView view; NsUiBytes emu,primary; unsigned equal; };
static inline NsUiRom ns_ui_rom(const NsUiView &v,NsUiCopy copy,void *opaque) {
    NsUiRom r={};r.view=v;r.emu=ns_ui_read(v,0x50078c00,256,copy,opaque,1);
    r.primary.address=0x50078c00;r.primary.length=256;r.primary.status=NS_UI_UNAVAILABLE;
    if(v.rom_host && ns_ui_contains(v.rom_base,v.rom_size,0x50078c00,256)) {
        const uint64_t offset=UINT64_C(0x50078c00)-v.rom_base;
        if(v.rom_host<=UINT64_MAX-offset-256) {
            r.primary.status=copy(opaque,v.rom_host+offset,r.primary.bytes,256)?NS_UI_OK:NS_UI_READ_FAILED;
            if(r.primary.status!=NS_UI_OK)memset(r.primary.bytes,0,256);
        } else r.primary.status=NS_UI_BOUNDS;
    }
    r.equal=r.emu.status==NS_UI_OK && r.primary.status==NS_UI_OK && !memcmp(r.emu.bytes,r.primary.bytes,256);
    return r;
}
#endif
