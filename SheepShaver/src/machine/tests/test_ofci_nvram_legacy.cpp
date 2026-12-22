#include "trampoline_ofci_shim.h"
#include "nvram_ofci_bridge.h"
#include "nvram_firmware_format.h"
#include <vector>
#include <string>
#include <algorithm>
#include <thread>
#include <dirent.h>
#include <unistd.h>
#include <cerrno>
using namespace ns_nvram;
static unsigned checks;
#define CHECK(x) do {++checks;if(!(x)){fprintf(stderr,"legacy line %d: %s\n",__LINE__,#x);abort();}}while(0)
static uint32_t word(const uint8_t*p){return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
static void put(uint8_t*p,uint32_t n){for(int i=3;i>=0;--i){p[i]=uint8_t(n);n>>=8;}}
static uint8_t checksum(const uint8_t*p){unsigned s=0;for(unsigned i=0;i<16;++i)if(i!=1){s+=p[i];s=(s&255)+(s>>8);}return uint8_t(s);}
static void valid(const Bytes &b){CHECK(b.size()==8192&&b[0]==0x5a&&b[1]==checksum(b.data()));uint32_t a=1,z=0;for(unsigned i=20;i<8192;++i){a=(a+b[i])%65521;z=(z+a)%65521;}CHECK(word(&b[16])==(z<<16|a));}
struct Fixture {
    std::string dir; DurableFlash owner; OfNvramBridge bridge;
    of_ci_context *ctx=NULL; Bytes ram=Bytes(32768,0xa7); TrampOfciFlatRam flat;
    static constexpr uint32_t base=0x100000,ga=base+0x100,svc=base+0x300,method=base+0x500,data=base+0x1000;
    unsigned persistence=0; bool fail_io=false;of_ihandle ih=0;
    Fixture(bool initialize=true):bridge(owner),flat{ram.data(),base,(uint32_t)ram.size()} {
        char path[]="/tmp/ns-nvram-legacy-XXXXXX";CHECK(mkdtemp(path));dir=path;
        CHECK(owner.open_firmware_owned(dir,"vm",Bytes(MicronFlash::capacity,0xff),fault,this)==Error::missing);
        if(initialize){Bytes initial;CHECK(ns_nvram_firmware::format_new_device(ns_nvram_firmware::CreationContext::new_device,1,Bytes(16384,0xff),initial)==ns_nvram_firmware::FormatResult::ok);CHECK(owner.initialize(initial)==Error::ok);}
        auto backend=bridge.callbacks(this,execute);ctx=of_ci_create_core99_nvram_legacy(&backend);CHECK(ctx);
        CHECK(!of_ci_requires_strict_memory(ctx)&&!of_ci_has_nvram_attachment(ctx));
        ih=open("/pci/mac-io/nvram");CHECK(of_ci_legacy_nvram_instance(ctx,ih));
    }
    ~Fixture(){of_ci_destroy(ctx);owner.close();DIR*d=opendir(dir.c_str());if(d){while(auto e=readdir(d))if(e->d_name[0]!='.')unlink((dir+"/"+e->d_name).c_str());closedir(d);}rmdir(dir.c_str());}
    static int fault(const char*s,void*p){auto&f=*static_cast<Fixture*>(p);if(f.fail_io&&!strcmp(s,"write")){f.fail_io=false;return EIO;}return 0;}
    static void execute(void*p,void(*job)(void*),void*a){++static_cast<Fixture*>(p)->persistence;std::thread t(job,a);t.join();}
    uint8_t *at(uint32_t ea){return ram.data()+ea-base;}
    void text(uint32_t ea,const char*s){memcpy(at(ea),s,strlen(s)+1);}
    of_ihandle open(const char*path){of_cell a[]={(of_cell)(uintptr_t)"open",1,1,(of_cell)(uintptr_t)path,0};CHECK(of_ci_callback(ctx,a)==OF_CI_OK);CHECK(a[4]);return (of_ihandle)a[4];}
    int call(const char*s,std::vector<uint32_t> args,unsigned nr=1){text(svc,s);put(at(ga),svc);put(at(ga+4),args.size());put(at(ga+8),nr);for(unsigned i=0;i<args.size();++i)put(at(ga+12+i*4),args[i]);for(unsigned i=0;i<nr;++i)put(at(ga+12+args.size()*4+i*4),0xa7a7a7a7);return invoke();}
    int invoke(){int result=42;char err[160]={};int rc=tramp_ofci_marshal_legacy_nvram(ctx,ga,&flat,&result,err,sizeof err);if(!rc)CHECK(result==OF_CI_OK);return rc;}
    uint32_t result(unsigned ni,unsigned i=0){return word(at(ga+12+ni*4+i*4));}
    void seek(uint32_t n,of_ihandle h=0){CHECK(!call("seek",{h?h:ih,0,n}));CHECK(result(3)==0);}
    Bytes snapshot(){Bytes b;CHECK(owner.firmware_snapshot(b)==Error::ok);return b;}
    Bytes read(uint32_t p,uint32_t n){seek(p);memset(at(data),0xa7,n+4);CHECK(!call("read",{ih,data,n}));CHECK(result(3)==n);CHECK(word(at(data+n))==0xa7a7a7a7);return Bytes(at(data),at(data+n));}
    void write(uint32_t p,const Bytes&b){seek(p);std::copy(b.begin(),b.end(),at(data));CHECK(!call("write",{ih,data,(uint32_t)b.size()}));CHECK(result(3)==b.size());}
};
constexpr uint32_t Fixture::base;constexpr uint32_t Fixture::ga;constexpr uint32_t Fixture::svc;constexpr uint32_t Fixture::method;constexpr uint32_t Fixture::data;
static void basic(){
    Fixture f;auto original=f.snapshot();valid(original);
    f.text(f.method,"size");CHECK(!f.call("call-method",{f.method,f.ih},2));CHECK(f.result(2)==0&&f.result(2,1)==8192);
    CHECK(f.read(0,8192)==original); // complete bank, including metadata; no header stripping
    f.seek(8190);memset(f.at(f.data),0xa7,12);CHECK(!f.call("read",{f.ih,f.data,8}));CHECK(f.result(3)==2);CHECK(word(f.at(f.data+2))==0xa7a7a7a7);
    CHECK(!f.call("read",{f.ih,f.data,8}));CHECK(f.result(3)==0);CHECK(word(f.at(f.data+2))==0xa7a7a7a7);
    CHECK(!f.call("read",{f.ih,0,0}));CHECK(f.result(3)==0);
    CHECK(!f.call("write",{f.ih,0,0}));CHECK(f.result(3)==0);CHECK(f.persistence==0);
    CHECK(!f.call("seek",{f.ih,1,0}));CHECK(f.result(3)==0xffffffff);CHECK(!f.call("seek",{f.ih,0,8193}));CHECK(f.result(3)==0xffffffff);
    CHECK(!f.call("write",{f.ih,f.data,1}));CHECK(f.result(3)==0xffffffff); // beyond EOF, no partial write
    auto other=f.open("/pci/mac-io/nvram");f.seek(0,other);CHECK(!f.call("read",{other,f.data,1}));CHECK(*f.at(f.data)==0x5a);CHECK(!f.call("read",{f.ih,f.data,1}));CHECK(f.result(3)==0);
    Bytes patch={0x12,0x34,0x00,0x00,0xab};f.write(0x180,patch);CHECK(f.persistence==1);auto now=f.snapshot();valid(now);
    for(unsigned i=32;i<8192;++i)CHECK(now[i]==(i>=0x180&&i<0x185?patch[i-0x180]:original[i]));
    CHECK(f.read(0x180,patch.size())==patch);f.owner.close();CHECK(f.owner.open_firmware_owned(f.dir,"vm",Bytes(MicronFlash::capacity,0xff))==Error::ok);CHECK(f.snapshot()==now); // actual close/reopen
    CHECK(f.read(0x180,patch.size())==patch);CHECK(!f.call("seek",{f.ih,0,0}));
    auto disk=f.open("/mmu");CHECK(f.call("seek",{disk,0,17})==1);CHECK(f.result(3)==0xa7a7a7a7);CHECK(f.persistence==1);
    of_cell unchanged[]={(of_cell)(uintptr_t)"seek",3,1,disk,0,17,0xa7};
    CHECK(of_ci_callback(f.ctx,unchanged)==OF_CI_OK);CHECK(unchanged[6]==0);
    auto plain=of_ci_create_core99();CHECK(plain);uint8_t a[128]={},b[128]={};
    auto pn=of_dt_finddevice(plain,"/pci/mac-io/nvram"),ln=of_dt_finddevice(f.ctx,"/pci/mac-io/nvram");
    of_cell pa[]={(of_cell)(uintptr_t)"getprop",4,1,pn,(of_cell)(uintptr_t)"compatible",(of_cell)(uintptr_t)a,sizeof a,0};
    of_cell pb[]={(of_cell)(uintptr_t)"getprop",4,1,ln,(of_cell)(uintptr_t)"compatible",(of_cell)(uintptr_t)b,sizeof b,0};
    CHECK(of_ci_callback(plain,pa)==OF_CI_OK&&of_ci_callback(f.ctx,pb)==OF_CI_OK);
    CHECK(pa[7]==pb[7]);CHECK((intptr_t)pa[7]==-1||(pa[7]<=sizeof a&&!memcmp(a,b,pa[7])));
    CHECK(of_dt_finddevice(f.ctx,"/nvram")==OF_INVALID_PHANDLE);of_ci_destroy(plain);
    of_cell legacy[]={(of_cell)(uintptr_t)"peer",1,1,0,0};CHECK(of_ci_callback(f.ctx,legacy)==OF_CI_OK&&legacy[4]);
    of_cell bypass[]={(of_cell)(uintptr_t)"read",3,1,f.ih,(of_cell)(uintptr_t)f.at(f.data),4,0xa7};CHECK(of_ci_callback(f.ctx,bypass)==OF_CI_FAIL&&bypass[6]==0xa7);
}
// Bounded valid-header Trampoline scan, through actual S1 calls; no ROM runs.
static uint32_t scan(Fixture&f,bool&created){
    uint32_t free=0xffffffff,units=0;
    for(uint32_t p=0;p<8192;){auto h=f.read(p,16);CHECK(h[1]==checksum(h.data()));uint32_t n=(uint32_t(h[2])<<8)|h[3];CHECK(n&&n*16<=8192-p);
        if(h[0]==0xa0&&!memcmp(h.data()+4,"APL,MacOS75",11)){created=false;return p+16;}
        if(h[0]==0x7f&&n>=0x51){free=p;units=n;}
        p+=n*16;
    }
    CHECK(free!=0xffffffff);Bytes h(16,0);h[0]=0xa0;h[3]=0x51;memcpy(h.data()+4,"APL,MacOS75",11);h[1]=checksum(h.data());f.write(free,h);
    if(units>0x51){Bytes tail(16,0);tail[0]=0x7f;uint32_t left=units-0x51;tail[2]=left>>8;tail[3]=left;memcpy(tail.data()+4,"free",4);tail[1]=checksum(tail.data());f.write(free+0x510,tail);}
    created=true;return free+16;
}
static void partition(){Fixture f;auto before=f.snapshot();bool created=false;CHECK(scan(f,created)==0xc40&&created);CHECK(f.persistence==2);auto after=f.snapshot();valid(after);for(unsigned i=32;i<8192;++i)if(!(i>=0xc30&&i<0xc40)&&!(i>=0x1140&&i<0x1150))CHECK(before[i]==after[i]);CHECK(scan(f,created)==0xc40&&!created);CHECK(f.persistence==2);}
static void bounds(){
    Fixture f;const auto initial=f.snapshot();
    auto fallback=[&](){auto saved=f.ram;CHECK(f.invoke()==1);CHECK(f.ram==saved);CHECK(f.persistence==0);CHECK(f.snapshot()==initial);};
    auto reject=[&](){auto saved=f.ram;CHECK(f.invoke()==-1);CHECK(f.ram==saved);CHECK(f.persistence==0);CHECK(f.snapshot()==initial);};
    f.call("read",{f.ih,f.base+(uint32_t)f.ram.size()-2,4});reject();
    f.call("write",{f.ih,f.data,0xffffffff});reject();
    f.call("read",{f.ih,f.ga+24,4});reject(); // payload aliases result
    f.call("read",{f.ih,f.svc,4});reject();
    f.call("write",{f.ih,f.ga+24,4});reject();
    f.call("read",{f.ih,f.data,4},2);reject();
    f.text(f.method,"unknown");f.call("call-method",{f.method,f.ih},2);reject();
    f.call("seek",{f.ih,0,0});put(f.at(f.ga),f.base+f.ram.size()-1);*f.at(f.base+f.ram.size()-1)='x';fallback();
    put(f.at(f.ga),f.svc);put(f.at(f.ga+4),0xffffffff);fallback();
    put(f.at(f.ga+4),3);put(f.at(f.ga+8),1);auto saved=f.ram;char err[80];int ret=42;CHECK(tramp_ofci_marshal_legacy_nvram(f.ctx,f.base+f.ram.size()-8,&f.flat,&ret,err,sizeof err)==1);CHECK(f.ram==saved);
    auto invalid=f.flat;invalid.guest_base=0xfffff000;CHECK(tramp_ofci_marshal_legacy_nvram(f.ctx,f.ga,&invalid,&ret,err,sizeof err)==1);CHECK(ret==42);
    f.text(f.svc,"read");const uint32_t edge=f.base+(uint32_t)f.ram.size()-24;
    uint32_t cells[]={f.svc,3,1,f.ih,f.data,4};for(unsigned i=0;i<6;++i)put(f.at(edge+4*i),cells[i]);saved=f.ram;
    CHECK(tramp_ofci_marshal_legacy_nvram(f.ctx,edge,&f.flat,&ret,err,sizeof err)==1);CHECK(f.ram==saved); // inputs fit, return cell does not
    *f.at(f.base+(uint32_t)f.ram.size()-1)='x';f.call("call-method",{f.base+(uint32_t)f.ram.size()-1,f.ih},2);reject();
    f.call("test",{f.method});CHECK(f.invoke()==1);CHECK(f.persistence==0);
}
static void failures(){
    {Fixture f;f.seek(0);*f.at(f.data)=0;CHECK(f.call("write",{f.ih,f.data,1})==-1);CHECK(f.result(3)==0xa7a7a7a7);CHECK(f.persistence==0);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f(false);f.text(f.method,"size");CHECK(f.call("call-method",{f.method,f.ih},2)==-1);CHECK(f.result(2)==0xa7a7a7a7);CHECK(!of_ci_nvram_can_seal(f.ctx));}
    {Fixture f;f.seek(0x100);*f.at(f.data)=0x44;f.fail_io=true;CHECK(f.call("write",{f.ih,f.data,1})==-2);CHECK(f.result(3)==0xa7a7a7a7);CHECK(!of_ci_nvram_can_seal(f.ctx));f.owner.close();CHECK(f.owner.open_firmware_owned(f.dir,"vm",Bytes(MicronFlash::capacity,0xff))==Error::ok);CHECK(f.snapshot()[0x100]==0);}
    {Fixture f(false);CHECK(f.owner.initialize(Bytes(16384,0xff))==Error::invalid);f.text(f.method,"size");CHECK(f.call("call-method",{f.method,f.ih},2)==-1);CHECK(f.result(2)==0xa7a7a7a7);}
    {Fixture f;f.seek(0x180);auto unchanged=f.ram;uint8_t patch=0x42;of_cell a[]={(of_cell)(uintptr_t)"write",3,1,f.ih,(of_cell)(uintptr_t)&patch,1,0};size_t n=0;CHECK(of_ci_nvram_begin_call(f.ctx));CHECK(!of_ci_nvram_stage(f.ctx,a,&n));CHECK(!of_ci_nvram_execute(f.ctx));CHECK(!of_ci_nvram_deliver(f.ctx,false));of_ci_nvram_end_call(f.ctx,false);CHECK(!of_ci_nvram_can_seal(f.ctx));CHECK(f.owner.seal_firmware()!=Error::ok);CHECK(f.ram==unchanged); // no guest output from failed delivery
        f.owner.close();CHECK(f.owner.open_firmware_owned(f.dir,"vm",Bytes(MicronFlash::capacity,0xff))==Error::ok);CHECK(f.snapshot()[0x180]==0x42); // durable but unreported, never retry success
    }
    {Fixture f;CHECK(f.owner.seal_firmware()==Error::ok);f.text(f.method,"size");CHECK(f.call("call-method",{f.method,f.ih},2)==-1);CHECK(f.result(2)==0xa7a7a7a7);}
}
static uint8_t *legacy_xlate(uint32_t ea,void *p){auto&f=*static_cast<Fixture*>(p);return ea>=f.base&&uint64_t(ea)-f.base<f.ram.size()?f.at(ea):nullptr;}
static void fallback_dispatch(){
    Fixture f;CHECK(f.call("peer",{0})==1);
    auto narrow=f.flat;narrow.size=f.ga-f.base+16;int ret=42;char err[160]={};
    CHECK(tramp_ofci_marshal_legacy_nvram(f.ctx,f.ga,&narrow,&ret,err,sizeof err)==1);
    CHECK(!tramp_ofci_marshal(of_ci_callback,f.ctx,f.ga,legacy_xlate,&f,&ret,err,sizeof err));
    CHECK(ret==OF_CI_OK&&f.result(1)!=0); // Actual legacy callback reached after frame fallback.
    f.text(f.svc,"read");uint32_t a[]={f.svc,3,1,f.ih,f.data,1,0xa7a7a7a7};
    for(unsigned i=0;i<7;++i)put(f.at(f.ga+4*i),a[i]);narrow.size=f.ga-f.base+24;
    CHECK(tramp_ofci_marshal_legacy_nvram(f.ctx,f.ga,&narrow,&ret,err,sizeof err)==1);
    auto bytes=Bytes(f.at(f.data),f.at(f.data)+4);
    CHECK(!tramp_ofci_marshal(of_ci_callback,f.ctx,f.ga,legacy_xlate,&f,&ret,err,sizeof err));
    CHECK(ret==OF_CI_FAIL&&f.persistence==0&&Bytes(f.at(f.data),f.at(f.data)+4)==bytes);
}
static void binding_failure(){
    Fixture f;f.seek(0x180);*f.at(f.data)=0x42;f.fail_io=true;
    // Build, but do not execute through the unbound fixture helper.
    f.text(f.svc,"write");uint32_t frame[]={f.svc,3,1,f.ih,f.data,1,0xa7a7a7a7};
    for(unsigned i=0;i<7;++i)put(f.at(f.ga+4*i),frame[i]);
    TrampOfciLegacyNvramBinding binding={f.ctx,f.flat,false};int ret=42;char err[160]={};
    CHECK(!tramp_ofci_legacy_nvram_failed());
    CHECK(tramp_ofci_marshal_legacy_nvram_bound(&binding,f.ga,&ret,err,sizeof err)==-1);
    CHECK(binding.refused&&tramp_ofci_legacy_nvram_failed());CHECK(ret==42&&f.result(3)==0xa7a7a7a7);
    const auto calls=f.persistence;
    f.text(f.svc,"read");auto ram=f.ram;
    CHECK(tramp_ofci_marshal_legacy_nvram_bound(&binding,f.ga,&ret,err,sizeof err)==-1);
    CHECK(f.ram==ram&&f.persistence==calls); // Known nvram read refused before effects.
    CHECK(f.call("peer",{0})==1);
    CHECK(tramp_ofci_marshal_legacy_nvram_bound(&binding,f.ga,&ret,err,sizeof err)==1);
    CHECK(!tramp_ofci_marshal(of_ci_callback,f.ctx,f.ga,legacy_xlate,&f,&ret,err,sizeof err));
    CHECK(ret==OF_CI_OK&&f.result(1)!=0&&f.persistence==calls);
    f.text(f.method,"/mmu");CHECK(f.call("finddevice",{f.method})==1);
    CHECK(tramp_ofci_marshal_legacy_nvram_bound(&binding,f.ga,&ret,err,sizeof err)==1);
    CHECK(!tramp_ofci_marshal(of_ci_callback,f.ctx,f.ga,legacy_xlate,&f,&ret,err,sizeof err));
    CHECK(ret==OF_CI_OK&&f.result(1)!=OF_INVALID_PHANDLE&&f.persistence==calls);
    Fixture clean;TrampOfciLegacyNvramBinding rebind={clean.ctx,clean.flat,false};
    clean.text(clean.svc,"read");uint32_t next[]={clean.svc,3,1,clean.ih,clean.data,1,0xa7a7a7a7};
    for(unsigned i=0;i<7;++i)put(clean.at(clean.ga+4*i),next[i]);auto untouched=clean.ram;
    CHECK(tramp_ofci_marshal_legacy_nvram_bound(&rebind,clean.ga,&ret,err,sizeof err)==-1);
    CHECK(clean.persistence==0&&clean.ram==untouched&&tramp_ofci_legacy_nvram_failed());

}
// A 64-bit host cell whose low word is the nvram ihandle is not that instance.
// Both legacy-NVRAM admission points narrow the cell to of_ihandle; a plain
// cast made 0x1_xxxxxxxx alias the real handle there (#2929). No guest shim
// can produce such a cell, since guest cells are 32-bit and zero-extended.
static void wide_ihandle(){
    Fixture f;const of_cell wide=(of_cell(1)<<32)|f.ih;
    const of_cell buf=(of_cell)(uintptr_t)f.at(f.data);
    // Positive control: the real handle is refused here; only the marshaller may stage it.
    of_cell real[]={(of_cell)(uintptr_t)"read",3,1,f.ih,buf,4,0xa7};
    CHECK(of_ci_callback(f.ctx,real)==OF_CI_FAIL&&real[6]==0xa7);
    // The alias names no instance, so it gets the legacy dispatcher's not-found answer.
    of_cell alias[]={(of_cell)(uintptr_t)"read",3,1,wide,buf,4,0xa7};
    CHECK(of_ci_callback(f.ctx,alias)==OF_CI_OK&&alias[6]==0);
    // Stage admission refuses the alias before any effect.
    CHECK(of_ci_nvram_begin_call(f.ctx));
    of_cell st[]={(of_cell)(uintptr_t)"read",3,1,wide,buf,4,0xa7};size_t n=0;
    CHECK(of_ci_nvram_stage(f.ctx,st,&n)==-1&&st[6]==0xa7&&n==0&&f.persistence==0);
    of_ci_nvram_end_call(f.ctx,true);
}
int main(){basic();partition();bounds();failures();fallback_dispatch();binding_failure();wide_ihandle();printf("legacy nvram: %u checks PASS; actual DurableFlash/Store, synthetic flat RAM; no guest\n",checks);}
