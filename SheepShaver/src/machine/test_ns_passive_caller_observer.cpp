// Guest-free compiled fixture uses the production Writer/branch/Core seams.
#include "ns_passive_caller_observer.h"
#include <assert.h>
#include <string>
#include <thread>
#include <vector>
using namespace ns_passive_caller;
static const char nonce[]="host_fixture_20261016";
struct Fixture {
    Snapshot s;
    Fixture() { s.available=true; s.cpu=1; s.scope=7; s.depth=1; s.pc=0xf10604;
        s.lr=0xf1001c; s.gpr[12]=0xfe0001f; s.sp=s.gpr[1]=0x1000;
        s.pml_available=true; s.pml_equal=true; }
};
static bool read(void *ctx,Snapshot &s) { errno=EDOM; s=static_cast<Fixture*>(ctx)->s; return s.available; }
static bool sink(void *ctx,const char *p,size_t n) { static_cast<std::string*>(ctx)->append(p,n); return true; }
static std::string finish(Core &c) { std::string s; assert(c.finish(sink,&s)); assert(!c.finish(sink,&s)); return s; }
static void arm(Core &c) { assert(c.configure("1",nonce)); }
static void good_writer(Core &c,Fixture &f) {
    errno=E2BIG;
    Writer w(c,read,&f,0x7d9903a6,f.s.gpr[12]); assert(errno==E2BIG);
    f.s.sdr1=f.s.gpr[12]; w.assigned(); assert(errno==E2BIG);
    ++f.s.pml_generation; w.notified(true); assert(errno==E2BIG);
}
int main(int argc,char **argv) {
    if(argc==2 && !strcmp(argv[1],"packet")) {
        Core c; arm(c); Fixture f;
        f.s.pc=0xf10000; f.s.lr=0x104;
        branch(c,read,&f,0x100,0x48f0ff01,0x888,0xf10000,true);
        f.s.pc=0xf104a8; f.s.lr=0xf1001c; f.s.cr=0x20000000;
        branch(c,read,&f,0xf10018,0x41820491,0x104,0xf104a8,true);
        f=Fixture(); good_writer(c,f);
        const std::string packet=finish(c); fwrite(packet.data(),1,packet.size(),stdout); return 0;
    }
    { Core c; Fixture f; good_writer(c,f); assert(!c.enabled()); }
    { Core c; assert(!c.configure("1","bad")); assert(!c.configure("0",nonce)); }
    { Core c; arm(c); Fixture f; good_writer(c,f); assert(finish(c).find("POST_NOTIFY")!=std::string::npos); }
    for (unsigned fault=0;fault<10;++fault) {
        Core c; arm(c); Fixture f;
        {
            Writer w(c,read,&f,fault==0?0x60000000:0x7d9903a6,f.s.gpr[12]+(fault==9));
            f.s.sdr1=f.s.gpr[12];
            if(fault==1) ++f.s.pc;
            if(fault==2) ++f.s.lr;
            if(fault==3) ++f.s.cpu;
            if(fault==4) ++f.s.scope;
            if(fault==5) ++f.s.depth;
            if(fault==6) f.s.available=false;
            if(fault==7) ++f.s.sr[3];
            w.assigned(); if(fault!=8) w.notified(true);
        }
        std::string packet=finish(c);
        assert(packet.find("\"reason\":\"bounded-window\"")==std::string::npos);
    }
    { Core c; arm(c); Fixture f;
      Writer w(c,read,&f,0x7d9903a6,f.s.gpr[12]);
      f.s.sdr1=f.s.gpr[12]; std::thread t([&]{w.assigned();}); t.join(); w.notified(true);
      assert(finish(c).find("foreign-cpu-thread-depth-or-scope")!=std::string::npos); }
    { Core c; arm(c); Fixture f;
      for(unsigned i=0;i<257;++i) { Event e; e.state=f.s; c.record(e); }
      assert(finish(c).find("ring-overflow")!=std::string::npos); }
    // Conditional link executes LK even on the not-taken path. A taken edge to
    // PC+4 must remain distinguishable from a not-taken edge to that address.
    struct BranchCase { uint32_t op,site,oldlr,ctr,cr,target; bool taken; };
    const BranchCase cases[]={
        {0x48000011,0xf10000,0x888,0,0,0xf10010,true}, // bl
        {0x41820011,0xf10000,0x888,0,0,0xf10004,false}, // beql not taken
        {0x41820005,0xf10000,0x888,0,0x20000000,0xf10004,true}, // beql +4 taken
        {0x4e800021,0xf10000,0x224,0,0,0x224,true}, // blrl old LR
        {0x4e800420,0xf10000,0x888,0x334,0,0x334,true}, // bctr
        {0x42000010,0xf10000,0x888,0,0,0xf10004,false}, // bdnz final CTR zero
        {0x42000010,0xf10000,0x888,1,0,0xf10010,true},
    };
    for(const auto &b:cases) {
        Core c; arm(c); Fixture f;
        f.s.pc=b.target; f.s.lr=(b.op&1)?b.site+4:b.oldlr; f.s.ctr=b.ctr; f.s.cr=b.cr;
        branch(c,read,&f,b.site,b.op,b.oldlr,b.target,b.taken);
        assert(finish(c).find("branch-state-mismatch")==std::string::npos);
        Core bad; arm(bad); f.s.pc=b.target+8;
        branch(bad,read,&f,b.site,b.op,b.oldlr,b.target+8,b.taken);
        assert(finish(bad).find("branch-state-mismatch")!=std::string::npos);
    }
    { Core c; arm(c); Fixture f;
      Event invalid; invalid.kind=Kind(99); invalid.state=f.s; c.record(invalid);
      assert(finish(c).find("invalid-event-kind")!=std::string::npos); }
    { Core c; arm(c); Fixture f;
      branch(c,read,&f,0x100,0x48000010,0,0x110,true);
      good_writer(c,f); // outside-window event cannot bind or poison the core
      assert(finish(c).find("branch-state-mismatch")==std::string::npos); }
    { Core c; arm(c); Fixture f;
      for(unsigned i=0;i<300;++i) { Event e;e.kind=BRANCH;e.state=f.s;c.record(e); }
      good_writer(c,f);
      std::string out=finish(c);
      assert(out.find("ring-overflow")!=std::string::npos);
      assert(out.find("POST_NOTIFY")!=std::string::npos); }
    { Core c; arm(c); std::string out;
      auto failing=[](void *p,const char *b,size_t n){static_cast<std::string*>(p)->append(b,n);errno=EIO;return false;};
      errno=E2BIG; assert(!c.finish(failing,&out)); assert(errno==E2BIG);
      assert(out.find("\"io_failed\":true")!=std::string::npos); }
    // Shutdown and capture serialize through the real production mutex.
    { Core c; arm(c); Fixture f; std::string out;
      std::thread t([&]{for(unsigned i=0;i<1000;++i){Event e;e.state=f.s;c.record(e);}});
      assert(c.finish(sink,&out)); t.join(); assert(!c.finish(sink,&out)); }
    puts("PASS passive-caller production seam controls");
}
