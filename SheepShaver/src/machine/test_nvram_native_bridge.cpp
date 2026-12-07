#include "nvram_native_bridge.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <unistd.h>
using namespace ns_nvram;
using Pump=NativeFlashBridge::Pump;
static unsigned checks;
#define CHECK(x) do {++checks;assert(x);} while(0)
static std::string directory() {char p[]="/tmp/ns-native-bridge-XXXXXX";char *d=mkdtemp(p);CHECK(d);return d;}
static Snapshot disk(const std::string &p) {
    std::ifstream f(p+"/state.v1",std::ios::binary);
    Bytes bytes(std::istreambuf_iterator<char>(f),{});Snapshot s;
    CHECK(decode_for_layout(bytes,"vm",Layout::core99_parameter_banks,s)==Error::ok);return s;
}
struct FaultState {
    std::atomic<int> mode{0};
    std::atomic<bool> entered{false};
    std::mutex mutex;std::condition_variable wake;bool released=false;
    void release() {std::lock_guard<std::mutex> l(mutex);released=true;wake.notify_all();}
};
static int fault(const char *stage,void *p) {
    auto &s=*static_cast<FaultState *>(p);int mode=s.mode.load();
    if(mode==1 && !strcmp(stage,"write")) {
        s.entered=true;std::unique_lock<std::mutex> l(s.mutex);
        s.wake.wait(l,[&s]{return s.released;});return 0;
    }
    if(mode==2 && !strcmp(stage,"write")) {s.mode=0;return EIO;}
    // Updating Store first publishes previous.v1, then state.v1. Fail only
    // after state rename, not after the durable previous-generation publication.
    if(mode==3 && !strcmp(stage,"directory-sync")) {
        s.mode=4;return 0;
    }
    if(mode==4 && !strcmp(stage,"directory-sync")) {s.mode=0;return EIO;}
    return 0;
}
static Pump settle(NativeFlashBridge &b) {
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    for(;;) {
        Pump r=b.pump();if(r!=Pump::pending) return r;
        CHECK(std::chrono::steady_clock::now()<deadline);
        std::this_thread::yield();
    }
}
static void store(newsheep::core99::NativeDevice &d,uint32_t off,uint8_t byte) {
    CHECK(d.supports(d.opaque,off,1,true));CHECK(d.write(d.opaque,off,1,byte));
}
static uint64_t load(newsheep::core99::NativeDevice &d,uint32_t off,unsigned width=1) {
    uint64_t result=0xdead;
    CHECK(d.supports(d.opaque,off,width,false));CHECK(d.read(d.opaque,off,width,&result));return result;
}
static Bytes firmware_banks() {
    Bytes b(parameter_bytes,0xff);std::fill(b.begin(),b.begin()+8192,0);
    b[0]=0x5a;b[3]=2;b[4]='S';b[23]=1;
    unsigned sum=0;for(unsigned i=0;i<16;++i) if(i!=1) {sum+=b[i];sum=(sum&255)+(sum>>8);}
    b[1]=uint8_t(sum);
    uint32_t lo=1,hi=0;for(size_t i=20;i<8192;++i) {lo=(lo+b[i])%65521;hi=(hi+lo)%65521;}
    uint32_t adler=hi<<16|lo;for(unsigned i=0;i<4;++i) b[16+i]=uint8_t(adler>>(24-8*i));
    return b;
}
static void full_bank(const MicronFlash::Image &context) {
    const auto path=directory();DurableFlash owner;Bytes banks=firmware_banks();
    CHECK(owner.open_owned(path,"vm",context)==Error::missing);
    CHECK(owner.initialize(banks)==Error::ok);
    NativeFlashBridge bridge(owner);auto port=bridge.device();
    Bytes desired(banks.begin(),banks.begin()+8192);desired[0x123]=0x44;desired[23]=2;
    uint32_t lo=1,hi=0;for(size_t i=20;i<8192;++i) {lo=(lo+desired[i])%65521;hi=(hi+lo)%65521;}
    uint32_t adler=hi<<16|lo;for(unsigned i=0;i<4;++i) desired[16+i]=uint8_t(adler>>(24-8*i));
    store(port,0x6000,0x20);store(port,0x6000,0xd0);
    CHECK(settle(bridge)==Pump::completed);
    store(port,0x4000,0xff);
    uint64_t programs=0;
    for(size_t i=0;i<desired.size();++i) {
        store(port,uint32_t(0x6000+i),0x40);store(port,uint32_t(0x6000+i),desired[i]);
        Pump result=settle(bridge);
        if(desired[i]==0xff) CHECK(result==Pump::idle); // Specified null WRITE.
        else {CHECK(result==Pump::completed);++programs;}
        CHECK((load(port,0x4000)&0xb8)==0x80); // Poll bank A for bank B.
    }
    store(port,0x4000,0xff);
    for(size_t i=0;i<desired.size();++i) CHECK(load(port,uint32_t(0x6000+i))==desired[i]);
    auto actual=disk(path);
    CHECK(actual.generation==programs+2); // Host sequence != guest bank generation.
    CHECK(std::equal(banks.begin(),banks.begin()+8192,actual.payload.begin()+context_digest_bytes));
    CHECK(std::equal(desired.begin(),desired.end(),actual.payload.begin()+context_digest_bytes+8192));
    CHECK(bridge.counts().durable==programs+1 && bridge.counts().submitted==programs+1);
    CHECK(bridge.shutdown());owner.close();
    CHECK(owner.open_owned(path,"vm",context)==Error::ok);
    uint8_t value=0;CHECK(owner.read(0x6123,value)==MicronFlash::Result::ok && value==0x44);
    printf("Full synthetic bank: %llu programs + 1 erase durably completed; reopen PASS\n",
        (unsigned long long)programs);
}
int main() {
    MicronFlash::Image context(MicronFlash::capacity,0xff);Bytes banks(parameter_bytes,0xaa);
    auto path=directory();FaultState f;DurableFlash owner;
    // Geometry preflight precedes the engine's authenticated functional seal.
    // It must not itself seal or touch the device/Store, and the CPU pump is
    // inert while firmware still owns its healthy logical view.
    CHECK(owner.open_firmware_owned(path,"vm",context)==Error::missing);
    CHECK(owner.initialize(firmware_banks())==Error::ok);
    {
        NativeFlashBridge b(owner);auto port=b.device();
        CHECK(port.supports(port.opaque,0x4000,4,false));
        CHECK(port.supports(port.opaque,0x4000,1,true));
        CHECK(!port.supports(port.opaque,0x4000,4,true));
        CHECK(b.pump()==Pump::idle && b.counts().submitted==0);
        CHECK(owner.phase()==DurableFlash::Phase::firmware && disk(path).generation==1);
        CHECK(owner.seal_firmware()==Error::ok);
        CHECK((load(port,0x4000,4)>>24)==0x5a);
        CHECK(b.shutdown());
    }
    owner.close();
    CHECK(owner.open_firmware_owned(path,"vm",context)==Error::ok);
    {
        NativeFlashBridge b(owner);auto port=b.device();uint64_t untouched=0x1234;
        CHECK(!port.read(port.opaque,0x4000,4,&untouched) && untouched==0x1234);
        CHECK(owner.phase()==DurableFlash::Phase::firmware && disk(path).generation==1);
        CHECK(b.pump()==Pump::fatal && !b.shutdown());
    }
    owner.close();path=directory();
    CHECK(owner.open_owned(path,"vm",context,fault,&f)==Error::missing);
    CHECK(owner.initialize(banks)==Error::ok);
    NativeFlashBridge bridge(owner);auto d=bridge.device();
    for(unsigned w:{1u,2u,4u,8u}) CHECK(load(d,0x4020,w)==(w==8?UINT64_C(0xaaaaaaaaaaaaaaaa):((UINT64_C(1)<<(w*8))-1)/255*0xaa));
    for(unsigned w:{0u,2u,3u,4u,8u,16u}) {
        CHECK(!d.supports(d.opaque,0x4020,w,true));CHECK(!d.write(d.opaque,0x4020,w,0));
    }
    CHECK(!d.supports(d.opaque,0x3fff,1,false));
    CHECK(!d.supports(d.opaque,0x7ffc,8,false));
    CHECK(!d.supports(d.opaque,UINT32_MAX,4,false));
    CHECK(!d.supports(d.opaque,0x4021,4,false));
    CHECK(bridge.counts().writes==0 && bridge.counts().submitted==0);
    store(d,0x4020,0x40);CHECK(bridge.pump()==Pump::idle);
    f.mode=1;store(d,0x4020,0);
    CHECK(disk(path).generation==1 && bridge.counts().submitted==0);
    CHECK((load(d,0x4000)&0x80)==0); // No completion merely from accepting data.
    CHECK(bridge.pump()==Pump::pending);
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(!f.entered.load()) {CHECK(std::chrono::steady_clock::now()<deadline);std::this_thread::yield();}
    for(unsigned i=0;i<20;++i) {CHECK((load(d,0x4000)&0x80)==0);CHECK(bridge.pump()==Pump::pending);}
    store(d,0x4000,0xff);CHECK(bridge.counts().ignored_busy==1);
    CHECK(load(d,0x4000,4)==0 && disk(path).generation==1);
    f.release();CHECK(settle(bridge)==Pump::completed);
    CHECK(bridge.counts().submitted==1 && bridge.counts().durable==1);
    auto written=disk(path);CHECK(written.generation==2 && written.payload[context_digest_bytes+0x20]==0);
    for(size_t i=0;i<parameter_bytes;++i) CHECK(written.payload[context_digest_bytes+i]==(i==0x20?0:0xaa));
    CHECK(load(d,0x4000)==0x80);
    store(d,0x4000,0xff);CHECK(load(d,0x4020,4)==0x00aaaaaa);
    CHECK(bridge.pump()==Pump::idle);
    // Suspend before prepare has no worker job. Shutdown cannot silently discard
    // it; the owner can still explicitly resume and finish before detaching.
    store(d,0x6000,0x20);store(d,0x6000,0xd0);store(d,0x4000,0xb0);
    CHECK(bridge.pump()==Pump::pending && bridge.counts().submitted==1);
    CHECK(!bridge.shutdown());CHECK(load(d,0x4000)==0xc0);
    store(d,0x4000,0xd0);CHECK(settle(bridge)==Pump::completed);
    CHECK(bridge.counts().submitted==2 && bridge.counts().durable==2);
    written=disk(path);CHECK(written.generation==3);
    for(size_t i=0;i<parameter_bytes;++i) CHECK(written.payload[context_digest_bytes+i]==(i>=8192?0xff:(i==0x20?0:0xaa)));
    CHECK(bridge.shutdown());CHECK(!d.supports(d.opaque,0x4000,1,false));
    Store competitor;CHECK(competitor.open_owned_layout(path,"vm",Layout::core99_parameter_banks)==Error::busy);
    owner.close();CHECK(owner.open_owned(path,"vm",context)==Error::ok);
    uint8_t byte=1;CHECK(owner.read(0x4020,byte)==MicronFlash::Result::ok && byte==0);owner.close();
    for(bool uncertain:{false,true}) {
        const auto dir=directory();FaultState fail;
        CHECK(owner.open_owned(dir,"vm",context,fault,&fail)==Error::missing);
        CHECK(owner.initialize(banks)==Error::ok);
        NativeFlashBridge b(owner);auto port=b.device();fail.mode=uncertain?3:2;
        store(port,0x4020,0x40);store(port,0x4020,0);
        CHECK(settle(b)==(uncertain?Pump::fatal:Pump::device_error));
        CHECK(b.counts().durable==0 && b.counts().failed==1);
        CHECK(disk(dir).generation==(uncertain?2u:1u));
        if(uncertain) CHECK(!port.supports(port.opaque,0x4000,1,false));
        else CHECK((load(port,0x4000)&0x90)==0x90);
        CHECK(!b.shutdown());CHECK(!b.shutdown());owner.close();
    }
    // A durability failure observed during shutdown stays a failed outcome on
    // repeated shutdown; joining a failed worker must not become an all-clear.
    {
        auto dir=directory();FaultState fail;
        CHECK(owner.open_owned(dir,"vm",context,fault,&fail)==Error::missing);
        CHECK(owner.initialize(banks)==Error::ok);
        NativeFlashBridge b(owner);auto port=b.device();fail.mode=2;
        store(port,0x4020,0x40);store(port,0x4020,0);
        CHECK(!b.shutdown());CHECK(!b.shutdown());
        CHECK(b.counts().submitted==1 && b.counts().failed==1 && b.counts().durable==0);
        CHECK(disk(dir).generation==1);owner.close();
    }
    // Stopped-owner shutdown drains a real in-flight job. The releasing helper
    // never touches model/Store; only the one executor performs persistence.
    auto dir=directory();FaultState blocked;
    CHECK(owner.open_owned(dir,"vm",context,fault,&blocked)==Error::missing);
    CHECK(owner.initialize(banks)==Error::ok);
    {
        NativeFlashBridge b(owner);auto port=b.device();blocked.mode=1;
        store(port,0x4020,0x40);store(port,0x4020,0);CHECK(b.pump()==Pump::pending);
        std::thread release([&]{
            while(!blocked.entered.load()) std::this_thread::yield();
            blocked.release();
        });
        CHECK(b.shutdown());release.join();CHECK(b.counts().durable==1 && disk(dir).generation==2);
    }
    owner.close();
    if(std::getenv("NS_TEST_NATIVE_FULL_BANK")) full_bank(context);
    printf("Native flash bridge: %u checks PASS (real host executor, no guest claim)\n",checks);
}
