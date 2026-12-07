#include "ns_input_phase_transport.h"
#include <cassert>
#include <string>
#include <iostream>
using namespace ns_input_phase;
static NSInputPhaseSnapshot sample(uint64_t ordinal=1) {
    return {0,0,0,0,0,1,0,ordinal,0,0,true,true};
}
static void refused(const char *expected,const NSInputPhaseSnapshot &a,
                    const NSInputPhaseSnapshot &b,uint64_t edges=0) {
    assert(!strcmp(expected,ns_input_phase_check(a,b,edges,edges)));
}
int main() {
    const char *run="0123456789abcdef0123456789abcdef";
    std::string endpoint(64,'a');
    Control c{};
    auto wire=std::string("NS-INPUT-PHASE/1 ")+run+" begin 1 -";
    assert(parse(wire.data(),wire.size(),run,c) && c.kind==begin && c.tx==1);
    for (auto bad:{"begin 0 -","begin 01 -","end 1 -","begin 18446744073709551616 -",
                   "begin 1 - extra","unknown 1 -"}) {
        auto w=std::string("NS-INPUT-PHASE/1 ")+run+" "+bad;
        assert(!parse(w.data(),w.size(),run,c));
    }
    assert(!parse(wire.data(),wire.size(),"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",c));
    wire.push_back(0); assert(!parse(wire.data(),wire.size(),run,c));
    auto a=sample(), b=sample(2); b.talk=2;
    refused("accounted",a,b);
    b.talk=1; refused("inactive-talk",a,b); b.talk=2;
    b.hardware=false; refused("mode-off",a,b); b.hardware=true;
    b.valid=false; refused("lifetime",a,b); b.valid=true;
    b.epoch=1; refused("reset",a,b); b.epoch=0;
    b.p=1; refused("pending",a,b); b.p=0;
    a.p=1; refused("pending",a,b); a.p=0;
    b.held=1; refused("held-key",a,b); b.held=0;
    b.ordinal=1; refused("wrap-order",a,b); b.ordinal=2;
    a.talk=3; refused("wrap-order",a,b); a.talk=1;
    b.a=b.o=1; refused("overflow",a,b,1); b.a=b.o=0;
    b.a=b.e=b.r=1; refused("reset-discard",a,b,1); b.a=b.e=b.r=0;
    b.a=1; refused("conservation",a,b,1); b.a=0;
    refused("source-consumer-adb",a,b,1);
    Transport t;
    auto *start=t.append(begin,1,1);
    assert(!strcmp(t.consume_marker(start,a).status,"begun"));
    t.append(key,1,0,42,true); t.consume_key(42,true,true);
    t.append(key,1,0,42,false); t.consume_key(42,false,true);
    t.pointer(1);
    auto *finish=t.append(end,1,1,0,false,endpoint.c_str());
    b.a=b.e=b.d=2;
    auto receipt=t.consume_marker(finish,b);
    assert(!strcmp(receipt.status,"accounted") && receipt.marker.pointers==1);
    t.append(begin,1,1); assert(t.failure && !strcmp(t.failure,"duplicate-order-owner"));
    for (unsigned which=0;which<8;which++) {
        Transport f; auto *beginning=f.append(begin,1,1); f.consume_marker(beginning,a);
        if (which==0) f.append(key,2,0,42,true);
        if (which==1) f.pointer(2);
        if (which==2) f.disconnect(1);
        if (which==3) { f.append(key,1,0,42,true); f.consume_key(42,true,false); }
        if (which==4) f.fail("input-push");
        if (which==5) f.append(begin,1,2);
        auto *ending=f.append(which==6?cancel:end,1,1,0,false,which==7?"":endpoint.c_str());
        auto r=f.consume_marker(ending,b);
        assert(strcmp(r.status,"accounted"));
        f.fail("later-error"); assert(strcmp(f.failure,"later-error"));
    }
    Transport full;
    for (unsigned i=0;i<capacity;i++) assert(full.append(key,1,0,42,true));
    assert(!full.append(key,1) && !strcmp(full.failure,"record-cap"));
    Transport phases;
    for (unsigned i=1;i<=phase_cap;i++) {
        auto *p=phases.append(begin,1,i); phases.consume_marker(p,a);
        auto live=sample(2); live.talk=2;
        p=phases.append(end,1,i,0,false,endpoint.c_str()); phases.consume_marker(p,live);
        assert(!phases.failure);
    }
    phases.append(begin,1,phase_cap+1); assert(!strcmp(phases.failure,"marker-cap"));
    Transport phase_limit; phase_limit.phases=phase_cap;
    phase_limit.append(begin,1,1); assert(!strcmp(phase_limit.failure,"phase-cap")); // first failure retained
    Transport close; close.closed=true;
    assert(!close.append(begin,1,1) && !strcmp(close.failure,"post-exit"));
    Transport order; auto *o=order.append(begin,1,1);
    order.append(key,1,0,42,true); order.consume_key(42,true,true);
    assert(!strcmp(order.failure,"consumer-order")); order.consume_marker(o,a);
    std::cout << "phase production core: parser, order, snapshots, contamination, lifecycle and caps PASS\n";
}
