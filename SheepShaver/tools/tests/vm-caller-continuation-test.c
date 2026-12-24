/* Host-only state/negative tests; no guest evidence. */
#include <assert.h>
#include "../../src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h"
static char output[64000];
static void collect(const char *s) { strncat(output,s,sizeof(output)-strlen(output)-1); }
static struct NsContEvent anchor(void) {
    struct NsContEvent e={0};e.sel=3;e.a0=0xfffc;e.a0_ok=1;
    e.caller=0x201196;e.caller_ok=1;e.bytes_ok=1;e.owner_ok=1;
    e.base=0x200000;e.extent=0x6ba0;e.prefix=0xd5e69250;
    e.words[0]=0xfff4206c;e.words[1]=0x00044e90;e.words[2]=0x4a00584f;e.words[3]=0x670a206e;
    return e;
}
int main(void) {
    struct NsContinuation c;struct NsContEvent e=anchor();
    ns_cont_init(&c);assert(ns_cont_anchor(&e));
    assert(ns_cont_owner(e.base,e.extent,e.prefix,e.caller,1));
    assert(!ns_cont_owner(e.base,e.extent,e.prefix^1,e.caller,1));
    assert(!ns_cont_owner(e.base,0x119d,e.prefix,e.caller,1));
    assert(!ns_cont_owner(e.base,e.extent,e.prefix,e.caller,0)); /* valid smaller live allocation */
    e.extent=0x119d;assert(!ns_cont_anchor(&e));e=anchor();
    e.owner_ok=0;assert(!ns_cont_anchor(&e));e=anchor();
    e.bytes_ok=0;assert(!ns_cont_anchor(&e));e=anchor();
    e.words[2]^=1;ns_cont_arrival(&c,e,1);assert(c.n==0&&c.rejected==1);
    ns_cont_step(&c,123);ns_cont_report(&c,collect);
    assert(strstr(output,"witness=1")&&strstr(output,"stored=0"));
    ns_cont_init(&c);e=anchor();e.first_raw=999;e.returned_witness=999;ns_cont_arrival(&c,e,1);
    assert(c.window[0].event[0].first_raw==0 && c.window[0].event[0].returned_witness==0);
    ns_cont_return(&c,NS_CONT_BRIDGE,0);ns_cont_step(&c,e.caller);
    assert(c.window[0].event[0].answer_state==NS_CONT_BRIDGE);
    assert(c.window[0].event[0].answer==0 && c.window[0].event[0].raw_seen);
    e.a0_ok=0;e.caller_ok=0;e.bytes_ok=0;e.owner_ok=0;
    ns_cont_arrival(&c,e,0);assert(c.window[0].n==2);
    assert(c.window[0].event[1].ordinal==2&&!c.window[0].event[1].a0_ok);
    ns_cont_return(&c,NS_CONT_UNREADABLE,0);
    assert(c.window[0].event[1].answer_state==NS_CONT_UNREADABLE);
    ns_cont_arrival(&c,e,0);ns_cont_arrival(&c,e,0);
    assert(c.window[0].event[2].answer_state==NS_CONT_ABANDONED);
    for(unsigned i=4;i<33;++i) ns_cont_arrival(&c,e,0);
    assert(c.window[0].n==33 && c.window[0].capped);
    assert(c.window[0].event[32].answer_state==NS_CONT_PENDING);
    ns_cont_return(&c,NS_CONT_SAMPLE_RELAXED,7);
    ns_cont_arrival(&c,e,0);
    assert(c.window[0].n==33 && c.window[0].event[32].answer==7);
    ns_cont_return(&c,NS_CONT_BRIDGE,9); /* wrong generation cannot overwrite */
    assert(c.window[0].event[32].answer==7);
    c.losses=3;output[0]=0;ns_cont_report(&c,collect);
    assert(strstr(output,"arrivals_end=CAP32")&&strstr(output,"losses_end=3"));
    ns_cont_init(&c);e=anchor();ns_cont_arrival(&c,e,1);
    ns_cont_foreign(&c);ns_cont_return(&c,NS_CONT_BRIDGE,0);
    assert(c.arrivals==1 && c.window[0].event[0].answer_state==NS_CONT_ABANDONED);
    ns_cont_init(&c);e=anchor();
    for(unsigned i=0;i<5;++i) ns_cont_arrival(&c,e,1);
    assert(c.n==4&&c.anchors==5&&c.overflow==1&&c.first_dropped==5&&c.last_dropped==5);
    output[0]=0;ns_cont_report(&c,collect);
    assert(strstr(output,"answer_state=0")&&strstr(output,"answers_end=PROCESS_END"));
    puts("vm-caller-continuation: PASS (shrink, refused pins, live absent anchor, invalid rows, zero/read failure, cap/pending/generation/overflow)");
    return 0;
}
