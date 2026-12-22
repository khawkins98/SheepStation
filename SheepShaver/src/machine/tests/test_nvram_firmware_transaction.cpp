#include "nvram_firmware_transaction.h"
#include "nvram_durable_flash.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <thread>
#include <type_traits>
#include <sys/wait.h>
#include <unistd.h>
using namespace ns_nvram;
namespace fw = ns_nvram_firmware_txn;
using Phase = DurableFlash::Phase;
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %d check %u failed\n",__LINE__,checks); abort(); } } while (0)
static uint32_t word(const Bytes &b,size_t p) {
    return uint32_t(b[p])<<24 | uint32_t(b[p+1])<<16 | uint32_t(b[p+2])<<8 | b[p+3];
}
static void word(Bytes &b,size_t p,uint32_t v) {
    for(int i=3;i>=0;--i) { b[p+i]=uint8_t(v);v>>=8; }
}
// Independent test-only exact classic checksum/Adler, not shared producer code.
static uint8_t header(const Bytes &b,size_t p) {
    uint8_t c=0;
    for(size_t i=0;i<16;++i) {
        uint8_t n=uint8_t(c+(i==1?0:b[p+i]));
        c=uint8_t(n+(n<c));
    }
    return c;
}
static uint32_t adler(const Bytes &b,size_t p) {
    uint32_t lo=1,hi=0;
    for(size_t at=20;at<8192;) {
        size_t end=std::min(at+5000,size_t(8192));
        while(at<end) { lo+=b[p+at++];hi+=lo; }
        lo%=65521;hi%=65521;
    }
    return hi<<16|lo;
}
static void checksum(Bytes &b,size_t p) { b[p+1]=header(b,p);word(b,p+16,adler(b,p)); }
static uint32_t valid(const Bytes &b,size_t p) {
    return b[p]==0x5a && b[p+1]==header(b,p) && word(b,p+16)==adler(b,p)?word(b,p+20):0;
}
static Bytes synthetic(uint32_t a=7,uint32_t b=6) {
    Bytes result(16384,0);
    for(size_t p:{size_t(0),size_t(8192)}) {
        result[p]=0x5a;result[p+3]=2;result[p+4]='T';
        word(result,p+20,p?b:a);checksum(result,p);
    }
    return result; // deliberately no inner partitions or preferences.
}
static std::string directory() { char path[]="/tmp/ns-fw-transaction-XXXXXX";CHECK(mkdtemp(path));return path; }
static Bytes file(const std::string &p) { std::ifstream f(p,std::ios::binary);return Bytes(std::istreambuf_iterator<char>(f),{}); }
static Snapshot snapshot(const std::string &path) {
    Snapshot s; CHECK(decode_for_layout(file(path+"/state.v1"),"vm",Layout::core99_parameter_banks,s)==Error::ok);return s;
}
struct FaultState {
    const char *stage="";
    unsigned skip=0;
    bool block=false,crash=false;
    std::atomic<bool> entered{false},release{false};
};
static int fault(const char *stage,void *opaque) {
    auto &f=*static_cast<FaultState*>(opaque);
    if(strcmp(stage,f.stage)) return 0;
    if(f.skip) { --f.skip;return 0; }
    if(f.crash) _exit(77);
    if(f.block) { f.entered=true;while(!f.release.load())std::this_thread::yield();return 0; }
    f.stage="";return EIO;
}
static DurableFlash::FirmwareTicket commit(DurableFlash &d,uint32_t offset,const Bytes &patch) {
    DurableFlash::FirmwareTicket t;
    CHECK(d.prepare_firmware_write(offset,patch,t)==Error::ok && t);
    auto receipt=d.persist_firmware(t);
    CHECK(receipt.error()==Error::ok);
    CHECK(d.seal_firmware()==Error::busy);
    CHECK(d.finish_firmware(receipt)==Error::ok);
    CHECK(d.phase()==Phase::firmware_committed && d.seal_firmware()==Error::busy);
    CHECK(d.acknowledge_firmware(t,true)==Error::ok);
    return t;
}
static void pure() {
    const Bytes banks=synthetic();
    fw::Selection selected{99,99};
    CHECK(fw::select(banks,selected)==fw::Result::ok && selected.bank==0 && selected.generation==7);
    CHECK(fw::select(synthetic(7,7),selected)==fw::Result::ok && selected.bank==0);
    CHECK(fw::select(synthetic(7,8),selected)==fw::Result::ok && selected.bank==1);
    fw::Candidate out{{9},{99,99},true};
    const auto sentinel=out;
    CHECK(fw::build(Bytes(2),32,{4},out)==fw::Result::size && out.banks==sentinel.banks);
    CHECK(fw::build(Bytes(16384,0xff),32,{4},out)==fw::Result::invalid_bank && out.banks==sentinel.banks);
    CHECK(fw::build(synthetic(0,0),32,{4},out)==fw::Result::invalid_bank);
    CHECK(fw::build(banks,UINT32_MAX,{4},out)==fw::Result::range);
    CHECK(fw::build(banks,8193,{},out)==fw::Result::range);
    CHECK(fw::build(banks,8192,{4},out)==fw::Result::range);
    CHECK(fw::build(banks,8192,{},out)==fw::Result::ok && !out.changed && out.banks==banks);
    CHECK(fw::build(banks,32,{0},out)==fw::Result::ok && !out.changed);
    Bytes whole(banks.begin(),banks.begin()+8192);whole.back()=0x42;
    CHECK(fw::build(banks,0,whole,out)==fw::Result::ok && out.changed);
    CHECK(valid(out.banks,0)==7 && valid(out.banks,8192)==8);
    CHECK(out.selected.bank==1 && out.selected.generation==8);
    for(size_t i=0;i<8192;++i)CHECK(out.banks[i]==banks[i]);
    for(size_t i=0;i<8192;++i)
        if(!(i>=16 && i<24))CHECK(out.banks[8192+i]==whole[i]);
    Bytes next=out.banks;
    CHECK(fw::build(next,0xc30,Bytes(16,0xa0),out)==fw::Result::ok && out.selected.bank==0);
    CHECK(valid(out.banks,0)==9 && valid(out.banks,8192)==8);
    for(size_t i=8192;i<16384;++i)CHECK(out.banks[i]==next[i]);
    for(uint32_t i=0;i<32;++i) {
        fw::Candidate untouched{{1,2},{55,66},true};
        CHECK(fw::build(banks,i,{uint8_t(banks[i]^1)},untouched)==fw::Result::metadata);
        CHECK(untouched.banks==Bytes({1,2}) && untouched.selected.bank==55);
    }
    CHECK(fw::build(synthetic(UINT32_MAX,6),32,{1},out)==fw::Result::generation_wrap);
    CHECK(fw::build(synthetic(UINT32_MAX,6),8192,{},out)==fw::Result::ok && !out.changed);
    Bytes invalid=banks;invalid[8192]=0;
    CHECK(fw::build(invalid,32,{1},out)==fw::Result::ok && valid(out.banks,8192)==8);
    CHECK(std::equal(banks.begin(),banks.begin()+8192,out.banks.begin()));
    invalid=banks;invalid[0]=0;
    CHECK(fw::build(invalid,32,{1},out)==fw::Result::ok && out.selected.bank==0 && valid(out.banks,0)==7);
}
int main() {
    static_assert(!std::is_constructible<DurableFlash::FirmwareReceipt,DurableFlash::Receipt>::value,"typed receipts");
    static_assert(!std::is_constructible<DurableFlash::FirmwareTicket,DurableFlash::Ticket>::value,"typed tickets");
    pure();
    const MicronFlash::Image context(MicronFlash::capacity,0x6d);
    const Bytes banks=synthetic();
    const auto path=directory();
    DurableFlash d,competitor;
    FaultState f;
    CHECK(d.open_firmware_owned(path,"vm",context,fault,&f)==Error::missing);
    std::shared_ptr<const Snapshot> verified;
    CHECK(d.verify_launch_snapshot(verified)==Error::missing && !verified);
    CHECK(d.phase()==Phase::firmware && d.seal_firmware()==Error::busy);
    CHECK(competitor.open_firmware_owned(path,"vm",context)==Error::busy);
    CHECK(d.initialize(banks)==Error::ok);
    CHECK(d.verify_launch_snapshot(verified)==Error::ok && verified->generation==1 &&
          verified->payload==snapshot(path).payload);
    Bytes logical;
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical==Bytes(banks.begin(),banks.begin()+8192));
    const Bytes initial_file=file(path+"/state.v1");
    DurableFlash::FirmwareTicket t;
    CHECK(d.prepare_firmware_write(8192,{},t)==Error::ok && !t);
    CHECK(d.prepare_firmware_write(32,{0},t)==Error::ok && !t);
    CHECK(file(path+"/state.v1")==initial_file && snapshot(path).generation==1);
    CHECK(d.prepare_firmware_write(32,{0x38},t)==Error::ok && t);
    const auto genesis_verified=verified;
    CHECK(d.verify_launch_snapshot(verified)==Error::busy && verified==genesis_verified);
    CHECK(file(path+"/state.v1")==initial_file);
    CHECK(d.acknowledge_firmware(t,true)==Error::conflict);
    const auto other_path=directory();
    CHECK(competitor.open_firmware_owned(other_path,"vm",context)==Error::missing);
    CHECK(competitor.initialize(banks)==Error::ok);
    DurableFlash::FirmwareTicket other_ticket;
    CHECK(competitor.prepare_firmware_write(32,{0x11},other_ticket)==Error::ok);
    auto alien=competitor.persist_firmware(t);
    CHECK(alien.error()==Error::conflict && d.finish_firmware(alien)==Error::conflict);
    auto alien_success=competitor.persist_firmware(other_ticket);
    CHECK(alien_success.error()==Error::ok && d.finish_firmware(alien_success)==Error::conflict);
    CHECK(competitor.finish_firmware(alien_success)==Error::ok);
    CHECK(competitor.acknowledge_firmware(other_ticket,true)==Error::ok);
    competitor.close();
    f.stage="write";f.block=true;
    std::unique_ptr<DurableFlash::FirmwareReceipt> receipt;
    std::thread executor([&]{receipt.reset(new DurableFlash::FirmwareReceipt(d.persist_firmware(t)));});
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(!f.entered.load() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    CHECK(f.entered.load());
    for(unsigned i=0;i<100;++i) {
        Bytes untouched{9};DurableFlash::FirmwareTicket other;
        CHECK(d.firmware_snapshot(untouched)==Error::busy && untouched==Bytes({9}));
        CHECK(d.verify_launch_snapshot(verified)==Error::busy && verified==genesis_verified);
        CHECK(d.prepare_firmware_write(33,{1},other)==Error::busy && !other);
        CHECK(d.initialize(banks)==Error::conflict && d.seal_firmware()==Error::busy);
    }
    f.release=true;
    // Concurrent Store completion must not tempt owner APIs to inspect its
    // changing snapshot before synchronized receipt return (TSan control).
    for(unsigned i=0;i<1000;++i) {
        CHECK(d.firmware_snapshot(logical)==Error::busy);
        CHECK(d.initialize(banks)==Error::conflict);
        CHECK(d.seal_firmware()==Error::busy);
    }
    executor.join();f.stage="";f.block=false;
    CHECK(receipt->error()==Error::ok && snapshot(path).generation==2);
    const auto actual=snapshot(path);
    CHECK(Bytes(actual.payload.begin()+context_digest_bytes,actual.payload.end())==t->banks);
    CHECK(std::equal(banks.begin(),banks.begin()+8192,t->banks.begin()));
    auto replay=d.persist_firmware(t);
    CHECK(replay.error()==Error::conflict && d.finish_firmware(replay)==Error::conflict);
    CHECK(d.finish_firmware(*receipt)==Error::ok);
    CHECK(d.verify_launch_snapshot(verified)==Error::busy && verified==genesis_verified);
    CHECK(d.finish_firmware(*receipt)==Error::conflict);
    CHECK(d.seal_firmware()==Error::busy);
    CHECK(d.acknowledge_firmware(t,true)==Error::ok);
    CHECK(d.acknowledge_firmware(t,true)==Error::conflict);
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical[32]==0x38 && word(logical,20)==8);
    CHECK(file(path+"/previous.v1")==initial_file);
    auto old=t;
    t=commit(d,33,{0x49});
    CHECK(snapshot(path).generation==3);
    CHECK(d.firmware_snapshot(logical)==Error::ok && word(logical,20)==9);
    CHECK(d.acknowledge_firmware(old,true)==Error::conflict);
    CHECK(d.seal_firmware()==Error::ok && d.phase()==Phase::native);
    CHECK(d.verify_launch_snapshot(verified)==Error::busy && verified==genesis_verified);
    CHECK(d.prepare_firmware_write(34,{1},t)==Error::busy);
    CHECK(d.seal_firmware()==Error::busy);
    uint8_t value;
    CHECK(d.read(0x4020,value)==MicronFlash::Result::ok && value==0x38);
    CHECK(d.write(0x6000,0x40)==MicronFlash::Result::ok);
    CHECK(d.write(0x6022,0x52)==MicronFlash::Result::ok);
    DurableFlash::Ticket native;
    CHECK(d.prepare(native)==Error::ok);
    auto native_receipt=d.persist(native);
    CHECK(native_receipt.error()==Error::ok && d.finish(native_receipt)==Error::ok);
    d.close();
    CHECK(d.open_firmware_owned(path,"vm",context,fault,&f)==Error::ok);
    CHECK(d.persist_firmware(old).error()==Error::conflict);
    CHECK(d.finish_firmware(*receipt)==Error::conflict);
    CHECK(d.persist(native).error()==Error::conflict && d.finish(native_receipt)==Error::conflict);

    // A durable but unreported write cannot pass the phase seal.
    CHECK(d.prepare_firmware_write(35,{0x61},t)==Error::ok);
    auto r=d.persist_firmware(t);CHECK(r.error()==Error::ok && d.finish_firmware(r)==Error::ok);
    CHECK(d.acknowledge_firmware(t,false)==Error::indeterminate);
    CHECK(d.seal_firmware()==Error::indeterminate);
    CHECK(d.read(0x4000,value)==MicronFlash::Result::recovery_required);
    d.close();CHECK(d.open_firmware_owned(path,"vm",context,fault,&f)==Error::ok);
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical[35]==0x61);
    const Bytes before_fail=file(path+"/state.v1");
    CHECK(d.prepare_firmware_write(36,{0x62},t)==Error::ok);f.stage="write";
    auto failed=d.persist_firmware(t);
    CHECK(failed.error()==Error::io && d.finish_firmware(failed)==Error::io);
    CHECK(d.phase()==Phase::faulted && d.seal_firmware()==Error::indeterminate);
    CHECK(file(path+"/state.v1")==before_fail);
    d.close();CHECK(d.open_firmware_owned(path,"vm",context,fault,&f)==Error::ok);
    CHECK(d.prepare_firmware_write(36,{0x62},t)==Error::ok);f.stage="directory-sync";f.skip=1;
    auto uncertain=d.persist_firmware(t);
    CHECK(uncertain.error()==Error::indeterminate && d.finish_firmware(uncertain)==Error::indeterminate);
    CHECK(d.seal_firmware()==Error::indeterminate);
    d.close();CHECK(d.open_firmware_owned(path,"vm",context)==Error::ok);
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical[36]==0x62);
    // Early native reads cannot silently allow a later seal.
    CHECK(d.read(0x4000,value)==MicronFlash::Result::recovery_required);
    CHECK(d.seal_firmware()==Error::indeterminate);
    d.close();

    // Real child death after rename, before firmware acknowledgment.
    pid_t child=fork();CHECK(child>=0);
    if(!child) {
        DurableFlash c;FaultState crash;
        CHECK(c.open_firmware_owned(path,"vm",context,fault,&crash)==Error::ok);
        DurableFlash::FirmwareTicket work;
        CHECK(c.prepare_firmware_write(37,{0x63},work)==Error::ok);
        crash.stage="directory-sync";crash.skip=1;crash.crash=true;
        c.persist_firmware(work);_exit(1);
    }
    int status;CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==77);
    CHECK(d.open_firmware_owned(path,"vm",context)==Error::ok);
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical[37]==0x63);d.close();

    // Two acknowledged calls are not one synthetic transaction. Retain the
    // intermediate inner partition state across an actual process death.
    const auto partition_path=directory();
    CHECK(d.open_firmware_owned(partition_path,"vm",context)==Error::missing);
    CHECK(d.initialize(banks)==Error::ok);d.close();
    Bytes apl(16,0);apl[0]=0xa0;apl[3]=0x51;memcpy(&apl[4],"APL,MacOS75",12);apl[1]=header(apl,0);
    child=fork();CHECK(child>=0);
    if(!child) {
        DurableFlash c;CHECK(c.open_firmware_owned(partition_path,"vm",context)==Error::ok);
        commit(c,0xc30,apl);_exit(79);
    }
    CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==79);
    CHECK(d.open_firmware_owned(partition_path,"vm",context)==Error::ok);
    CHECK(d.firmware_snapshot(logical)==Error::ok && valid(logical,0)==8);
    CHECK(std::equal(apl.begin(),apl.end(),logical.begin()+0xc30) && logical[0x1140]==0);
    Bytes free(16,0x77);free[0]=0x7f;free[1]=0;free[2]=0;free[3]=0xec;free[1]=header(free,0);
    commit(d,0x1140,free);
    CHECK(d.firmware_snapshot(logical)==Error::ok && valid(logical,0)==9);
    CHECK(std::equal(apl.begin(),apl.end(),logical.begin()+0xc30));
    CHECK(std::equal(free.begin(),free.end(),logical.begin()+0x1140));
    d.close();
    // Early native access while the executor runs latches a fault without a
    // race on executor-owned Store state. A real commit stays committed.
    CHECK(d.open_firmware_owned(partition_path,"vm",context,fault,&f)==Error::ok);
    CHECK(d.prepare_firmware_write(40,{0x71},t)==Error::ok);
    f.stage="write";f.block=true;f.entered=false;f.release=false;
    std::thread pending([&]{receipt.reset(new DurableFlash::FirmwareReceipt(d.persist_firmware(t)));});
    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(!f.entered.load() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    CHECK(f.entered.load());
    CHECK(d.read(0x4000,value)==MicronFlash::Result::recovery_required && d.phase()==Phase::faulted);
    f.release=true;pending.join();f.stage="";f.block=false;
    CHECK(receipt->error()==Error::ok && d.finish_firmware(*receipt)==Error::indeterminate);
    CHECK(d.acknowledge_firmware(t,true)==Error::conflict && d.seal_firmware()==Error::indeterminate);
    d.close();CHECK(d.open_firmware_owned(partition_path,"vm",context)==Error::ok);
    CHECK(d.firmware_snapshot(logical)==Error::ok && logical[40]==0x71);d.close();
    // Existing invalid images remain raw in native-only mode, but cannot be
    // repaired or admitted by a pre-native firmware open.
    const auto invalid_path=directory();
    CHECK(d.open_owned(invalid_path,"vm",context)==Error::missing);
    CHECK(d.initialize(Bytes(16384,0xff))==Error::ok);d.close();
    const Bytes invalid_file=file(invalid_path+"/state.v1");
    CHECK(d.open_firmware_owned(invalid_path,"vm",context)==Error::invalid);
    CHECK(d.seal_firmware()==Error::indeterminate && file(invalid_path+"/state.v1")==invalid_file);
    d.close();
    const auto rawpath=directory();
    CHECK(d.open_firmware_owned(rawpath,"vm",context)==Error::missing);
    CHECK(d.initialize(Bytes(16384,0))==Error::invalid);
    CHECK(d.initialize(banks)==Error::indeterminate && file(rawpath+"/state.v1").empty());
    d.close();
    CHECK(d.open_firmware_owned(partition_path,"vm",context)==Error::ok);
    CHECK(d.prepare_firmware_write(0,{0},t)==Error::invalid && d.seal_firmware()==Error::indeterminate);
    d.close();
    auto wrong=context;wrong[0]^=1;
    const Bytes final_file=file(partition_path+"/state.v1");
    CHECK(d.open_firmware_owned(partition_path,"vm",wrong)==Error::identity);
    CHECK(file(partition_path+"/state.v1")==final_file);
    d.close();
    const auto verify_path=directory();
    FaultState verify_fault;
    CHECK(d.open_firmware_owned(verify_path,"vm",context,fault,&verify_fault)==Error::missing);
    CHECK(d.initialize(banks)==Error::ok);
    CHECK(d.verify_launch_snapshot(verified)==Error::ok);
    const auto last_verified=verified;
    const Bytes before_verify=file(verify_path+"/state.v1");
    verify_fault.stage="read";
    CHECK(d.verify_launch_snapshot(verified)==Error::io && verified==last_verified);
    CHECK(d.phase()==Phase::faulted && d.seal_firmware()==Error::indeterminate);
    CHECK(d.verify_launch_snapshot(verified)==Error::indeterminate && verified==last_verified);
    CHECK(competitor.open_firmware_owned(verify_path,"vm",context)==Error::busy);
    CHECK(file(verify_path+"/state.v1")==before_verify);
    d.close();
    CHECK(d.open_firmware_owned(verify_path,"vm",context)==Error::ok);
    CHECK(d.verify_launch_snapshot(verified)==Error::ok && verified->generation==1);
    printf("Firmware transactions: %u checks PASS (real host commits; no OF or guest claim)\n",checks);
}
