#include "ns_post_sweep_caller.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace ns_post_sweep_caller;
static uint32_t base = 0x002c9ff0;
static bool fail_reads;
static int rd32(uint32_t a, uint32_t *v) {
    if (a == 0x1804) *v = base + 0x6a6e;
    else if (a == 0x0570) *v = base + 0x4ba8;
    else return 0;
    return 1;
}
static int rd8(uint32_t a, uint8_t *v) {
    if (fail_reads || a < 0x1000) return 0;
    *v = (uint8_t)a; return 1;
}
static Arch arch(uint32_t a7=0x07e13540, uint32_t d0=13) {
    Arch a; memset(&a, 0, sizeof a); a.a[7]=a7; a.d[0]=d0;
    a.a[0]=0x1111; a.a[1]=0x2222; a.sr=0x2700; return a;
}
int main() {
    Recorder r; Arch a=arch();
    r.observe(base+RETURN_R24,a,rd8); assert(r.phase()==WAIT_BASE); // false early
    assert(r.derive(rd32)); assert(r.phase()==WAIT_RETURN);
    r.observe(0x12345678,a,rd8); assert(r.phase()==WAIT_RETURN); // order enforced
    r.observe(base+RETURN_R24,a,rd8); assert(r.phase()==WAIT_OUTSIDE);
    r.observe(base+0x100,a,rd8); assert(r.phase()==WAIT_OUTSIDE);
    r.observe(base+EXTENT,a,rd8); assert(r.phase()==WAIT_OUTSIDE); // final payload PC token
    r.observe(0,a,rd8); r.observe(1,a,rd8); assert(r.phase()==WAIT_OUTSIDE); // no PC underflow
    r.observe(0x002d222a,a,rd8); assert(r.phase()==WAIT_BRIDGE);
    assert(r.outside().pc==0x002d2228 && r.outside().base==base);
    r.observe(0x5000002c,a,rd8); assert(r.phase()==WAIT_BRIDGE); // not stack bridge
    r.observe(0x07e13532,a,rd8); assert(r.phase()==WAIT_REENTRY); // measured +0x1fc2
    r.observe(base+0x100,a,rd8); assert(r.phase()==WAIT_REENTRY);
    Arch sel=arch(0x07e13540,12);
    r.observe(base+DISPATCH_R24,sel,rd8); assert(r.phase()==DONE);
    assert(r.reentry().arch.d[0]==12 && r.bridge().pc==0x07e13530);
    for(int i=0;i<10000;i++) r.observe(base+DISPATCH_R24,sel,rd8); // bounded after done
    assert(r.phase()==DONE && r.reentry().arch.d[0]==12);
    FILE *rf=tmpfile(); assert(rf); r.report(rf); fflush(rf); rewind(rf);
    char reportbuf[8192]; size_t rn=fread(reportbuf,1,sizeof(reportbuf)-1,rf);
    reportbuf[rn]=0; fclose(rf);
    assert(strstr(reportbuf,"d=0000000c,00000000,00000000,00000000,00000000,00000000,00000000,00000000"));
    assert(strstr(reportbuf,"a=00001111,00002222,00000000,00000000,00000000,00000000,00000000,07e13540"));
    assert(strstr(reportbuf,"code_start=002ceb88"));
    assert(strstr(reportbuf,"stack_start=07e13520"));

    Recorder edge; base=0x002c9ff0; assert(edge.derive(rd32));
    Arch edgea=arch(0x07e1fff0); edge.observe(base+RETURN_R24,edgea,rd8);
    edge.observe(0x002d222a,edgea,rd8);
    edge.observe(0x07e20002,edgea,rd8); assert(edge.phase()==WAIT_BRIDGE); // adjacent segment rejected
    edge.observe(0x07e1ff02,edgea,rd8); assert(edge.phase()==WAIT_REENTRY); // same-segment boundary accepted

    r.reset(); base=0x00300000; assert(r.derive(rd32)); // relocation/re-entry
    fail_reads=true; r.observe(base+RETURN_R24,a,rd8); r.observe(0x00310002,a,rd8);
    assert(r.outside().valid && r.outside().code_valid[0]==0 && r.outside().stack_valid[0]==0);
    r.observe(0x07e13532,a,rd8); r.observe(base+DISPATCH_R24,sel,rd8); assert(r.phase()==DONE);

    Recorder bad; base=0xfffffff0; assert(!bad.derive(rd32)); // extent wrap rejected
    puts("test_ns_post_sweep_caller: PASS (phase/order/early/relocation/read-fail/bounds/re-entry)");
}
