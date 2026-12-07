// Offline composition of the exact-v02.28 client specification and selected
// virtual Micron byte device. No ROM execution, CPU mapping, guest defaults or
// host I/O: Completion::durable below is ONLY a synthetic executor assertion.
#include "core99_rom_client_test.h"
#include "nvram_micron_flash.h"
#include <cstdio>
#include <cstdlib>
#include <limits>
using namespace ns_core99_rom_test;
using Flash = ns_nvram::MicronFlash;
using Result = Flash::Result;
using Completion = Flash::Completion;
static uint64_t checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)
static const uint32_t bank_address[2] = {0x4000,0x6000};
static const int refused = -30000; // Fixture admission refusal, not a ROM error.
static uint64_t full_flushes, executor_visits, null_writes, verified_bytes;
static uint8_t read_byte(Flash &f, uint32_t address) {
    uint8_t out = 0x73;
    CHECK(f.read(address,out) == Result::ok);
    return out;
}
static void write_byte(Flash &f, uint32_t address, uint8_t byte) {
    CHECK(f.write(address,byte) == Result::ok);
}
static Flash::Image image_with(const Banks &banks) {
    Flash::Image image(Flash::capacity);
    CHECK(image.size()==0x100000);
    for (size_t i=0; i<image.size(); ++i)
        image[i]=uint8_t((i*31+(i>>9)*17+(i>>16)*91)^0xa7);
    for (unsigned b=0;b!=2;++b)
        std::copy(banks[b].begin(),banks[b].end(),image.begin()+bank_address[b]);
    return image;
}
static Banks load_banks(Flash &f) {
    Banks banks;
    for (unsigned b=0;b!=2;++b)
        for (size_t i=0;i!=8192;++i) banks[b][i]=read_byte(f,bank_address[b]+i);
    return banks;
}
// External oracle supplies complete input bytes and independently tabulated
// parameter block sizes. Do not derive the expected candidate from block_at(),
// prepare() or completed_image(): that would validate the model against itself.
struct Executor {
    enum class Hook { none, suspend_before, suspend_after, reset_before, reset_after, indeterminate };
    Flash &flash;
    Flash::Image authoritative;
    uint64_t last_token=0, accepted=0, prepared=0, completed=0;
    bool fail_next=false;
    Hook hook=Hook::none;
    explicit Executor(Flash &f,const Flash::Image &initial):flash(f),authoritative(initial) {}
    int execute(Flash::Kind kind,uint32_t start,uint32_t size,uint8_t data) {
        Flash::Operation op{};
        CHECK(flash.pending(op));
        CHECK(op.token>last_token && op.kind==kind && op.start==start && op.size==size);
        if (kind==Flash::Kind::program) CHECK(op.data==data);
        CHECK(flash.completed_image()==authoritative);
        last_token=op.token; ++accepted; ++executor_visits;
        CHECK(read_byte(flash,0x4000)==0);
        CHECK(read_byte(flash,0x4000)==read_byte(flash,0x6000));
        // Negative control beside the client lane: neither reads nor FF may
        // fabricate completion. Actual client commands are recorded separately.
        CHECK(flash.write(0x4000,0xff)==Result::busy);
        CHECK(read_byte(flash,0x4000)==0);
        CHECK(flash.complete(op.token,Completion::durable)==Result::unsupported);
        Flash::Image sentinel={0x1a,0x6c};
        CHECK(flash.prepare(op.token+1,sentinel)==Result::stale);
        CHECK(sentinel==Flash::Image({0x1a,0x6c}));
        CHECK(flash.complete(op.token+1,Completion::durable)==Result::stale);
        if (hook==Hook::reset_before) {
            flash.reset_pin();
            CHECK(flash.recovery_required());
            CHECK(flash.prepare(op.token,sentinel)==Result::recovery_required);
            CHECK(flash.completed_image()==authoritative);
            return refused;
        }
        if (hook==Hook::suspend_before) {
            CHECK(kind==Flash::Kind::erase);
            write_byte(flash,start,0xb0);
            CHECK(read_byte(flash,0x4000)==0xc0);
            CHECK(flash.prepare(op.token,sentinel)==Result::suspended);
            CHECK(flash.complete(op.token,Completion::durable)==Result::suspended);
            write_byte(flash,0x4000,0xff);
            uint8_t out=0x73;
            CHECK(flash.read(start,out)==Result::suspended && out==0x73);
            uint32_t other=start==0x4000 ? 0x6000:0x4000;
            CHECK(read_byte(flash,other)==authoritative[other]);
            CHECK(flash.completed_image()==authoritative);
            write_byte(flash,0x4000,0xd0);
            Flash::Operation resumed{};
            CHECK(flash.pending(resumed) && resumed.token==op.token);
            CHECK(read_byte(flash,0x4000)==0);
        }
        Flash::Image expected=authoritative;
        if (kind==Flash::Kind::erase) {
            CHECK(size==8192 && (start==0x4000 || start==0x6000));
            std::fill(expected.begin()+start,expected.begin()+start+8192,0xff);
        } else {
            CHECK(size==1 && start>=0x4000 && start<0x8000);
            expected[start]&=data;
        }
        Flash::Image candidate;
        CHECK(flash.prepare(op.token,candidate)==Result::ok); ++prepared;
        CHECK(candidate==expected); // Entire candidate, including complement.
        CHECK(flash.completed_image()==authoritative);
        CHECK(read_byte(flash,0x4000)==0);
        CHECK(flash.prepare(op.token,sentinel)==Result::busy);
        CHECK(sentinel==Flash::Image({0x1a,0x6c}));
        if (hook==Hook::suspend_after) {
            CHECK(kind==Flash::Kind::erase);
            write_byte(flash,start,0xb0);
            CHECK(read_byte(flash,0x4000)==0); // Execution already claimed.
        }
        if (hook==Hook::reset_after || hook==Hook::indeterminate) {
            if (hook==Hook::reset_after) flash.reset_pin();
            else CHECK(flash.complete(op.token,Completion::indeterminate)==Result::recovery_required);
            CHECK(flash.recovery_required());
            CHECK(flash.complete(op.token,Completion::durable)==Result::recovery_required);
            CHECK(flash.completed_image()==authoritative);
            return refused;
        }
        bool failed=fail_next; fail_next=false;
        // The only acknowledgment in this harness. No files were written; the
        // token/candidate checks prove this test assertion, NOT host durability.
        CHECK(flash.complete(op.token,failed ? Completion::failed : Completion::durable)==Result::ok);
        ++completed;
        if (!failed) authoritative.swap(expected);
        CHECK(flash.completed_image()[start]==authoritative[start]);
        CHECK(flash.complete(op.token,Completion::durable)==Result::stale);
        Flash::Operation none{}; CHECK(!flash.pending(none));
        CHECK(read_byte(flash,0x4000)==uint8_t(failed ? (kind==Flash::Kind::erase ? 0xa0:0x90):0x80));
        return 0;
    }
};
struct Command { uint32_t address; uint8_t byte; };
struct Adapter {
    Flash &flash; Executor &executor;
    std::vector<Command> commands;
    std::vector<uint32_t> polls;
    std::vector<unsigned> calls;
    size_t fail_program=std::numeric_limits<size_t>::max();
    size_t wrong_program=std::numeric_limits<size_t>::max();
    size_t program_attempts=0, nulls=0, erases=0;
    bool fail_erase=false, stall_next=false;
    bool stall_erase=false;
    size_t stall_program=std::numeric_limits<size_t>::max();
    explicit Adapter(Flash &f,Executor &e):flash(f),executor(e) {}
    void command(uint32_t a,uint8_t d) { commands.push_back({a,d}); write_byte(flash,a,d); }
    void reset_array() {
        commands.push_back({0x4000,0xff});
        Result result=flash.write(0x4000,0xff);
        // The ROM issues FF even on timeout. A busy chip ignores that CPU
        // write; the byte API reports busy, not a successful cancellation.
        CHECK(result==Result::ok || result==Result::busy);
    }
    uint8_t poll(uint32_t address) { polls.push_back(address); return read_byte(flash,address); }
    // R2 +444..504 polls A with ready80/error38. Imported Duration arithmetic
    // remains outside this test: only explicit scheduler stalls produce timeout.
    int wait(Flash::Kind kind,uint32_t address,uint32_t size,uint8_t data) {
        // One explicit synthetic scheduler turn, no real clock or ROM Duration
        // ABI claim. The chip must be busy before that turn and ready afterward.
        uint8_t status=poll(0x4000);
        Flash::Operation op{};
        if (flash.pending(op)) {
            CHECK(status==0);
            if (stall_next) {
                stall_next=false;
                CHECK(op.kind==kind && op.start==address && op.size==size);
                if (kind==Flash::Kind::program) CHECK(op.data==data);
                // Test scheduler budget only, not ROM Duration units or chip
                // latency. No executor turn is admitted in these seven polls.
                for (unsigned i=0;i!=7;++i) CHECK(poll(0x4000)==0);
                Flash::Operation still{};
                CHECK(flash.pending(still) && still.token==op.token);
                CHECK(flash.completed_image()==executor.authoritative);
                return -0x96f;
            }
            int result=executor.execute(kind,address,size,data);
            if (result) return result;
            status=poll(0x4000);
        } else {
            CHECK(kind==Flash::Kind::program && data==0xff);
            CHECK(status==0x80); ++nulls; ++null_writes;
        }
        CHECK(status&0x80);
        return status&0x38 ? -0x25c:0;
    }
    // R2 +540..5d0: reset at A after waiting, including error/timeout, then
    // verify every erased target byte only on success. FF is not cancellation.
    int erase(unsigned bank) {
        calls.push_back(10+bank); ++erases;
        uint32_t base=bank_address[bank];
        command(base,0x20); command(base,0xd0);
        executor.fail_next=fail_erase; stall_next=stall_erase;
        int result=wait(Flash::Kind::erase,base,8192,0);
        if (result==refused) return result;
        reset_array(); // Exact R2 scope, even when B is target.
        if (result) return result;
        for (size_t i=0;i!=8192;++i) { ++verified_bytes; if (read_byte(flash,base+i)!=0xff) return -0x54; }
        CHECK(flash.completed_image()==executor.authoritative);
        return 0;
    }
    // R2 +614..6e4 waits after EACH byte before admitting the next command;
    // one optimistic bank copy would miss both busy/status and partial failures.
    int program(unsigned bank,const Bank &shadow) {
        calls.push_back(20+bank);
        uint32_t base=bank_address[bank];
        for (size_t i=0;i!=8192;++i) {
            ++program_attempts;
            uint8_t byte=shadow[i];
            if (i==wrong_program) byte^=1; // Explicit bad-command control.
            command(base+i,0x40); command(base+i,byte);
            executor.fail_next=i==fail_program; stall_next=i==stall_program;
            int result=wait(Flash::Kind::program,base+i,1,byte);
            if (result==refused) return result;
            if (result) { reset_array(); return result; }
        }
        reset_array();
        for (size_t i=0;i!=8192;++i) { ++verified_bytes; if (read_byte(flash,base+i)!=shadow[i]) return -0x54; }
        CHECK(flash.completed_image()==executor.authoritative);
        ++full_flushes;
        return 0;
    }
};
static void dirty(Client &c) { c.write(7011,uint8_t(c.read(7011)^0x6d)); }
static void complement(const Flash::Image &old,const Flash::Image &now,unsigned target) {
    const size_t first=bank_address[target],last=first+8192;
    CHECK(std::equal(old.begin(),old.begin()+first,now.begin()));
    CHECK(std::equal(old.begin()+last,old.end(),now.begin()+last));
}
static void successful(unsigned active,uint32_t gen=29) {
    Banks banks={{synthetic(active ? 8:gen,1),synthetic(active ? gen:8,2)}};
    Flash::Image input=image_with(banks); Flash flash(input); Executor executor(flash,input);
    Banks loaded=load_banks(flash); CHECK(loaded==banks); Client client(loaded); Adapter io(flash,executor);
    CHECK(client.current==active);
    CHECK(client.flush(io)==0 && io.commands.empty() && executor.accepted==0);
    dirty(client); CHECK(flash.completed_image()==input);
    CHECK(client.flush(io)==0 && client.current==1-active && client.next==active);
    CHECK(io.calls==std::vector<unsigned>({10+1-active,20+1-active}));
    CHECK(io.program_attempts==8192 && io.erases==1 && io.nulls>0);
    size_t expected_nulls=std::count(client.shadow.begin(),client.shadow.end(),uint8_t(0xff));
    CHECK(io.nulls==expected_nulls && executor.accepted==1+8192-expected_nulls);
    CHECK(executor.accepted==executor.prepared && executor.prepared==executor.completed);
    // Exact client sequence: target setup/data pairs; all read-mode resets at A.
    uint32_t base=bank_address[1-active]; size_t cursor=0;
    CHECK(io.commands[cursor].address==base && io.commands[cursor++].byte==0x20);
    CHECK(io.commands[cursor].address==base && io.commands[cursor++].byte==0xd0);
    CHECK(io.commands[cursor].address==0x4000 && io.commands[cursor++].byte==0xff);
    for (size_t i=0;i!=8192;++i) {
        CHECK(io.commands[cursor].address==base+i && io.commands[cursor++].byte==0x40);
        CHECK(io.commands[cursor].address==base+i && io.commands[cursor++].byte==client.shadow[i]);
    }
    CHECK(io.commands[cursor].address==0x4000 && io.commands[cursor++].byte==0xff);
    CHECK(cursor==io.commands.size());
    CHECK(!io.polls.empty() && std::all_of(io.polls.begin(),io.polls.end(),[](uint32_t a){return a==0x4000;}));
    complement(input,flash.completed_image(),1-active);
    CHECK(std::equal(client.shadow.begin(),client.shadow.end(),flash.completed_image().begin()+base));
    Banks after=load_banks(flash); Client fresh(after);
    CHECK(fresh.current==(gen==0xffffffffu ? active:1-active));
    CHECK(be32(after[1-active],20)==uint32_t(gen+1));
    size_t count=io.commands.size(); CHECK(client.flush(io)==0 && io.commands.size()==count);
}
static void failures(unsigned active,bool erase_failure,size_t at,bool verify_error=false) {
    Banks banks={{synthetic(active ? 3:20,3),synthetic(active ? 20:3,4)}};
    auto input=image_with(banks); Flash flash(input); Executor executor(flash,input); Client client(banks); Adapter io(flash,executor);
    dirty(client);
    // Select a non-null data byte for an accepted-program failure. Null WRITE
    // cannot be turned into a fake failing operation by the scheduler.
    Bank intended=client.shadow; put32(intended,20,21); put32(intended,16,adler(intended));
    while (at<8192 && intended[at]==0xff) ++at;
    CHECK(at<8192);
    io.fail_erase=erase_failure;
    if (!erase_failure) { if (verify_error) io.wrong_program=at; else io.fail_program=at; }
    CHECK(client.flush(io)==(verify_error ? -0x54:-0x25c));
    CHECK(client.current==active && client.next==1-active && client.generation==21);
    CHECK(be32(client.shadow,20)==21 && be32(client.shadow,16)==adler(client.shadow));
    CHECK(io.calls==(erase_failure ? std::vector<unsigned>({10+1-active}):std::vector<unsigned>({10+1-active,20+1-active})));
    complement(input,flash.completed_image(),1-active);
    CHECK(flash.completed_image()==executor.authoritative);
    size_t old_calls=io.commands.size(); auto after=flash.completed_image();
    CHECK(client.flush(io)==0 && io.commands.size()==old_calls && flash.completed_image()==after);
    Banks reloaded=load_banks(flash); Client fresh(reloaded);
    CHECK(fresh.current==active && fresh.generation==20 && fresh.shadow==banks[active]);
    if (!verify_error) {
        // Error latches survive FF; only explicit clear removes them.
        write_byte(flash,0x4000,0x70);
        CHECK(read_byte(flash,0x4000)==(erase_failure ? 0xa0:0x90));
        write_byte(flash,0x4000,0xff);
        write_byte(flash,0x6000,0x70);
        CHECK(read_byte(flash,0x4000)==(erase_failure ? 0xa0:0x90));
        write_byte(flash,0x4000,0x50); CHECK(read_byte(flash,0x4000)==0x80);
    }
}
static void timeouts() {
    for (unsigned active=0;active!=2;++active)
    for (bool erase_timeout : {false,true}) {
        Banks banks={{synthetic(active ? 3:20,3),synthetic(active ? 20:3,4)}};
        auto input=image_with(banks); Flash flash(input); Executor executor(flash,input);
        Client client(banks); Adapter io(flash,executor); dirty(client);
        io.stall_erase=erase_timeout; io.stall_program=4097;
        Bank intended=client.shadow; put32(intended,20,21); put32(intended,16,adler(intended));
        while (intended[io.stall_program]==0xff) ++io.stall_program;
        CHECK(client.flush(io)==-0x96f && client.current==active && client.generation==21);
        Flash::Operation pending{}; CHECK(flash.pending(pending));
        CHECK(read_byte(flash,0x4000)==0); // Timeout's FF did not cancel.
        complement(input,flash.completed_image(),1-active);
        CHECK(flash.completed_image()==executor.authoritative);
        size_t n=io.commands.size();
        CHECK(client.flush(io)==0 && io.commands.size()==n && flash.pending(pending));
        // The test owns/fences the stalled executor. Reload after explicit
        // quarantine recovery is a virtual-policy control, not guest recovery.
        auto authority=executor.authoritative;
        flash.reset_pin(); CHECK(flash.recovery_required());
        CHECK(flash.recover(authority)==Result::ok);
        CHECK(flash.complete(pending.token,Completion::durable)==Result::stale);
        Banks after=load_banks(flash); Client fresh(after);
        CHECK(fresh.current==active && fresh.generation==20 && fresh.shadow==banks[active]);
    }
}
static void invalid_and_collision() {
    // Nonzero valid peer is a positive selection control beside the zero/invalid
    // ambiguity below: byte snapshots must still select B when A is invalid.
    for (unsigned invalid=0;invalid!=4;++invalid) {
        Banks banks={{synthetic(7,5),synthetic(8,6)}};
        if (invalid&1) banks[0][0]=0;
        if (invalid&2) banks[1][1]^=1;
        auto input=image_with(banks); Flash flash(input); Executor executor(flash,input);
        Banks observed=load_banks(flash); Client client(observed); Adapter io(flash,executor);
        unsigned expected=(invalid==0 || invalid==1) ? 1:0;
        CHECK(client.current==expected && client.shadow==banks[expected]);
        CHECK(client.flush(io)==0 && io.commands.empty() && flash.completed_image()==input);
    }
    for (unsigned invalid=0;invalid!=4;++invalid) {
        Banks banks={{synthetic(0,5),synthetic(0,6)}};
        if (invalid&1) banks[0][0]=0;
        if (invalid&2) banks[1][1]^=1;
        auto input=image_with(banks); Flash flash(input); Executor executor(flash,input);
        Banks observed=load_banks(flash); Client client(observed); Adapter io(flash,executor);
        CHECK(client.current==0 && client.shadow==banks[0] && client.generation==0);
        if (invalid==3) {
            dirty(client); CHECK(client.flush(io)==0);
            Banks reloaded=load_banks(flash);
            CHECK(reloaded[1][0]==banks[0][0] && reloaded[1][1]==banks[0][1]);
            CHECK(validate(reloaded[1])==0 && Client(reloaded).current==0);
            complement(input,flash.completed_image(),1);
        } else {
            CHECK(client.flush(io)==0 && io.commands.empty() && flash.completed_image()==input);
        }
    }
    Banks banks={{synthetic(11,7),synthetic(4,8)}};
    banks[0][100]=40; banks[0][101]=60; banks[0][102]=80; put32(banks[0],16,adler(banks[0]));
    auto input=image_with(banks); Flash flash(input); Executor executor(flash,input); Client client(banks); Adapter io(flash,executor);
    client.write(100,41); client.write(101,58); client.write(102,81);
    CHECK(adler(client.shadow)==be32(banks[0],16));
    CHECK(client.flush(io)==0 && io.commands.empty() && executor.accepted==0 && flash.completed_image()==input);
    client.write(0,0); client.write(1,0x82);
    CHECK(client.flush(io)==0 && io.commands.empty() && flash.completed_image()==input);
}
static void scheduling_controls() {
    for (Executor::Hook hook : {Executor::Hook::suspend_before,Executor::Hook::suspend_after,
                               Executor::Hook::reset_before,Executor::Hook::reset_after,Executor::Hook::indeterminate}) {
        Banks banks={{synthetic(14,9),synthetic(3,10)}};
        auto input=image_with(banks); Flash flash(input); Executor executor(flash,input); executor.hook=hook; Adapter io(flash,executor);
        if (hook==Executor::Hook::suspend_before || hook==Executor::Hook::suspend_after) {
            CHECK(io.erase(1)==0);
            CHECK(executor.accepted==1 && executor.completed==1);
            complement(input,flash.completed_image(),1);
            CHECK(flash.completed_image()==executor.authoritative);
            CHECK(std::all_of(flash.completed_image().begin()+0x6000,flash.completed_image().begin()+0x8000,[](uint8_t x){return x==0xff;}));
        } else {
            Client client(banks); dirty(client);
            CHECK(client.flush(io)==refused && client.current==0);
            CHECK(flash.recovery_required() && flash.completed_image()==input);
            uint8_t out=0x63; CHECK(flash.read(0x4000,out)==Result::recovery_required && out==0x63);
            CHECK(flash.write(0x4000,0xff)==Result::recovery_required);
            uint64_t stale=executor.last_token;
            CHECK(flash.recover(input)==Result::ok); // Explicitly fenced test owner.
            CHECK(flash.complete(stale,Completion::durable)==Result::stale);
            CHECK(Client(load_banks(flash)).current==0);
            executor.hook=Executor::Hook::none;
            CHECK(io.erase(1)==0 && executor.last_token>stale);
            complement(input,flash.completed_image(),1);
        }
    }
}
int main(int argc,char **argv) {
    const char *which=argc==2 ? argv[1]:"all";
    bool all=std::strcmp(which,"all")==0;
    bool success=all || std::strcmp(which,"success")==0;
    bool failure=all || std::strcmp(which,"failure")==0;
    bool invalid=all || std::strcmp(which,"invalid")==0;
    bool scheduler=all || std::strcmp(which,"scheduler")==0;
    if (argc>2 || !(success || failure || invalid || scheduler)) return 2;
    if (success) { successful(0); successful(1); successful(0,0xffffffffu); successful(1,0xffffffffu); }
    if (failure) for (unsigned active=0;active!=2;++active) {
        failures(active,true,0);
        for (size_t at : {size_t(0),size_t(4097),size_t(8191)}) failures(active,false,at);
        failures(active,false,123,true);
    }
    if (failure) timeouts();
    if (invalid) invalid_and_collision();
    if (scheduler) scheduling_controls();
    std::printf("Core99 client over Micron: %llu checks PASS; full_program_verify=%llu executor_visits=%llu null_writes=%llu verify_reads=%llu (synthetic executor only)\n",
                (unsigned long long)checks,(unsigned long long)full_flushes,(unsigned long long)executor_visits,(unsigned long long)null_writes,(unsigned long long)verified_bytes);
}
