// Standalone pure-model controls, deliberately not linked into the emulator.
#include "../../include/ns_copy_call_window_model.h"
#include <assert.h>
#include <stdio.h>
using namespace newsheep::copywindow;
int main() {
    uint8_t resource[6022], dest[848];
    uint32_t x=0x97138524u;
    for (size_t i=0;i<sizeof(resource);++i) { x^=x<<13; x^=x>>17; x^=x<<5; resource[i]=uint8_t(x); }
    memset(dest,0xcd,sizeof(dest));
    Capture c={{1,2,3,4,1,0x50123400,0x02000010,7},0x1000120c,0x10002010,848,resource,dest,848,true};
    Model m; assert(m.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
    assert(m.phase==pending && m.count==848 && m.resource_offset==0);
    c.destination_bytes=resource;
    assert(m.before_return(0x500f5080,0x4d820020,0x20000000,c));
    assert(m.phase==pre_return && !memcmp(m.after_destination,resource,848));
    assert(!m.before_return(0x500f5098,0x4e800020,0,c));
    assert(!m.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
    unsigned checks=5;
    for (unsigned n=0;n<20;++n) {
        Model t; Capture bad=c;
        uint32_t pc=0x500f4e20,op=0x2c850080; bool hash=true;
        switch(n) {
        case 0:pc+=4;break; case 1:op^=1;break; case 2:hash=false;break;
        case 3:bad.coherent=false;break; case 4:bad.source_bytes=0;break;
        case 5:bad.destination_bytes=0;break;case 6:bad.count=128;break;
        case 7:bad.count=65537;break;case 8:bad.size=847;break;
        case 9:bad.identity.run=0;break;case 10:bad.identity.cpu=0;break;
        case 11:bad.identity.context=0;break;case 12:bad.identity.depth=0;break;
        case 13:bad.identity.lr=0;break;case 14:bad.identity.lr|=1;break;
        case 15:bad.destination=bad.source;break;
        case 16:bad.source=0xffffff00;break;
        case 17:bad.destination=0xffffff00;break;
        case 18:bad.source_bytes=dest;break;
        case 19:bad.source_bytes=dest;bad.count=129;bad.size=129;break;
        }
        // Last case uses a safe buffer with no content match, not an OOB read.
        if(n==19) bad.source_bytes=dest;
        assert(!t.enter(pc,op,bad,resource,sizeof(resource),hash));
        assert(t.phase==idle); checks+=2;
    }
    for(unsigned n=0;n<16;++n) {
        Model t; assert(t.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
        Capture bad=c; uint32_t pc=0x500f5080,op=0x4d820020,cr=0x20000000;
        switch(n) {
        case 0:pc+=4;break;case 1:op^=1;break;case 2:pc=0x500f4e9c;break;
        case 3:++bad.identity.cpu;break;case 4:++bad.identity.context;break;
        case 5:++bad.identity.depth;break;case 6:++bad.identity.mapping;break;
        case 7:++bad.identity.lr;break;case 8:++bad.identity.run;break;
        case 9:++bad.identity.msr;break;case 10:++bad.identity.sr_hash;break;
        case 11:++bad.source;break;case 12:++bad.destination;break;
        case 13:--bad.size;break;case 14:bad.coherent=false;break;
        case 15:bad.source_bytes=0;break;
        }
        assert(!t.before_return(pc,op,cr,bad)); assert(t.phase==incomplete);
        assert(!t.before_return(0x500f5098,0x4e800020,0,c)); checks+=4;
    }
    Model nested; assert(nested.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
    assert(!nested.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
    assert(nested.phase==incomplete);checks+=3;
    Model missing;assert(missing.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));
    missing.invalidate();assert(missing.phase==incomplete);checks+=2;
    // Short partial copy and unconditional genuine tail pre-return are supported.
    Capture partial=c;partial.source_bytes=resource+800;partial.count=800;partial.size=800;
    Model p;assert(p.enter(0x500f4e20,0x2c850080,partial,resource,sizeof(resource),true));
    assert(p.resource_offset==800);assert(p.before_return(0x500f5098,0x4e800020,0,partial));checks+=3;
    Capture whole=c;whole.count=6022;whole.size=848;whole.destination=0x10004000;Model w;
    assert(w.enter(0x500f4e20,0x2c850080,whole,resource,sizeof(resource),true));
    assert(w.count==6022 && w.captured_size==848);
    assert(!w.before_return(0x500f5080,0x4d820020,0,whole));
    assert(w.phase==pending);
    assert(w.before_return(0x500f5098,0x4e800020,0,whole));checks+=5;
    uint8_t with_header[6038];for(unsigned i=0;i<16;++i)with_header[i]=uint8_t(0x80+i);
    memcpy(with_header+16,resource,6022);
    Capture h=c;h.source_bytes=with_header;h.count=800;h.size=800;
    Model h16;assert(h16.enter(0x500f4e20,0x2c850080,h,with_header,sizeof(with_header),true,16));
    assert(h16.resource_offset==-16);checks+=2;
    h.source_bytes=with_header+12;Model h4;
    assert(h4.enter(0x500f4e20,0x2c850080,h,with_header,sizeof(with_header),true,16));
    assert(h4.resource_offset==-4);checks+=2;
    Model bad_origin;assert(!bad_origin.enter(0x500f4e20,0x2c850080,h,with_header,sizeof(with_header),true,15));++checks;
    h.source_bytes=with_header+5974;h.count=129;h.size=129;Model short_end;
    assert(!short_end.enter(0x500f4e20,0x2c850080,h,with_header,sizeof(with_header),true,16));++checks;
    memcpy(with_header+1000,with_header,64);h.source_bytes=with_header;Model ambiguous_header;
    assert(!ambiguous_header.enter(0x500f4e20,0x2c850080,h,with_header,sizeof(with_header),true,16));++checks;
    // Ambiguous first64 bytes must refuse.
    memcpy(resource+1000,resource,64);Model duplicate;
    assert(!duplicate.enter(0x500f4e20,0x2c850080,c,resource,sizeof(resource),true));++checks;
    printf("COPY-CALL-WINDOW-MODEL PASS checks=%u runtime-linked=0 guest=UNRUN\n",checks);
}
