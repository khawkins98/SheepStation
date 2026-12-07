#include <cassert>
#include <cstdio>
#include <cstring>
#include "bridge_operand_capture.h"
static unsigned char ram[0x10000],emu[0x10000];
static unsigned reads, fail_copy, mutate_pte;
static NsOperandCapture *observed;
static unsigned char saved_ram[sizeof(ram)],saved_emu[sizeof(emu)];
static int copy(void *,uint64_t h,void *out,unsigned n) {
    ++reads;
    if(fail_copy)return 0;
    if(n==2 && h==0x50100008){((uint8_t*)out)[0]=0xa1;((uint8_t*)out)[1]=0xb2;return 1;}
    if(n==2 && h==0x50200008){((uint8_t*)out)[0]=0xfe;((uint8_t*)out)[1]=0x73;return 1;}
    if(mutate_pte && observed && observed->pte_n && h==0x100300 && n==64){ram[0x44]^=1;mutate_pte=0;}
    if(h>=0x100000 && h+n<=0x110000){memcpy(out,ram+h-0x100000,n);return 1;}
    if(h>=0x200000 && h+n<=0x210000){memcpy(out,emu+h-0x200000,n);return 1;}
    return 0;
}
static void put(unsigned char *p,unsigned a,uint32_t v){p[a]=v>>24;p[a+1]=v>>16;p[a+2]=v>>8;p[a+3]=v;}
int main() {
    NsOperandCapture c={};NsUiView v={};v.nat=0x100000;v.emu=0x200000;v.ram_size=sizeof(ram);
    c.pml_ok=1;c.pml_active=1;c.metadata_ok=1;
    put(ram,0x100,0x53545220);put(emu,0x100,0x434f4445);
    put(ram,0x200,0x300);put(emu,0x200,0x400);
    put(ram,0x300-12,0xaba00004);put(emu,0x400-12,0xaba00008);
    ram[0x300]=0xaa;emu[0x400]=0xbb;
    ns_operand_collect(c,v,0x100,0x180,0x200,copy,NULL);
    assert(ns_ui_be32(c.domain[0].field[0].data)==0x434f4445);
    assert(ns_ui_be32(c.domain[1].field[0].data)==0x53545220);
    assert(c.domain[0].field[4].data.bytes[0]==0xbb);
    assert(c.domain[1].field[4].data.bytes[0]==0xaa);
    assert(c.domain[2].field[4].data.bytes[0]==0xaa);
    assert(c.domain[1].field[1].data.status==NS_UI_OK && !ns_ui_be32(c.domain[1].field[1].data));
    NsOperandReader r={&c,copy,NULL};
    assert(ns_operand_read(r,2,0xfff,4).data.status==NS_UI_CROSSING);
    assert(ns_operand_read(r,1,0,4).data.status==NS_UI_NULL);
    c.pml.n_ext=1;c.pml.ext[0][0]=0x100;c.pml.ext[0][1]=0x100;
    const unsigned before=reads;
    assert(ns_operand_read(r,1,0x100,4).data.status==NS_UI_UNAVAILABLE && reads==before);
    c.pml.n_maps=1;c.pml.maps[0][0]=0x100;c.pml.maps[0][1]=0x200;c.pml.maps[0][2]=0x100;
    assert(ns_operand_read(r,1,0x100,4).data.status==NS_UI_OK);
    // An interior map island has identity endpoints; endpoints alone are unsafe.
    c.pml={};c.pml.n_maps=1;c.pml.maps[0][0]=0x102;c.pml.maps[0][1]=0x802;c.pml.maps[0][2]=1;
    assert(ns_operand_read(r,1,0x100,4).data.status==NS_UI_CROSSING);
    fail_copy=1;assert(ns_operand_read(r,0,0x100,4).data.status==NS_UI_READ_FAILED);fail_copy=0;
    c.pml={};c.pml.arch.msr=0x10;c.pml.arch.sr[0]=1;
    // VSID1, page0: primary PTEG=0x40; secondary=(~1 & 1023)*64=0xff80.
    put(ram,0x40,0x80000080);put(ram,0x44,2);
    NsOperandField f=ns_operand_read(r,2,0x100,4);
    assert(f.data.status==NS_UI_OK && f.first.status==PAGED_MMU_DATA_RESOLVED_PTE && f.first.pte0_address==0x40 && !f.first.pte_secondary);
    put(ram,0x40,0);put(ram,0xff80,0x800000c0);put(ram,0xff84,0x1002);
    f=ns_operand_read(r,2,0x100,4);
    assert(f.data.status==NS_UI_OK && f.first.pte_secondary && f.first.pa==0x1100);
    c.pml.arch.sr[0]|=0x40000000;put(ram,0xff84,0x1000);
    f=ns_operand_read(r,2,0x100,4);assert(f.data.status==NS_UI_UNAVAILABLE && f.first.status==PAGED_MMU_DATA_PROTECTION);
    fail_copy=1;f=ns_operand_read(r,2,0x100,4);assert(f.data.status==NS_UI_UNAVAILABLE && f.first.status==PAGED_MMU_DATA_BACKEND_FAILURE);fail_copy=0;
    put(ram,0xff80,0);f=ns_operand_read(r,2,0x100,4);assert(f.data.status==NS_UI_UNAVAILABLE && f.first.status==PAGED_MMU_DATA_TRANSLATION_MISS);
    c={};c.view=v;c.pml_ok=c.pml_active=c.metadata_ok=1;c.pml.arch.msr=0x10;c.pml.arch.sr[0]=1;
    put(ram,0x40,0x80000080);put(ram,0x44,2);
    memcpy(saved_ram,ram,sizeof(ram));memcpy(saved_emu,emu,sizeof(emu));
    const pml_capture_state_t prior=c.pml;
    ns_operand_collect(c,v,0x100,0x180,0x200,copy,NULL);
    assert(c.metadata_ok && !memcmp(&prior,&c.pml,sizeof(prior)) && !memcmp(saved_ram,ram,sizeof(ram)) && !memcmp(saved_emu,emu,sizeof(emu)));
    c.pte_n=c.pte_changed=c.pte_overflow=0;c.metadata_ok=1;mutate_pte=1;observed=&c;
    ns_operand_collect(c,v,0x100,0x180,0x200,copy,NULL);
    assert(c.pte_changed && !c.metadata_ok);
    c={};c.view=v;c.pml_ok=c.metadata_ok=1;
    put(ram,0x200,4);ns_operand_collect(c,v,0x100,0x180,0x200,copy,NULL);
    assert(c.domain[1].field[3].data.status==NS_UI_BOUNDS && c.domain[1].field[4].data.status==NS_UI_NOT_CAPTURED);
    put(ram,0x200,0);ns_operand_collect(c,v,0x100,0x180,0x200,copy,NULL);
    assert(c.domain[1].field[2].data.status==NS_UI_OK && c.domain[1].field[3].data.status==NS_UI_NULL);
    c={};c.view=v;c.view.rom_base=0x50000000;c.view.rom_size=16;c.pml_ok=c.metadata_ok=1;
    ns_operand_collect(c,c.view,0x100,0x180,0x200,copy,NULL,0x50000008);
    assert(c.domain[0].field[6].data.status==NS_UI_OK && c.domain[0].field[6].data.bytes[0]==0xfe);
    assert(c.domain[1].field[6].data.status==NS_UI_OK && c.domain[1].field[6].data.bytes[0]==0xa1);
    assert(c.domain[2].field[6].data.status==NS_UI_OK && c.domain[2].field[6].first.status==PAGED_MMU_DATA_RESOLVED_REAL);
    assert(ns_operand_read(r,1,0x5000000f,2,true).data.status==NS_UI_BOUNDS);
    c.pml.arch.msr=0x10;NsOperandField code=ns_operand_read(r,2,0x50000008,2,true);
    assert(code.data.status==NS_UI_UNAVAILABLE && code.first.status==PAGED_MMU_DATA_TRANSLATION_MISS);
    uint32_t refused=0;assert(!ns_operand_pte(&r,0x50000008,&refused));
    c.pte_n=NS_OPERAND_PTES;uint32_t out=0;
    assert(!ns_operand_pte(&r,0,&out) && c.pte_overflow==1);
    printf("PASS per_capture=%zu\n",sizeof(c));
}
