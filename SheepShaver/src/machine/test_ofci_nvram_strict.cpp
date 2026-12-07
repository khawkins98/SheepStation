#include "trampoline_ofci_shim.h"
#include "nvram_ofci_bridge.h"
#include "ofci_interval_allocator.h"
#include <vector>
#include <string>
#include <algorithm>
#include <functional>
#include <thread>
#include <fstream>
#include <dirent.h>
#include <unistd.h>
#include <cerrno>
using namespace ns_nvram;
static unsigned checks;
#define CHECK(x) do { ++checks; if(!(x)) {fprintf(stderr,"strict line %d check %u\n",__LINE__,checks);abort();} } while(0)
static uint32_t word(const uint8_t *b) {return uint32_t(b[0])<<24|uint32_t(b[1])<<16|uint32_t(b[2])<<8|b[3];}
static void put(uint8_t *b,uint32_t v) {for(int i=3;i>=0;--i){b[i]=uint8_t(v);v>>=8;}}
static Bytes banks() {
    Bytes b(16384,0);
    for(size_t p:{size_t(0),size_t(8192)}) {
        b[p]=0x5a;b[p+3]=2;put(&b[p+20],p?6:7);
        uint8_t sum=0;
        for(unsigned i=0;i<16;++i) {uint8_t n=uint8_t(sum+b[p+i]);sum=uint8_t(n+(n<sum));}
        b[p+1]=sum;uint32_t lo=1,hi=0;
        for(unsigned i=20;i<8192;++i){lo=(lo+b[p+i])%65521;hi=(hi+lo)%65521;}
        put(&b[p+16],hi<<16|lo);
    }
    return b; // synthetic outer banks only, no proprietary defaults/guest preference.
}
struct Segment {uint32_t pa,len;bool operator==(const Segment &b)const{return pa==b.pa&&len==b.len;}};
struct Recorded {NsOfGuestSpan span;std::vector<Segment> physical;};
struct NsOfGuestInvocation {uint64_t epoch;std::vector<Recorded> inputs;bool planned;};
struct NsOfGuestWritePlan {NsOfGuestInvocation *inv;std::vector<Recorded> outputs;bool consumed;};
struct Memory {
    enum {PAGE=4096,PAGES=300};
    Bytes bytes=Bytes(PAGE*PAGES,0xcc);
    struct Mapping {unsigned frame;bool read,write;};
    std::vector<Mapping> maps;
    uint64_t epoch=1;
    bool fail_plan=false,fail_validate=false,fail_commit=false,fatal=false;
    unsigned writes=0,plans=0;
    std::vector<NsOfGuestSpan> reads;
    std::function<void()> on_plan,on_commit;
    Memory(){for(unsigned i=0;i<PAGES;++i)maps.push_back({i,true,true});}
    bool translate(NsOfGuestSpan s,bool writing,std::vector<Segment>& out) {
        if(!s.length)return true;
        if(!s.ea||s.ea==TRAMP_OFCI_SENTINEL||(uint64_t)s.ea+s.length>bytes.size())return false;
        while(s.length) {
            auto m=maps[s.ea/PAGE];if(writing?!m.write:!m.read)return false;
            uint32_t n=std::min(s.length,uint32_t(PAGE-s.ea%PAGE));
            out.push_back({m.frame*PAGE+s.ea%PAGE,n});s.ea+=n;s.length-=n;
        }
        return true;
    }
    static bool aliases(const std::vector<Segment>&a,const std::vector<Segment>&b) {
        for(auto x:a)for(auto y:b)if(x.pa<uint64_t(y.pa)+y.len&&y.pa<uint64_t(x.pa)+x.len)return true;
        return false;
    }
    static NsOfGuestMemoryStatus begin(void*p,NsOfGuestInvocation **out){
        *out=new NsOfGuestInvocation{static_cast<Memory*>(p)->epoch,{},false};return NS_OF_GUEST_MEMORY_OK;
    }
    static NsOfGuestMemoryStatus read(void*p,NsOfGuestInvocation*i,uint32_t ea,uint32_t n,void*out){
        auto &m=*static_cast<Memory*>(p);m.reads.push_back({ea,n});Recorded r{{ea,n},{}};
        if(i->planned||i->epoch!=m.epoch||!m.translate(r.span,false,r.physical))return NS_OF_GUEST_MEMORY_REFUSED;
        uint8_t *d=(uint8_t*)out;for(auto s:r.physical){memcpy(d,&m.bytes[s.pa],s.len);d+=s.len;}
        i->inputs.push_back(r);return NS_OF_GUEST_MEMORY_OK;
    }
    static NsOfGuestMemoryStatus plan(void*p,NsOfGuestInvocation*i,const NsOfGuestSpan*sp,uint32_t n,NsOfGuestWritePlan**out){
        auto&m=*static_cast<Memory*>(p);++m.plans;
        if(m.on_plan)m.on_plan();
        if(m.fail_plan||i->planned||n>NS_OFCI_MAX_OUTPUTS)return NS_OF_GUEST_MEMORY_REFUSED;
        std::unique_ptr<NsOfGuestWritePlan> q(new NsOfGuestWritePlan{i,{},false});
        for(unsigned k=0;k<n;++k){Recorded r{sp[k],{}};if(!m.translate(r.span,true,r.physical))return NS_OF_GUEST_MEMORY_REFUSED;
            for(auto&v:i->inputs)if(aliases(r.physical,v.physical))return NS_OF_GUEST_MEMORY_REFUSED;
            for(auto&v:q->outputs)if(aliases(r.physical,v.physical))return NS_OF_GUEST_MEMORY_REFUSED;
            q->outputs.push_back(r);}
        i->planned=true;*out=q.release();return NS_OF_GUEST_MEMORY_OK;
    }
    static NsOfGuestMemoryStatus validate(void*p,NsOfGuestWritePlan*q){
        auto&m=*static_cast<Memory*>(p);if(m.fail_validate||q->consumed||q->inv->epoch!=m.epoch)return NS_OF_GUEST_MEMORY_REFUSED;
        for(auto&r:q->inv->inputs){std::vector<Segment> v;if(!m.translate(r.span,false,v)||v!=r.physical)return NS_OF_GUEST_MEMORY_REFUSED;}
        for(auto&r:q->outputs){std::vector<Segment> v;if(!m.translate(r.span,true,v)||v!=r.physical)return NS_OF_GUEST_MEMORY_REFUSED;}
        return NS_OF_GUEST_MEMORY_OK;
    }
    static NsOfGuestMemoryStatus commit(void*p,NsOfGuestWritePlan*q,const NsOfGuestOutput*o,uint32_t n){
        auto&m=*static_cast<Memory*>(p);if(m.on_commit)m.on_commit();
        if(m.fatal)return NS_OF_GUEST_MEMORY_UNREPORTED_FATAL;
        if(m.fail_commit||validate(p,q)||n!=q->outputs.size())return NS_OF_GUEST_MEMORY_REFUSED;
        for(unsigned k=0;k<n;++k)if(o[k].length>q->outputs[k].span.length)return NS_OF_GUEST_MEMORY_REFUSED;
        q->consumed=true;
        for(unsigned k=0;k<n;++k){uint32_t left=o[k].length;const uint8_t*d=(const uint8_t*)o[k].bytes;
            for(auto s:q->outputs[k].physical){unsigned z=std::min(left,s.len);if(z)memcpy(&m.bytes[s.pa],d,z);left-=z;d+=z;m.writes+=z;if(!left)break;}}
        return NS_OF_GUEST_MEMORY_OK;
    }
    static void release(void*,NsOfGuestWritePlan*q){delete q;}
    static void end(void*,NsOfGuestInvocation*i){delete i;}
    NsOfGuestMemoryProvider provider(){return {1,sizeof(NsOfGuestMemoryProvider),this,begin,read,plan,validate,commit,release,end};}
    void text(unsigned ea,const char*s){memcpy(&bytes[ea],s,strlen(s)+1);}
};
struct Fixture {
    std::string dir;
    DurableFlash owner;
    OfNvramBridge bridge;
    of_ci_context *ctx;
    Memory mem;
    NsOfGuestMemoryProvider provider;
    int expected_callback=OF_CI_OK;
    unsigned persistence=0;
    bool fail_io=false,attached=false;
    std::function<void()> during;
    Fixture(bool attach=false):bridge(owner),ctx(NULL),provider(mem.provider()),attached(attach) {
        char tmp[]="/tmp/ns-ofci-strict-XXXXXX";CHECK(mkdtemp(tmp));dir=tmp;
        CHECK(owner.open_firmware_owned(dir,"vm",Bytes(MicronFlash::capacity,0xff),fault,this)==Error::missing);
        CHECK(owner.initialize(banks())==Error::ok);
        auto backend=bridge.callbacks(this,execute);ctx=attach?of_ci_create_core99_nvram_attachment(&backend):of_ci_create_core99_nvram(&backend);CHECK(ctx);
    }
    ~Fixture(){of_ci_destroy(ctx);owner.close();DIR*d=opendir(dir.c_str());if(d){while(auto e=readdir(d)){if(e->d_name[0]!='.')unlink((dir+"/"+e->d_name).c_str());}closedir(d);}rmdir(dir.c_str());}
    static int fault(const char *stage,void *p) {
        auto &f=*static_cast<Fixture*>(p);
        if(f.fail_io&&!strcmp(stage,"write")){f.fail_io=false;return EIO;}return 0;
    }
    static void execute(void*p,void(*job)(void*),void*a){auto&f=*static_cast<Fixture*>(p);++f.persistence;if(f.during)f.during();std::thread t(job,a);t.join();}
    int call(const char*service,std::vector<uint32_t> args,unsigned nr=1,uint32_t ga=0x400){
        mem.text(0x1000,service);put(&mem.bytes[ga],0x1000);put(&mem.bytes[ga+4],(uint32_t)args.size());put(&mem.bytes[ga+8],nr);
        for(unsigned i=0;i<args.size();++i)put(&mem.bytes[ga+12+4*i],args[i]);
        for(unsigned i=0;i<nr;++i)put(&mem.bytes[ga+12+4*args.size()+4*i],0xabcdef12);
        char err[160];int ret=123;int rc=attached?tramp_ofci_marshal_attached(ctx,ga,&provider,&ret,err,sizeof err):tramp_ofci_marshal_strict(ctx,ga,&provider,&ret,err,sizeof err);
        if(!rc)CHECK(ret==expected_callback);return rc;
    }
    uint32_t result(unsigned ni,unsigned i=0){return word(&mem.bytes[0x400+12+4*ni+4*i]);}
    uint32_t open(const char*path="/nvram"){mem.text(0x1100,path);CHECK(!call("open",{0x1100}));return result(1);}
    uint64_t generation(){std::ifstream f(dir+"/state.v1",std::ios::binary);Bytes b(std::istreambuf_iterator<char>(f),{});Snapshot s;CHECK(decode_for_layout(b,"vm",Layout::core99_parameter_banks,s)==Error::ok);return s.generation;}
};
struct Lifecycle {
    bool pending=false,exited=false,quiesced=false;uint64_t serial=0;
    of_ci_effect_kind kind=OF_EFFECT_EXIT;
    static bool available(void*,of_ci_effect_kind k) {return k==OF_EFFECT_EXIT||k==OF_EFFECT_QUIESCE;}
    static int prepare(void*p,of_ci_effect_kind k,uint32_t,uint32_t,uint32_t,uint32_t*,uint64_t*t) {
        auto &s=*static_cast<Lifecycle*>(p);if(s.pending||s.exited) return 1;
        s.pending=true;s.kind=k;*t=++s.serial;return 0;
    }
    static void finish(void*p,uint64_t t,bool delivered) {
        auto &s=*static_cast<Lifecycle*>(p);CHECK(s.pending&&t==s.serial);
        if(delivered) {if(s.kind==OF_EFFECT_EXIT)s.exited=true;else s.quiesced=true;}
        s.pending=false;
    }
    of_ci_effect_authority authority(){return {this,available,prepare,finish};}
};
static void direct_claim_alignment_controls() {
    const unsigned before=checks;
    const uint32_t sizes[]={0x180000,0x20,0xa0,0x140,0xc0,0x33,0x400000};
    const uint32_t aligns[]={0x8000,4,4,4,4,2,4};
    // Same request history as the retained client, through the REAL strict
    // marshaller/stage and interval authority; backing/CPU are synthetic.
    {newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();
        CHECK(alloc.admit(0x1000000,0x2000000,NULL,0));Fixture f;
        CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));
        uint32_t small=0;
        for(unsigned i=0;i<7;++i) {
            CHECK(!f.call("claim",{0,sizes[i],aligns[i]}));
            const uint32_t base=f.result(3);
            CHECK(base!=UINT32_MAX && !(base&0xfffu));
            CHECK(!(base&(aligns[i]-1)) && alloc.owns(base,sizes[i]));
            if(i==5) small=base;
        }
        CHECK(alloc.owns(small,0x33));CHECK(!alloc.owns(small,0x1000));
        // Stronger alignment reserves no padding and changes no release key.
        f.expected_callback=OF_CI_FAIL;
        CHECK(!f.call("release",{small,0x1000},0));CHECK(alloc.owns(small,0x33));
        f.expected_callback=OF_CI_OK;
        f.mem.on_commit=[&]{CHECK(alloc.owns(small,0x33));};
        CHECK(!f.call("release",{small,0x33},0));CHECK(!alloc.owns(small,0x33));
        f.mem.on_commit=nullptr;
        // align0 remains exact, including unaligned fixed addresses and overlap.
        const uint32_t fixed=0x1f00001;
        CHECK(!f.call("claim",{fixed,7,0}));CHECK(f.result(3)==fixed && alloc.owns(fixed,7));
        CHECK(!f.call("claim",{fixed+1,1,0}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("release",{fixed,7},0));CHECK(!alloc.owns(fixed,7));
        CHECK(!f.call("claim",{0,1,0x1800}));
        const uint32_t rounded=f.result(3);CHECK(rounded!=UINT32_MAX && !(rounded&0x1fffu));
        CHECK(alloc.owns(rounded,1));CHECK(!alloc.owns(rounded,0x1000));
        CHECK(!f.call("claim",{0,1,0x80000001}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("claim",{0,UINT32_MAX,4}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("claim",{0,0,4}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(alloc.owns(rounded,1)); // Failed stronger requests publish nothing.
    }
    // Fragment the same owner with generic byte allocations, then cross only
    // the strict service boundary for the final claim. A generic floor would
    // destroy the old-byte-history control rather than fix the adapter.
    {newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();
        CHECK(alloc.admit(0x1000000,0x2000000,NULL,0));
        const uint32_t old[]={0x1000000,0x1180000,0x1180020,0x11800c0,0x1180200,0x11802c0};
        uint32_t base=0;uint64_t ticket=0;
        for(unsigned i=0;i<6;++i) {
            CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,sizes[i],aligns[i],&base,&ticket));
            CHECK(base==old[i]);a.finish(a.owner,ticket,true);CHECK(alloc.owns(base,sizes[i]));
        }
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,0x400000,4,&base,&ticket));
        CHECK(base==0x11802f4);a.finish(a.owner,ticket,false);CHECK(!alloc.owns(base,0x400000));
        {Fixture f;CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));
            f.mem.on_commit=[&]{CHECK(!alloc.owns(0x1181000,0x400000));};
            CHECK(!f.call("claim",{0,0x400000,4}));
            CHECK(f.result(3)==0x1181000 && alloc.owns(0x1181000,0x400000));
            f.mem.on_commit=nullptr;
            CHECK(!f.call("release",{0x1181000,0x400000},0));
        }
        // Undelivered normalized reservation must be cancelled and reusable.
        {Fixture f;CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));f.mem.fail_commit=true;
            CHECK(f.call("claim",{0,0x400000,4})<0);
            CHECK(!alloc.owns(0x1181000,0x400000));CHECK(!of_ci_nvram_can_seal(f.ctx));}
        {Fixture f;CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));
            CHECK(!f.call("claim",{0,0x400000,4}));
            CHECK(f.result(3)==0x1181000 && alloc.owns(0x1181000,0x400000));}
        for(unsigned i=0;i<6;++i) CHECK(alloc.owns(old[i],sizes[i]));
    }
    // A byte-sized hole can fit the generic request but no page-aligned
    // candidate. Refuse, preserving exclusions and unclaimed alignment gaps.
    {newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();
        newsheep::OfIntervalAllocator::Range excluded{0x9000,0x1000};
        CHECK(alloc.admit(0x8001,0xa000,&excluded,1));
        uint32_t base=0;uint64_t ticket=0;
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,0x100,4,&base,&ticket));
        CHECK(base==0x8004);a.finish(a.owner,ticket,false);
        {Fixture f;CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));
            CHECK(!f.call("claim",{0,0x100,4}));CHECK(f.result(3)==UINT32_MAX);
            CHECK(!alloc.owns(0x8004,0x100) && !alloc.owns(0x9000,0x100));}
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,0x100,4,&base,&ticket));
        CHECK(base==0x8004);a.finish(a.owner,ticket,true);CHECK(alloc.owns(base,0x100));
    }
    printf("Strict direct-CI alignment: %u checks PASS (real stage/interval authority; synthetic CPU/backing)\n",checks-before);
}
struct CountedAllocator {
    newsheep::OfIntervalAllocator allocator;
    of_ci_effect_authority inner;
    unsigned queried=0,prepared=0,finished=0;
    CountedAllocator():inner(allocator.authority()){CHECK(allocator.admit(0x8000,0xa000,nullptr,0));}
    static bool available(void *p,of_ci_effect_kind k){auto&s=*static_cast<CountedAllocator*>(p);++s.queried;return s.inner.available(s.inner.owner,k);}
    static int prepare(void *p,of_ci_effect_kind k,uint32_t a,uint32_t b,uint32_t c,uint32_t *r,uint64_t*t){auto&s=*static_cast<CountedAllocator*>(p);++s.prepared;return s.inner.prepare(s.inner.owner,k,a,b,c,r,t);}
    static void finish(void*p,uint64_t t,bool delivered){auto&s=*static_cast<CountedAllocator*>(p);++s.finished;s.inner.finish(s.inner.owner,t,delivered);}
    of_ci_effect_authority authority(){return {this,available,prepare,finish};}
};
static void attachment_controls(){
    const unsigned before=checks;
    // Constructor/policy separation and same-context discovery. A numeric
    // handle has no provenance outside its context in the guest ABI.
    {Fixture f(true);CHECK(of_ci_has_nvram_attachment(f.ctx));CHECK(!of_ci_requires_strict_memory(f.ctx));
        auto ph=of_dt_finddevice(f.ctx,"/nvram");CHECK(ph!=OF_INVALID_PHANDLE);
        auto chosen=of_dt_finddevice(f.ctx,"/chosen");f.mem.text(0x1100,"nvram");
        CHECK(!f.call("getprop",{chosen,0x1100,0x3000,4}));CHECK(f.result(4)==4);
        uint32_t chosen_ih=word(&f.mem.bytes[0x3000]);CHECK(of_ci_ihandle_is_node(f.ctx,chosen_ih,"nvram"));
        auto ih=f.open();CHECK(ih!=chosen_ih);
        CHECK(!f.call("instance-to-package",{ih}));CHECK(f.result(1)==ph);
        f.mem.text(0x1100,"size");CHECK(!f.call("call-method",{0x1100,ih},2));CHECK(f.result(2)==0&&f.result(2,1)==8192);
        CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2fff]=0x5c;f.mem.bytes[0x3000]=0x6d;
        CHECK(!f.call("write",{ih,0x2fff,2}));CHECK(f.persistence==1&&f.generation()==2);
        CHECK(!f.call("seek",{ih,0,32}));CHECK(!f.call("read",{ih,0x3fff,2}));
        CHECK(f.mem.bytes[0x3fff]==0x5c&&f.mem.bytes[0x4000]==0x6d);
        CHECK(!f.call("seek",{ih,0,8192}));CHECK(!f.call("read",{ih,TRAMP_OFCI_SENTINEL,10}));CHECK(f.result(3)==0);
        CHECK(!f.call("close",{ih},0));CHECK(!of_ci_ihandle_is_node(f.ctx,ih,"nvram"));
        CHECK(f.call("read",{ih,0x2000,1})<0);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;CHECK(of_ci_requires_strict_memory(f.ctx));CHECK(!of_ci_has_nvram_attachment(f.ctx));
        char err[80];int ret;CHECK(tramp_ofci_marshal_attached(f.ctx,0x400,&f.provider,&ret,err,sizeof err)<0);CHECK(of_ci_nvram_can_seal(f.ctx));}
    {of_ci_context *c=of_ci_create_core99();CHECK(c&&!of_ci_has_nvram_attachment(c)&&!of_ci_requires_strict_memory(c));
        of_cell a[5]={(of_cell)(uintptr_t)"finddevice",1,1,(of_cell)(uintptr_t)"/chosen",0};
        CHECK(of_ci_callback(c,a)==OF_CI_OK&&a[4]==of_dt_finddevice(c,"/chosen"));of_ci_destroy(c);}
    // Read-only non-NVRAM queries keep their actual tree behavior, without
    // delegating to the method-name-only legacy doubles or mutating services.
    {Fixture f(true);auto ph=of_dt_finddevice(f.ctx,"/chosen");f.mem.text(0x1100,"/chosen");
        CHECK(!f.call("finddevice",{0x1100}));CHECK(f.result(1)==ph);
        f.mem.text(0x1100,"name");CHECK(!f.call("getprop",{ph,0x1100,0x3000,64}));
        int n=of_dt_getproplen(f.ctx,ph,"name");
        CHECK(f.result(4)==(uint32_t)n&&n==7&&!memcmp(&f.mem.bytes[0x3000],"chosen",n));CHECK(!f.persistence);}
    for(const char *path:{"/absent-attachment-node","/nvram/absent-child"}) {
        Fixture f(true);f.mem.text(0x1100,path);CHECK(!f.call("finddevice",{0x1100}));
        CHECK(f.result(1)==UINT32_MAX&&!f.persistence&&of_ci_nvram_can_seal(f.ctx));}
    {Fixture f(true);CountedAllocator alloc;auto a=alloc.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,&a,nullptr));
        CHECK(f.call("claim",{0x8000,4096,0})<0);CHECK(!alloc.queried&&!alloc.prepared&&!alloc.finished);
        CHECK(!alloc.allocator.owns(0x8000,4096)&&!f.persistence&&!f.mem.writes);}
    {Fixture f(true);auto ph=of_dt_finddevice(f.ctx,"/nvram");f.mem.text(0x1100,"poison-property");
        CHECK(f.call("setprop",{ph,0x1100,0xdead0000,16})<0);
        for(auto span:f.mem.reads)CHECK(span.ea<0xdead0000);
        CHECK(of_dt_getproplen(f.ctx,ph,"poison-property")==-1&&!f.persistence&&!f.mem.writes);}
    for(const char *svc:{"unknown","claim","release","interpret","test"}) {
        Fixture f(true);Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));
        CHECK(f.call(svc,{0xdead0000,0xdead1000,0xdead2000,16})<0);
        for(auto span:f.mem.reads)CHECK(span.ea<0xdead0000); // no pointer argument decoding
        CHECK(!f.persistence&&!f.mem.writes&&life.serial==0&&!of_ci_nvram_can_seal(f.ctx));}
    for(unsigned which=0;which<3;++which){Fixture f(true);auto ih=f.open();f.mem.text(0x1100,"size");
        if(which==0)CHECK(f.call("call-method",{0x1100,ih,7},2)<0);
        else {f.mem.text(0x1100,which==1?"map":"size-extra");CHECK(f.call("call-method",{0x1100,ih},2)<0);}
        CHECK(!f.persistence);}
    for(uint32_t ih:{0u,1u,0x80000000u}) {Fixture f(true);CHECK(!of_ci_ihandle_is_node(f.ctx,ih,"nvram"));
        CHECK(f.call("write",{ih,0x2000,1})<0);CHECK(!f.persistence&&!f.mem.writes);}
    {Fixture f(true);f.mem.text(0x1100,"/chosen");CHECK(f.call("open",{0x1100})<0);CHECK(!f.persistence&&!f.mem.writes);}
    // Every entrypoint applies the context policy. Direct stage cannot borrow
    // the whole-strict allocator or unknown-method behavior.
    {Fixture f(true);CHECK(of_ci_nvram_begin_call(f.ctx));size_t n;
        of_cell a[7]={(of_cell)(uintptr_t)"claim",3,1,0,4096,4096,0};
        CHECK(of_ci_nvram_stage(f.ctx,a,&n)<0);of_ci_nvram_end_call(f.ctx,false);CHECK(!f.persistence);}
    {Fixture f(true);f.mem.text(0x1000,"claim");put(&f.mem.bytes[0x400],0x1000);put(&f.mem.bytes[0x404],3);put(&f.mem.bytes[0x408],1);
        char err[80];int ret;CHECK(tramp_ofci_marshal_strict(f.ctx,0x400,&f.provider,&ret,err,sizeof err)<0);CHECK(!f.persistence&&!f.mem.writes);}
    for(unsigned which=0;which<4;++which){Fixture f(true);auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));unsigned prior=f.mem.writes;
        if(which==0){f.mem.maps[3].read=false;CHECK(f.call("write",{ih,0x2fff,2})<0);}
        if(which==1){f.mem.maps[4].write=false;CHECK(f.call("read",{ih,0x3fff,2})<0);}
        if(which==2)CHECK(f.call("write",{ih,UINT32_MAX-1,4})<0);
        if(which==3){f.mem.maps[1].read=false;CHECK(f.call("seek",{ih,0,32},1,0xff8)<0);}
        CHECK(!f.persistence&&f.mem.writes==prior&&!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f(true);auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2000]=0x55;f.mem.fail_commit=true;
        CHECK(f.call("write",{ih,0x2000,1})<0);CHECK(f.persistence==1&&f.generation()==2);
        CHECK(!of_ci_nvram_can_seal(f.ctx));CHECK(f.owner.seal_firmware()==Error::indeterminate);}
    {Fixture f(true);auto ih=f.open();CHECK(f.owner.seal_firmware()==Error::ok);f.mem.bytes[0x2000]=0x55;
        CHECK(f.call("write",{ih,0x2000,1})<0);CHECK(!f.persistence&&!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f(true);unsigned before=0,after=0;
        for(unsigned ih=1;ih<=64;++ih)before+=of_ci_ihandle_is_node(f.ctx,ih,"nvram");
        f.mem.text(0x1100,"/nvram");f.mem.fail_commit=true;CHECK(f.call("open",{0x1100})<0);
        for(unsigned ih=1;ih<=64;++ih)after+=of_ci_ihandle_is_node(f.ctx,ih,"nvram");
        CHECK(before==after&&!f.persistence);}
    {Fixture f(true);auto ih=f.open();f.mem.fail_commit=true;CHECK(f.call("close",{ih},0)<0);CHECK(of_ci_ihandle_is_node(f.ctx,ih,"nvram"));}
    {Fixture f(true);CHECK(of_ci_nvram_begin_call(f.ctx));of_cell a[7]={(of_cell)(uintptr_t)"call-method",2,2,(of_cell)(uintptr_t)"size",1,0,0};size_t n;
        CHECK(of_ci_nvram_stage(f.ctx,a,&n)<0);of_ci_nvram_end_call(f.ctx,false);}
    {Fixture f(true);f.expected_callback=OF_CI_FAIL;CHECK(!f.call("exit",{},0));CHECK(!of_ci_nvram_exit_pending(f.ctx));}
    {Fixture f(true);Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));
        f.mem.on_commit=[&]{CHECK(!life.quiesced&&!of_ci_nvram_exit_pending(f.ctx));CHECK(!of_ci_nvram_consume_exit(f.ctx));};
        CHECK(!f.call("quiesce",{},0));CHECK(life.quiesced&&life.serial==1);f.mem.on_commit=nullptr;
        CHECK(!f.call("exit",{},0));CHECK(life.exited&&life.serial==2&&of_ci_nvram_exit_pending(f.ctx));
        CHECK(of_ci_nvram_consume_exit(f.ctx));CHECK(!of_ci_nvram_consume_exit(f.ctx));CHECK(f.call("peer",{0})<0);}
    {Fixture f(true);Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));
        CHECK(!f.call("quiesce",{},0));CHECK(f.call("quiesce",{},0)<0);CHECK(life.serial==1);}
    {Fixture f(true);Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));f.mem.fail_commit=true;
        CHECK(f.call("quiesce",{},0)<0);CHECK(!life.quiesced&&!life.pending&&life.serial==1&&!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f(true);Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));f.mem.fail_commit=true;
        CHECK(f.call("exit",{},0)<0);CHECK(!life.exited&&!of_ci_nvram_exit_pending(f.ctx)&&!of_ci_nvram_can_seal(f.ctx));CHECK(life.serial==1);}
    printf("Typed attachment: %u checks PASS (bounded provider, same durable adapters; offline only)\n",checks-before);
}
int main(){
    attachment_controls();
    direct_claim_alignment_controls();
    {newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();uint32_t out;uint64_t t;
        CHECK(!a.available(a.owner,OF_EFFECT_CLAIM));
        newsheep::OfIntervalAllocator::Range bad{0x1000,0x2000};
        CHECK(!alloc.admit(0x2000,0x3000,&bad,1));CHECK(alloc.admit(0x2001,0x4000,NULL,0));
        CHECK(!alloc.admit(0x2000,0x4000,NULL,0));
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,3,&out,&t));CHECK(out==0x2004);
        CHECK(!alloc.owns(out,1));CHECK(a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,1,&out,&t));
        a.finish(a.owner,t,false);CHECK(!alloc.owns(0x2004,1));
        for(unsigned i=0;i<newsheep::OfIntervalAllocator::capacity;++i) {
            CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,1,&out,&t));CHECK(out==0x2001+i);a.finish(a.owner,t,true);
        }
        CHECK(a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,1,&out,&t));
        CHECK(a.prepare(a.owner,OF_EFFECT_RELEASE,0x2001,2,0,&out,&t));
        CHECK(!a.prepare(a.owner,OF_EFFECT_RELEASE,0x2001,1,0,&out,&t));a.finish(a.owner,t,false);CHECK(alloc.owns(0x2001,1));
        CHECK(!a.prepare(a.owner,OF_EFFECT_RELEASE,0x2001,1,0,&out,&t));a.finish(a.owner,t,true);
        CHECK(a.prepare(a.owner,OF_EFFECT_RELEASE,0x2001,1,0,&out,&t));
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,1,&out,&t));CHECK(out==0x2001);a.finish(a.owner,t,true);}
    {newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();uint32_t out;uint64_t t;
        CHECK(alloc.admit(0xfffff000,UINT64_C(0x100000000),NULL,0));
        CHECK(a.prepare(a.owner,OF_EFFECT_CLAIM,UINT32_MAX,1,0,&out,&t));
        CHECK(a.prepare(a.owner,OF_EFFECT_CLAIM,0xfffffff0,32,0,&out,&t));
        CHECK(a.prepare(a.owner,OF_EFFECT_CLAIM,0,1,0x80000001,&out,&t));
        CHECK(!a.prepare(a.owner,OF_EFFECT_CLAIM,0xfffffff0,16,0,&out,&t));a.finish(a.owner,t,true);}

    {Fixture f;f.expected_callback=OF_CI_FAIL;
        CHECK(!f.call("unknown-service",{0xfffffff0,0,0xdeadbeef},3));
        CHECK(f.result(3)==0xabcdef12&&f.result(3,2)==0xabcdef12);
        CHECK(f.mem.writes==0&&f.persistence==0&&of_ci_nvram_can_seal(f.ctx));
        f.expected_callback=OF_CI_OK;f.mem.text(0x1100,"unknown-method");
        CHECK(!f.call("call-method",{0x1100,UINT32_MAX,0xfffffff0},3));
        CHECK(f.result(3)==UINT32_MAX&&f.result(3,1)==0xabcdef12&&f.result(3,2)==0xabcdef12);
        CHECK(f.mem.writes==4&&f.persistence==0&&of_ci_nvram_can_seal(f.ctx));
        f.mem.text(0x1100,"claim");CHECK(!f.call("test",{0x1100}));CHECK(f.result(1)==UINT32_MAX);
        f.mem.text(0x1100,"finddevice");CHECK(!f.call("test",{0x1100}));CHECK(f.result(1)==0);
        f.expected_callback=OF_CI_FAIL;CHECK(!f.call("exit",{},0));CHECK(of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;f.expected_callback=OF_CI_FAIL;f.mem.maps[3].read=false;f.mem.maps[3].write=false;
        CHECK(!f.call("unknown",{},3,0x2ff4));CHECK(f.mem.writes==0&&of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();CHECK(alloc.admit(0x8000,0xa000,NULL,0));
        CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));CHECK(!f.call("claim",{0x8000,0x1000,0}));
        f.mem.fail_commit=true;CHECK(f.call("release",{0x8000,0x1000},0)<0);CHECK(alloc.owns(0x8000,0x1000));}
    {Fixture f;Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));f.mem.fail_commit=true;
        CHECK(f.call("quiesce",{},0)<0);CHECK(!life.quiesced&&!life.pending);}
    {Fixture f;f.mem.fail_commit=true;f.expected_callback=OF_CI_FAIL;
        CHECK(f.call("unknown",{UINT32_MAX},2)<0);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;f.mem.text(0x1100,"size");CHECK(f.call("call-method",{0x1100,1,7},2)<0);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();
        newsheep::OfIntervalAllocator::Range excluded{0x8000,0x1000};
        CHECK(alloc.admit(0x8000,0x10000,&excluded,1));CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));
        f.mem.text(0x1100,"claim");CHECK(!f.call("test",{0x1100}));CHECK(f.result(1)==0);
        f.mem.on_commit=[&]{CHECK(!alloc.owns(0x9000,0x1000));};
        CHECK(!f.call("claim",{0,0x1000,0x1000}));CHECK(f.result(3)==0x9000&&alloc.owns(0x9000,0x1000));f.mem.on_commit=nullptr;
        CHECK(!f.call("claim",{0x9000,1,0}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("claim",{0x8000,1,0}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("claim",{0,0,3}));CHECK(f.result(3)==UINT32_MAX);
        f.expected_callback=OF_CI_FAIL;CHECK(!f.call("release",{0x9000,1},0));CHECK(alloc.owns(0x9000,0x1000));
        f.expected_callback=OF_CI_OK;f.mem.on_commit=[&]{CHECK(alloc.owns(0x9000,0x1000));};
        CHECK(!f.call("release",{0x9000,0x1000},0));CHECK(!alloc.owns(0x9000,0x1000));f.mem.on_commit=nullptr;
        CHECK(!of_ci_nvram_bind_effects(f.ctx,&a,NULL));CHECK(of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;newsheep::OfIntervalAllocator alloc;auto a=alloc.authority();CHECK(alloc.admit(0x8000,0x10000,NULL,0));
        CHECK(of_ci_nvram_bind_effects(f.ctx,&a,NULL));f.mem.fail_commit=true;
        CHECK(f.call("claim",{0x8000,0x1000,0})<0);CHECK(!alloc.owns(0x8000,0x1000));CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));
        f.mem.on_commit=[&]{CHECK(!life.quiesced);};CHECK(!f.call("quiesce",{},0));CHECK(life.quiesced&&of_ci_nvram_can_seal(f.ctx));
        f.mem.on_commit=[&]{CHECK(!life.exited&&!of_ci_nvram_exit_pending(f.ctx));};CHECK(!f.call("exit",{},0));
        CHECK(life.exited&&of_ci_nvram_exit_pending(f.ctx)&&!of_ci_nvram_can_seal(f.ctx));
        CHECK(of_ci_nvram_consume_exit(f.ctx));CHECK(!of_ci_nvram_consume_exit(f.ctx));CHECK(f.call("peer",{0})<0);}
    {Fixture f;Lifecycle life;auto a=life.authority();CHECK(of_ci_nvram_bind_effects(f.ctx,NULL,&a));f.mem.fail_commit=true;
        CHECK(f.call("exit",{},0)<0);CHECK(!life.exited&&!life.pending&&!of_ci_nvram_exit_pending(f.ctx));}

    {Fixture f;auto ph=of_dt_finddevice(f.ctx,"/nvram");CHECK(ph);CHECK(!of_dt_finddevice(f.ctx,"/pci/mac-io/nvram"));
        CHECK(of_dt_getproplen(f.ctx,ph,"compatible")==12);CHECK(of_dt_getproplen(f.ctx,ph,"driver,AAPL,MacOS,PowerPC")==-1);
        auto chosen=of_dt_finddevice(f.ctx,"/chosen");f.mem.text(0x1100,"nvram");CHECK(!f.call("getprop",{chosen,0x1100,0x3000,4}));
        auto ih=word(&f.mem.bytes[0x3000]);CHECK(ih);CHECK(!f.call("instance-to-package",{ih}));CHECK(f.result(1)==ph);
        f.mem.text(0x1100,"size");CHECK(!f.call("call-method",{0x1100,ih},2));CHECK(f.result(2)==0&&f.result(2,1)==8192);
        auto a=f.open(),b=f.open();CHECK(a!=b);CHECK(!f.call("seek",{a,0,32}));
        f.mem.bytes[0x2000]=0x7e;CHECK(!f.call("write",{a,0x2000,1}));CHECK(f.result(3)==1&&f.persistence==1&&f.generation()==2);
        CHECK(!f.call("seek",{b,0,32}));f.mem.maps[3].read=false;CHECK(!f.call("read",{b,0x3000,4}));CHECK(f.mem.bytes[0x3000]==0x7e&&f.mem.bytes[0x3004]==0xcc);
        CHECK(!f.call("read",{a,0x3000,1}));CHECK(f.mem.bytes[0x3000]==0); // a advanced independently
        CHECK(!f.call("seek",{a,1,0}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("seek",{a,0,8192}));CHECK(!f.call("read",{a,0x3000,2}));CHECK(f.result(3)==0);
        CHECK(!f.call("write",{a,0,0}));CHECK(f.result(3)==0&&f.persistence==1);
        CHECK(!f.call("write",{a,0x2000,1}));CHECK(f.result(3)==UINT32_MAX);
        CHECK(!f.call("close",{a},0));CHECK(!f.call("instance-to-package",{a}));CHECK(!f.result(1));CHECK(f.open()>b);
        f.mem.text(0x1100,"size");CHECK(!f.call("call-method",{0x1100,a},2));CHECK(f.result(2)==UINT32_MAX);
        CHECK(!f.call("call-method",{0x1100,0x80000000},2));CHECK(f.result(2)==UINT32_MAX);
        auto wrong=f.open("/chosen");f.mem.text(0x1100,"size");CHECK(!f.call("call-method",{0x1100,wrong},2));CHECK(f.result(2)==UINT32_MAX);
        CHECK(of_ci_nvram_can_seal(f.ctx));}
    // Every hostile refusal occurs with a distinct owner; no test repairs a faulted context.
    for(unsigned fault=0;fault<12;++fault){Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2000]=0x81;
        uint32_t data=0x2000,len=1;unsigned nr=1;
        if(fault==0)f.mem.fail_plan=true;
        if(fault==1)f.mem.fail_validate=true;
        if(fault==2)f.mem.maps[0].write=false;
        if(fault==3)data=0x400; // input aliases result cohort when length includes returns
        if(fault==3)len=32;
        if(fault==4){data=0x2fff;len=2;f.mem.maps[3].read=false;}
        if(fault==5){data=0xfffffff0;len=32;}
        if(fault==6){data=TRAMP_OFCI_SENTINEL;}
        if(fault==7){nr=2;}
        if(fault==8){len=NS_OFCI_MAX_BUFFER_BYTES+1;}
        if(fault==9){f.mem.maps[2].frame=0;data=0x2418;} // physical alias to return at 0x418
        if(fault==10)f.mem.on_plan=[&]{++f.mem.epoch;};
        if(fault==11)f.mem.on_plan=[&]{f.mem.maps[2].frame=5;};
        CHECK(f.call("write",{ih,data,len},nr)<0);CHECK(f.persistence==0&&f.generation()==1);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    for(unsigned fault=0;fault<5;++fault){Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2000]=0x92;
        if(fault==0)f.mem.fail_commit=true;
        if(fault==1)f.mem.on_commit=[&]{f.mem.maps[0].write=false;};
        if(fault==2)f.mem.on_commit=[&]{++f.mem.epoch;};
        if(fault==3)f.mem.fatal=true;
        if(fault==4)f.mem.on_commit=[] {throw std::bad_alloc();};
        CHECK(f.call("write",{ih,0x2000,1})==(fault>=3?-2:-1));CHECK(f.persistence==1&&f.generation()==2);
        CHECK(word(&f.mem.bytes[0x418])==0xabcdef12);CHECK(!of_ci_nvram_can_seal(f.ctx));CHECK(f.owner.seal_firmware()==Error::indeterminate);}
    {Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.fail_commit=true;f.mem.bytes[0x2000]=0;
        CHECK(f.call("write",{ih,0x2000,1})<0);CHECK(f.persistence==0&&f.generation()==1);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2000]=0x55;
        f.mem.on_plan=[&]{f.mem.bytes[0x2000]=0xaa;};f.during=[&]{char e[80];int ret;CHECK(tramp_ofci_marshal_strict(f.ctx,0x400,&f.provider,&ret,e,sizeof e)<0);CHECK(!of_ci_nvram_can_seal(f.ctx));};
        CHECK(!f.call("write",{ih,0x2000,1}));Bytes b;CHECK(f.owner.firmware_snapshot(b)==Error::ok&&b[32]==0x55);CHECK(of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;auto ph=of_dt_finddevice(f.ctx,"/nvram");f.mem.text(0x1100,"guest-prop");f.mem.bytes[0x2000]=7;
        CHECK(!f.call("setprop",{ph,0x1100,0x2000,1}));CHECK(of_dt_getproplen(f.ctx,ph,"guest-prop")==1);
        f.mem.text(0x1100,"not-published");f.mem.fail_commit=true;CHECK(f.call("setprop",{ph,0x1100,0x2000,1})<0);CHECK(of_dt_getproplen(f.ctx,ph,"not-published")==-1);}
    {Fixture f;auto ph=of_dt_finddevice(f.ctx,"/nvram");f.mem.text(0x1100,"");f.mem.maps[4].write=false;
        // First property is name: exact 5-byte destination ends at page boundary.
        CHECK(!f.call("nextprop",{ph,0x1100,0x3ffb}));CHECK(f.result(3)==1);CHECK(!memcmp(&f.mem.bytes[0x3ffb],"name",5));}
    {Fixture f;auto ph=of_dt_finddevice(f.ctx,"/nvram");f.mem.text(0x1100,"name");CHECK(!f.call("getprop",{ph,0x1100,0x3000,32}));CHECK(f.result(4)==6);CHECK(!memcmp(&f.mem.bytes[0x3000],"nvram",6));CHECK(f.mem.bytes[0x3006]==0xcc);}
    {Fixture f;for(unsigned i=0;i<70;++i){auto ih=f.open();if(ih)CHECK(!f.call("close",{ih},0));}CHECK(f.open()==0);}
    {Fixture f;char err[80];int ret;CHECK(tramp_ofci_marshal_strict(f.ctx,0x400,NULL,&ret,err,sizeof err)<0);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;f.mem.text(0x1100,"map");CHECK(!f.call("call-method",{0x1100,1},2));CHECK(f.result(2)==UINT32_MAX&&f.result(2,1)==0xabcdef12);CHECK(!f.persistence);}
    {Fixture f;std::fill(f.mem.bytes.begin()+0x1100,f.mem.bytes.begin()+0x1500,'a');CHECK(f.call("open",{0x1100})<0);CHECK(!f.persistence);}
    {Fixture f;f.mem.text(0x1100,"/nvram");f.mem.maps[1].read=false;CHECK(f.call("open",{0x1100})<0);}
    {Fixture f;of_cell a[8]={(of_cell)(uintptr_t)"open",1,1,(of_cell)(uintptr_t)"/nvram"};CHECK(of_ci_callback(f.ctx,a)==OF_CI_FAIL);CHECK(of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));f.mem.bytes[0x2000]=0x66;f.fail_io=true;
        CHECK(f.call("write",{ih,0x2000,1})<0);CHECK(f.persistence==1&&f.generation()==1);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,32}));std::fill(f.mem.bytes.begin()+0x2000,f.mem.bytes.begin()+0x2010,0x70);
        CHECK(!f.call("write",{ih,0x2000,16}));CHECK(f.generation()==2);f.mem.bytes[0x2000]=0x7f;
        CHECK(!f.call("write",{ih,0x2000,16}));CHECK(f.generation()==3&&f.persistence==2);Bytes b;CHECK(f.owner.firmware_snapshot(b)==Error::ok);CHECK(b[32]==0x70&&b[48]==0x7f);}
    {Fixture f;auto ih=f.open();CHECK(of_ci_ihandle_is_node(f.ctx,ih,"nvram"));CHECK(!of_ci_ihandle_is_node(f.ctx,0x80000000,"nvram"));
        f.mem.fail_commit=true;CHECK(f.call("close",{ih},0)<0);CHECK(of_ci_ihandle_is_node(f.ctx,ih,"nvram"));}
    {Fixture f;CHECK(of_ci_nvram_begin_call(f.ctx));of_cell a[5]={(of_cell)(uintptr_t)"open",1,1,(of_cell)(uintptr_t)"/nvram",0};size_t n;
        CHECK(!of_ci_nvram_stage(f.ctx,a,&n));auto ih=(of_ihandle)a[4];CHECK(ih&&!of_ci_ihandle_is_node(f.ctx,ih,"nvram"));
        CHECK(!of_ci_nvram_execute(f.ctx));CHECK(!of_ci_nvram_deliver(f.ctx,false));of_ci_nvram_end_call(f.ctx,false);CHECK(!of_ci_ihandle_is_node(f.ctx,ih,"nvram"));}
    for(unsigned which=0;which<2;++which){Fixture f;auto ih=f.open();uint32_t dest=0x418;
        if(which){f.mem.maps[3].frame=0;dest=0x3418;}
        CHECK(f.call("read",{ih,dest,4})<0);CHECK(!f.mem.writes || !of_ci_nvram_can_seal(f.ctx));CHECK(!f.persistence);}
    for(unsigned which=0;which<4;++which){Fixture f;f.mem.text(0x1000,"open");f.mem.text(0x1100,"/nvram");uint32_t ga=which==0?0xff8:0x400;
        put(&f.mem.bytes[ga],0x1000);put(&f.mem.bytes[ga+4],1);put(&f.mem.bytes[ga+8],1);put(&f.mem.bytes[ga+12],0x1100);
        if(which==0)f.mem.maps[1].read=false;
        if(which==1)put(&f.mem.bytes[ga+4],UINT32_MAX);
        if(which==2)std::fill(f.mem.bytes.begin()+0x1000,f.mem.bytes.begin()+0x1080,'x');
        if(which==3){put(&f.mem.bytes[ga],TRAMP_OFCI_SENTINEL);}
        char err[80];int ret;CHECK(tramp_ofci_marshal_strict(f.ctx,ga,&f.provider,&ret,err,sizeof err)<0);CHECK(!f.persistence&&!f.mem.writes);}
    {Fixture f;auto ih=f.open();CHECK(!f.call("seek",{ih,0,8191}));f.mem.maps[4].write=false;
        CHECK(!f.call("read",{ih,0x3fff,16}));CHECK(f.result(3)==1);
        CHECK(!f.call("read",{ih,TRAMP_OFCI_SENTINEL,16}));CHECK(f.result(3)==0);}
    printf("Strict OF NVRAM: %u checks PASS (mock CPU authority, real backing transactions; no guest claim)\n",checks);
}
