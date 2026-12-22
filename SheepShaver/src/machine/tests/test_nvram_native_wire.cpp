// Real owner, OF marshallers, chip/checkpoint and MMIO; synthetic RAM/lease.
// Only the emulator's callback-binding and quit request are replaced here.
#define main owner_fixture_main
#include "test_nvram_launch_owner.cpp"
#undef main
#include "nvram_native_wire.h"
#include "nvram_bank_checkpoint.h"
#include "core99_rom_client_test.h"
#include <sys/mman.h>
#include <sys/file.h>
#include <fcntl.h>
#include <cerrno>
#include <thread>
#include <signal.h>
#include "vm_alloc.h"
#include "fresh_placement_history.hpp"
#include "core99_native_aperture.h"
static tramp_ofci_callback_fn fallback=nullptr;
static TrampOfciLegacyNvramBinding binding{};
static int fatal=0,stops=0;
extern "C" void NSSetFatalExitCode(int n) {fatal=n;}
void RequestHostForceQuit() {++stops;}
void ns_ofci_shim_bind(of_ci_context *,tramp_ofci_callback_fn cb) {fallback=cb;binding={};}
bool ns_ofci_shim_bind_legacy_nvram(of_ci_context *ctx,const TrampOfciFlatRam *ram,tramp_ofci_callback_fn cb) {
    CHECK(ctx&&ram&&cb);fallback=cb;binding={ctx,*ram,false};return true;
}
static uint8_t *xlate(uint32_t ea,void *p) {
    auto &r=*static_cast<TrampOfciFlatRam *>(p);
    return ea>=r.guest_base && ea-r.guest_base<r.size?r.host+ea-r.guest_base:nullptr;
}
static void word(uint8_t *p,uint32_t v) {for(int i=3;i>=0;--i){p[i]=v;v>>=8;}}
static uint32_t word(const uint8_t *p) {return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
struct Calls {
    Bytes bytes=Bytes(32768,0xa7);
    TrampOfciFlatRam ram{bytes.data(),0x100000,(uint32_t)bytes.size()};
    of_ci_context *ctx;
    uint32_t invoke(const char *svc,std::vector<uint32_t> args,unsigned nr=1) {
        memcpy(bytes.data()+0x300,svc,strlen(svc)+1);
        word(bytes.data()+0x100,0x100300);word(bytes.data()+0x104,args.size());word(bytes.data()+0x108,nr);
        for(unsigned i=0;i<args.size();++i) word(bytes.data()+0x10c+i*4,args[i]);
        int result=42;char err[160]={};
        int rc=tramp_ofci_marshal_legacy_nvram_bound(&binding,0x100100,&result,err,sizeof err);
        if(rc==1) rc=tramp_ofci_marshal(fallback,ctx,0x100100,xlate,&ram,&result,err,sizeof err);
        CHECK(rc==0&&result==OF_CI_OK);
        return nr?word(bytes.data()+0x10c+4*args.size()):0;
    }
    void text(const char *s) {memcpy(bytes.data()+0x500,s,strlen(s)+1);}
};
static bool options(Fixture &f) {
    auto o=f.options();std::vector<std::string> a={"wire","--config","fixture",
        "--nvram-id",o.id,"--nvram-context-sha256",o.context_sha256,"--nvram-store-dir",o.directory,
        "--nvram-transition-fd",std::to_string(o.transition_fd),"--nvram-create-transaction",o.create_transaction};
    std::vector<char *> argv;for(auto &s:a) argv.push_back(&s[0]);argv.push_back(nullptr);int argc=a.size();
    if(!native_wire_parse(argc,argv.data())) return false;CHECK(argc==3&&std::string(argv[1])=="--config"&&std::string(argv[2])=="fixture"&&argv[3]==nullptr);return true;
}
static uint64_t idle_read(void *,uint32_t,unsigned) {return 0;}
static void idle_write(void *,uint32_t,unsigned,uint64_t) {}
static void run(unsigned mode) {
    for(const char *key:{"NS_NVRAM_NATIVE_WIRE","NS_NVRAM_NATIVE_WIRE_DIAG",
        "NS_NVRAM_NATIVE_WIRE_GENESIS","NS_PROBE_68K",
        "NS_PROBE_68K_ALLBANDS","NS_M18_OFCI_TRACE"}) CHECK(!unsetenv(key));
    sigset_t term;sigemptyset(&term);sigaddset(&term,SIGTERM);
    if(mode==7||mode==19)CHECK(pthread_sigmask(SIG_BLOCK,&term,nullptr)==0); // Before any worker starts.
    if(mode==5) CHECK(!setenv("NS_M18_OFCI_CHOSEN_IHANDLES","1",1));
    Fixture f;Calls calls;
    if(mode==0) {
        char name[]="wire";char *argv[]={name,nullptr};int argc=1;
        CHECK(native_wire_parse(argc,argv)&&!native_wire_enabled()&&!native_wire_handle_sigterm());
        auto ctx=native_wire_create(false,calls.ram);CHECK(ctx&&!of_ci_has_legacy_nvram(ctx));
        const auto old=of_dt_finddevice(ctx,"/pci/mac-io/nvram");
        CHECK(old&&of_dt_getproplen(ctx,old,"compatible")==-1&&of_dt_finddevice(ctx,"/nvram")==0);
        CHECK(of_dt_finddevice(ctx,"/pci/mac-io/via-cuda/rtc")==0);
        CHECK(native_wire_bind(ctx)&&fallback==of_ci_callback);native_wire_close();of_ci_destroy(ctx);
        CHECK(access((f.dir+"/state.v1").c_str(),F_OK)!=0);return;
    }
    if(mode==10) {
        CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_GENESIS","erased",1));
        char name[]="wire";char *argv[]={name,nullptr};int argc=1;
        CHECK(!native_wire_parse(argc,argv)&&fatal==70);return;
    }
    if(mode==17) {
        CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_DIAG","1",1));
        CHECK(!options(f)&&fatal==70);return;
    }
    CHECK(!setenv("NS_NVRAM_NATIVE_WIRE","1",1));
    if(mode==5 || (mode>=11 && mode<=15)) CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_DIAG","1",1));
    if(mode==16) {
        CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_DIAG","yes",1));
        CHECK(!options(f)&&fatal==70);return;
    }
    if(mode==18) {
        CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_DIAG","0",1));
        CHECK(!setenv("NS_PROBE_68K","",1));
        CHECK(!setenv("NS_PROBE_68K_ALLBANDS","0",1));
        CHECK(!setenv("NS_M18_OFCI_TRACE","0",1));
        CHECK(options(f));
        CHECK(!strcmp(getenv("NS_PROBE_68K"),""));
        CHECK(!strcmp(getenv("NS_PROBE_68K_ALLBANDS"),"0"));
        CHECK(!strcmp(getenv("NS_M18_OFCI_TRACE"),"0"));return;
    }
    if(mode==8)CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_GENESIS","erased",1));
    if(mode==9) {
        CHECK(!setenv("NS_NVRAM_NATIVE_WIRE_GENESIS","zero",1));
        CHECK(!options(f)&&fatal==70);return;
    }

    if(mode>=11 && mode<=14) {
        const char *custom="0x00a2f116:8@a7,a6,a5,a0,a1,d0,[a7:0x40]";
        if(mode==11 || mode==12) CHECK(!setenv("NS_PROBE_68K",mode==11?custom:"",1));
        if(mode==13) CHECK(!setenv("NS_PROBE_68K_ALLBANDS","0",1));
        if(mode==14) CHECK(!setenv("NS_M18_OFCI_TRACE","0",1));
        if(mode>=13) {CHECK(!options(f)&&fatal==70);return;}
        CHECK(options(f));
        CHECK(!strcmp(getenv("NS_PROBE_68K"),mode==11?custom:""));
        CHECK(!strcmp(getenv("NS_PROBE_68K_ALLBANDS"),"1"));
        CHECK(!strcmp(getenv("NS_M18_OFCI_TRACE"),"1"));return;
    }
    CHECK(options(f));
    if(mode==5 || mode==15) {
        CHECK(!strcmp(getenv("NS_PROBE_68K"),"0x50007792:8@a0,a4"));
        CHECK(!strcmp(getenv("NS_PROBE_68K_ALLBANDS"),"1"));
        CHECK(!strcmp(getenv("NS_M18_OFCI_TRACE"),"1"));
    } else {
        CHECK(!getenv("NS_PROBE_68K")&&!getenv("NS_PROBE_68K_ALLBANDS")&&!getenv("NS_M18_OFCI_TRACE"));
    }
    void *mem=nullptr;
    if(mode==6) {
        // Real WAVE1 creator/order from main_unix.cpp: fixed NATMEM host,
        // replacement-history notification, platform acquire, configure_backing.
        // The rest of RAM/CPU/ROM execution remains synthetic and unmeasured.
        CHECK(vm_init()==0);mem=reinterpret_cast<void *>(UINT64_C(0x4000ff000000));
        newsheep::placement::history().before_replacement(mem,0x1000000);
        CHECK(vm_acquire_fixed(mem,0x1000000)==0);
        CHECK(newsheep::core99::native_aperture().configure_backing(
            uintptr_t(mem),0xff000000,0x1000000,getpagesize()));
        // Retained S3-three ownership ranges (handlers are inert substitutes).
        // Preserve containment and the three sparse slots, not guest state.
        const uint32_t ranges[][2]={
            {0xf3000000,0x80000},{0xf3012000,0x1000},{0xf3016000,0x2000},
            {0xf3040000,0x40000},{0x88000000,0x4000},{0xf0000400,0x100},
            {0xf3020000,0x200},{0xf3008800,0x100},{0xf3030000,0x1000},
            {0x8a000000,0x200000},{0xf2000000,0x800000},{0xf2800000,0x1000},
            {0xf2c00000,0x1000},{0xf2e00000,0x1000},{0xf0800000,0x1000},
            {0xf0c00000,0x1000}};
        static const MMIODevice inert={"retained-range-fixture",nullptr,idle_read,idle_write,nullptr};
        for(unsigned i=0;i<16;++i) CHECK(MMIOBusRegister(ranges[i][0],ranges[i][1],
            i==4||i==5||i==9?MMIO_TRAPPED_SPARSE:MMIO_TRAPPED,&inert));
        CHECK(bank_checkpoint_reserve_mmio());
        MMIOBusActivate();
    } else {
        mem=mmap(nullptr,0x1000000,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);CHECK(mem!=MAP_FAILED);
    }
    native_wire_backing(mem,0x1000000,getpagesize());
    if(mode==1) {
        CHECK(!native_wire_create(false,calls.ram));CHECK(fatal==70&&native_wire_failed());
        CHECK(access((f.dir+"/state.v1").c_str(),F_OK)!=0);munmap(mem,0x1000000);return;
    }
    calls.ctx=native_wire_create(true,calls.ram);CHECK(calls.ctx&&of_ci_has_legacy_nvram(calls.ctx));
    auto node=of_dt_finddevice(calls.ctx,"/nvram@fff04000");char compat[32]={};
    of_cell prop[]={of_cell(uintptr_t("getprop")),4,1,node,of_cell(uintptr_t("compatible")),of_cell(uintptr_t(compat)),32,0};
    CHECK(of_ci_callback(calls.ctx,prop)==OF_CI_OK&&prop[7]==12&&!memcmp(compat,"nvram,flash",12));
    CHECK(of_dt_getproplen(calls.ctx,node,"AAPL,address")==-1);
    CHECK(of_dt_getproplen(calls.ctx,node,"driver,AAPL,MacOS,PowerPC")==-1);
    CHECK(of_dt_finddevice(calls.ctx,"/pci/mac-io/nvram")==0);
    CHECK(of_dt_getproplen(calls.ctx,node,"#bytes")==4&&of_dt_getproplen(calls.ctx,node,"reg")==8);
    uint8_t cells[8]={};
    of_cell bytes[]={of_cell(uintptr_t("getprop")),4,1,node,of_cell(uintptr_t("#bytes")),of_cell(uintptr_t(cells)),8,0};
    CHECK(of_ci_callback(calls.ctx,bytes)==OF_CI_OK&&bytes[7]==4&&word(cells)==0x2000);
    bytes[4]=of_cell(uintptr_t("reg"));
    CHECK(of_ci_callback(calls.ctx,bytes)==OF_CI_OK&&bytes[7]==8&&word(cells)==0xfff04000&&word(cells+4)==0x4000);
    for(const char *key:{"name","device_type"}) {
        bytes[4]=of_cell(uintptr_t(key));CHECK(of_ci_callback(calls.ctx,bytes)==OF_CI_OK&&bytes[7]==6&&!memcmp(cells,"nvram",6));
    }
    of_cell parent[]={of_cell(uintptr_t("parent")),1,1,node,0};
    CHECK(of_ci_callback(calls.ctx,parent)==OF_CI_OK&&parent[4]==of_dt_finddevice(calls.ctx,"/"));
    std::string previous;unsigned props=0;char next[128]={};
    for(;;) {
        of_cell n[]={of_cell(uintptr_t("nextprop")),3,1,node,of_cell(uintptr_t(previous.c_str())),of_cell(uintptr_t(next)),0};
        CHECK(of_ci_callback(calls.ctx,n)==OF_CI_OK);if(!n[6])break;
        CHECK(++props<=5);previous=next;
    }
    CHECK(props==5); // Exactly the raw node's properties; no injected driver/AAPL metadata.
    const auto rtc=of_dt_finddevice(calls.ctx,"/pci/mac-io/via-cuda/rtc");
    CHECK(rtc);
    prop[3]=rtc;
    for(const char *key:{"name","device_type","compatible"}) {
        prop[4]=of_cell(uintptr_t(key));
        CHECK(of_ci_callback(calls.ctx,prop)==OF_CI_OK&&prop[7]==4&&!memcmp(compat,"rtc",4));
    }
    parent[3]=rtc;
    CHECK(of_ci_callback(calls.ctx,parent)==OF_CI_OK&&parent[4]==of_dt_finddevice(calls.ctx,"/pci/mac-io/via-cuda"));
    CHECK(of_dt_getproplen(calls.ctx,rtc,"reg")==-1);
    CHECK(of_dt_getproplen(calls.ctx,rtc,"driver,AAPL,MacOS,PowerPC")==-1);
    CHECK(of_dt_getproplen(calls.ctx,rtc,"ThePluginDispatchTable")==-1);
    CHECK(native_wire_bind(calls.ctx));
    std::string path="/nvram@fff04000";
    if(mode==5) {
        // Exact v02.28 sequence: /chosen handle -> instance-to-path -> open.
        // The generic trace is ON via native_wire_parse; scalar ih must not
        // become a host string. This path was absent from the open-only fixture.
        const auto chosen=of_dt_finddevice(calls.ctx,"/chosen");calls.text("nvram");
        CHECK(calls.invoke("getprop",{chosen,0x100500,0x101000,4})==4);
        const auto preopened=word(calls.bytes.data()+0x1000);
        CHECK(preopened==4&&of_ci_legacy_nvram_instance(calls.ctx,preopened));
        const auto length=calls.invoke("instance-to-path",{preopened,0x101100,128});
        CHECK(length>0&&length<128);path.assign(reinterpret_cast<char *>(calls.bytes.data()+0x1100),length);
        CHECK(path=="/nvram@fff04000");
    }
    calls.text(path.c_str());auto ih=calls.invoke("open",{0x100500});CHECK(ih);
    calls.text("size");CHECK(calls.invoke("call-method",{0x100500,ih},2)==0);
    CHECK(word(calls.bytes.data()+0x118)==8192);
    if(mode==8) {
        CHECK(calls.invoke("seek",{ih,0,0})==0);
        CHECK(calls.invoke("read",{ih,0x101000,8192})==8192);
        CHECK(std::all_of(calls.bytes.begin()+0x1000,calls.bytes.begin()+0x3000,
                          [](uint8_t b){return b==0xff;}));
        calls.invoke("close",{ih},0);calls.invoke("quiesce",{},0);
        CHECK(!native_wire_failed()&&bank_checkpoint_bound());
        CHECK(MMIOBusRead(0xff004000,4)==UINT32_MAX);
        CHECK(MMIOBusRead(0xff006000,4)==UINT32_MAX);
        CHECK(bank_checkpoint_drain_for_exit()&&bank_checkpoint_teardown());
        ns_ofci_shim_bind(nullptr,nullptr);native_wire_close();
        CHECK(!munmap(mem,0x1000000));
        LaunchOwner reopened;auto o=f.options(false);o.erased_genesis=true;
        CHECK(reopened.open(o)==Error::ok);Bytes logical;
        CHECK(reopened.borrow()->firmware_snapshot(logical)==Error::ok&&logical==Bytes(8192,0xff));
        reopened.close();return;
    }
    CHECK(calls.invoke("seek",{ih,0,0x100})==0);calls.bytes[0x1000]=0x42;
    CHECK(calls.invoke("write",{ih,0x101000,1})==1);
    CHECK(calls.invoke("seek",{ih,0,0x100})==0);calls.bytes[0x1000]=0;
    CHECK(calls.invoke("read",{ih,0x101000,1})==1&&calls.bytes[0x1000]==0x42);
    if(mode==21) {
        // Pre-quiesce same-PID Restart reset while still in firmware phase.
        calls.invoke("close",{ih},0);
        CHECK(!bank_checkpoint_bound()&&native_wire_context_active());
        CHECK(native_wire_reset_for_restart());
        CHECK(!native_wire_context_active()&&!bank_checkpoint_bound()&&!native_wire_failed());
        calls.ctx=native_wire_create(true,calls.ram);CHECK(calls.ctx&&of_ci_has_legacy_nvram(calls.ctx));
        CHECK(native_wire_bind(calls.ctx));
        calls.text(path.c_str());ih=calls.invoke("open",{0x100500});CHECK(ih);
        CHECK(calls.invoke("seek",{ih,0,0x100})==0);calls.bytes[0x1000]=0;
        CHECK(calls.invoke("read",{ih,0x101000,1})==1&&calls.bytes[0x1000]==0x42);
        calls.invoke("close",{ih},0);calls.invoke("quiesce",{},0);
        CHECK(!native_wire_failed()&&bank_checkpoint_bound());
        CHECK(bank_checkpoint_drain_for_exit()&&bank_checkpoint_teardown());
        ns_ofci_shim_bind(nullptr,nullptr);native_wire_close();
        CHECK(!munmap(mem,0x1000000));
        LaunchOwner reopened;CHECK(reopened.open(f.options(false))==Error::ok);Bytes logical;
        CHECK(reopened.borrow()->firmware_snapshot(logical)==Error::ok&&logical[0x100]==0x42);reopened.close();return;
    }
    calls.invoke("close",{ih},0);calls.invoke("quiesce",{},0);
    CHECK(!native_wire_failed()&&bank_checkpoint_bound());
    if(mode==4) {
        // #3360: multi-generation same-PID Restart with live MMIO NVRAM writes,
        // preserved .storage.lock, clean MMIOBus unbind/rebind, and byte-for-byte
        // persistence across reset into Gen 1 OF readback and final Store reopen.
        namespace ct=ns_core99_rom_test;
        ct::Bank bank{};
        for(unsigned i=0;i<8192;++i) bank[i]=uint8_t(MMIOBusRead(0xff006000u+i,1));
        CHECK(bank[0x100]==0x42);
        bank[0x180]=0x99;
        const uint32_t next_gen=(uint32_t(bank[0x14])<<24|uint32_t(bank[0x15])<<16|uint32_t(bank[0x16])<<8|bank[0x17])+1;
        ct::put32(bank,0x14,next_gen);ct::put32(bank,0x10,ct::adler(bank));
        // Erase & program inactive bank A (0xff004000) via authentic Micron commands.
        MMIOBusWrite(0xff004000,1,0x20);MMIOBusWrite(0xff004000,1,0xd0);CHECK(MMIOBusRead(0xff004000,1)&0x80);
        MMIOBusWrite(0xff004000,1,0xff);
        for(unsigned i=0;i<8192;++i) {
            MMIOBusWrite(0xff004000u+i,1,0x40);MMIOBusWrite(0xff004000u+i,1,bank[i]);
            CHECK(MMIOBusRead(0xff004000,1)&0x80);
        }
        MMIOBusWrite(0xff004000,1,0xff);
        CHECK(bank_checkpoint_drain_for_exit());
        CHECK(native_wire_reset_for_restart());
        CHECK(!bank_checkpoint_bound()&&!native_wire_context_active()&&!MMIOBusInRange(0xff004000));
        CHECK(static_cast<uint8_t *>(mem)[0x4000]==0); // PROT_READ|PROT_WRITE restored on WAVE1 page.
        // Confirm .storage.lock stayed continuously held by LaunchOwner across reset.
        const int probe=open((f.bundle+"/.storage.lock").c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        CHECK(probe>=0);
        CHECK(flock(probe,LOCK_EX|LOCK_NB)!=0&&(errno==EWOULDBLOCK||errno==EAGAIN));
        close(probe);
        // Generation 1: fresh OF session over same LaunchOwner, verify 0x42 and 0x99, write 0x77.
        calls.ctx=native_wire_create(true,calls.ram);CHECK(calls.ctx&&of_ci_has_legacy_nvram(calls.ctx));
        CHECK(native_wire_bind(calls.ctx));
        calls.text(path.c_str());ih=calls.invoke("open",{0x100500});CHECK(ih);
        CHECK(calls.invoke("seek",{ih,0,0x100})==0);calls.bytes[0x1000]=0;
        CHECK(calls.invoke("read",{ih,0x101000,1})==1&&calls.bytes[0x1000]==0x42);
        CHECK(calls.invoke("seek",{ih,0,0x180})==0);calls.bytes[0x1000]=0;
        CHECK(calls.invoke("read",{ih,0x101000,1})==1&&calls.bytes[0x1000]==0x99);
        CHECK(calls.invoke("seek",{ih,0,0x101})==0);calls.bytes[0x1000]=0x77;
        CHECK(calls.invoke("write",{ih,0x101000,1})==1);
        calls.invoke("close",{ih},0);calls.invoke("quiesce",{},0);
        CHECK(!native_wire_failed()&&bank_checkpoint_bound());
        CHECK(MMIOBusRead(0xff006101,1)==0x77&&MMIOBusRead(0xff006180,1)==0x99);
        CHECK(bank_checkpoint_drain_for_exit()&&bank_checkpoint_teardown());
        ns_ofci_shim_bind(nullptr,nullptr);native_wire_close();
        CHECK(!bank_checkpoint_bound()&&static_cast<uint8_t *>(mem)[0x4000]==0);CHECK(!munmap(mem,0x1000000));
        LaunchOwner reopened;CHECK(reopened.open(f.options(false))==Error::ok);Bytes logical;
        CHECK(reopened.borrow()->firmware_snapshot(logical)==Error::ok&&
              logical[0x100]==0x42&&logical[0x101]==0x77&&logical[0x180]==0x99);
        reopened.close();return;
    }
    if(mode==20) {
        // Fail-closed same-PID Restart refusal when checkpoint durability fails:
        // erase both banks so no valid bank exists -> drain fails -> exit 70, unbound, prior Store intact.
        MMIOBusWrite(0xff004000,1,0x20);MMIOBusWrite(0xff004000,1,0xd0);
        MMIOBusWrite(0xff006000,1,0x20);MMIOBusWrite(0xff006000,1,0xd0);
        MMIOBusWrite(0xff004000,1,0xff);
        CHECK(!native_wire_reset_for_restart());
        CHECK(native_wire_failed()&&fatal==70&&!bank_checkpoint_bound()&&!MMIOBusInRange(0xff004000));
        ns_ofci_shim_bind(nullptr,nullptr);native_wire_close();
        CHECK(!munmap(mem,0x1000000));
        LaunchOwner reopened;CHECK(reopened.open(f.options(false))==Error::ok);Bytes logical;
        CHECK(reopened.borrow()->firmware_snapshot(logical)==Error::ok&&logical[0x100]==0x42);
        reopened.close();return;
    }
    CHECK(MMIOBusLookup(0xfff04000u)<0); // Hardware reg metadata does not register a device.
    CHECK(MMIOBusRead(0xff004000,1)==0x5a);CHECK(MMIOBusRead(0xff004100,1)==0);
    // OF commits to the inactive bank; native reads preserve both physical banks.
    CHECK(MMIOBusRead(0xff006000,1)==0x5a);CHECK(MMIOBusRead(0xff006100,1)==0x42);
    CHECK(MMIOBusRead(0xff004000,4)!=0);CHECK(MMIOBusRead(0xff006000,4)!=0);
    CHECK(!MMIOBusInRange(0xff003fff)&&!MMIOBusInRange(0xff008000));
    CHECK(MMIOBusInRange(0xf3060000)==(mode==6)); // Retained OpenPIC owns this address.
    if(mode==3) {of_cell q[]={of_cell(uintptr_t("quiesce")),0,0};CHECK(fallback(calls.ctx,q)==-1);CHECK(native_wire_failed()&&fatal==70&&stops==1);}
    if(mode==2 || mode==15) for(unsigned i=0;i<4096;++i) CHECK(MMIOBusRead(0xff004000,1)==0x5a);
    native_wire_poll(); // First receipt publication runs in the calling CPU context.
    if(mode==7) {
        std::thread waiter([&]{int sig=0;CHECK(sigwait(&term,&sig)==0&&sig==SIGTERM);CHECK(native_wire_handle_sigterm());});
        CHECK(kill(getpid(),SIGTERM)==0);waiter.join();CHECK(fatal==143&&stops==1);
    }
    if(mode==19) {
        // #2985: the thread keeps waiting after the first TERM; each further TERM is one more
        // unwind request (stops), with status 143 and a receipt, and never ends the process.
        // One TERM at a time: standard signals do not queue, so wait for each to be taken.
        std::thread waiter([&]{int sig=0;CHECK(sigwait(&term,&sig)==0&&sig==SIGTERM);
            CHECK(native_wire_handle_sigterm());native_wire_further_sigterms(&term);});
        waiter.detach(); // Blocked in sigwait for the rest of the process, as in the emulator.
        for(int k=1;k<=3;++k) {
            fatal=0;CHECK(kill(getpid(),SIGTERM)==0);
            for(int i=0;i<5000 && __atomic_load_n(&stops,__ATOMIC_SEQ_CST)<k;++i) usleep(1000);
            CHECK(__atomic_load_n(&stops,__ATOMIC_SEQ_CST)==k);
            for(int i=0;i<1000 && __atomic_load_n(&fatal,__ATOMIC_SEQ_CST)!=143;++i) usleep(1000);
            CHECK(__atomic_load_n(&fatal,__ATOMIC_SEQ_CST)==143);
        }
        usleep(50000);CHECK(__atomic_load_n(&stops,__ATOMIC_SEQ_CST)==3); // No request without a TERM.
    }
    CHECK(bank_checkpoint_drain_for_exit());CHECK(bank_checkpoint_drain_for_exit()); // RESET then Quit is idempotent.
    CHECK(bank_checkpoint_teardown());ns_ofci_shim_bind(nullptr,nullptr);native_wire_close();
    CHECK(!bank_checkpoint_bound()&&static_cast<uint8_t *>(mem)[0x4000]==0);CHECK(!munmap(mem,0x1000000));
    LaunchOwner reopened;CHECK(reopened.open(f.options(false))==Error::ok);Bytes logical;
    CHECK(reopened.borrow()->firmware_snapshot(logical)==Error::ok&&logical[0x100]==0x42);reopened.close();
}
int main() {
    for(unsigned mode=0;mode<22;++mode) {
        FILE *log=tmpfile();CHECK(log);
        pid_t p=fork();CHECK(p>=0);if(!p){CHECK(dup2(fileno(log),STDERR_FILENO)>=0);run(mode);exit(0);}int status;
        CHECK(waitpid(p,&status,0)==p);
        rewind(log);std::string output;char buf[4096];size_t n;
        while((n=fread(buf,1,sizeof buf,log)))output.append(buf,n);fclose(log);
        if(!WIFEXITED(status)||WEXITSTATUS(status))
            fprintf(stderr,"native wire case %u: signal=%d exit=%d\n%s",mode,
                WIFSIGNALED(status)?WTERMSIG(status):0,WIFEXITED(status)?WEXITSTATUS(status):-1,output.c_str());
        CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==0);
        // Same full owner/OF/MMIO/drain/reopen sequence with observers off/on.
        // Receipts attest admission, not a guest access or successful flush.
        if(mode==2 || mode==15) {
            CHECK(output.find("[NVRAM-NATIVE-WIRE] config diagnostics="+std::to_string(mode==15))!=std::string::npos);
            CHECK(output.find("[NVRAM-NATIVE-WIRE] OWNER admitted")!=std::string::npos);
            for(const char *marker:{"[NVRAM-ACCESS] FIRST","[NVRAM-ACCESS] PROGRESS","[NVRAM-NATIVE-WIRE] DEVICE","HANDOFF OF->checkpoint"}) {
                if((output.find(marker)!=std::string::npos)!=(mode==15)) fprintf(stderr,"mode=%u marker=%s output=%s",mode,marker,output.c_str());
                CHECK((output.find(marker)!=std::string::npos)==(mode==15));
            }
        }
        if(mode==3 || mode==13 || mode==14 || mode==16 || mode==17 || mode==20)
            CHECK(output.find("[NVRAM-NATIVE-WIRE] REFUSED")!=std::string::npos);
        if(mode==4 || mode==21)
            CHECK(output.find("[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase")!=std::string::npos);
        if(mode==19) // #2985: one receipt per further TERM (the first prints from RequestHostForceQuit).
            for(const char *r:{"[HOST-QUIT] SIGTERM 2 on the native-wire thread","[HOST-QUIT] SIGTERM 3 on the native-wire thread"})
                CHECK(output.find(r)!=std::string::npos);
    }
    puts("native wire: PASS; actual owner/OF/checkpoint/MMIO + fixed WAVE1, synthetic main RAM/lease; no guest");
}
