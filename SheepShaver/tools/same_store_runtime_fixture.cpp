/* Actual observer/evaluator/physical receipts, with a supplied host CPU provider.
 * This does not qualify the production CPU provider or emitted native bracket. */
#include "ns_m18_same_store_observer.h"
#include "guest_data_mmu_live.hpp"
#include "paged_mmu_live.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace ns_same_store;
using namespace newsheep::nkdr::internal;
static unsigned checks;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); std::abort(); } ++checks; } while (0)
static GuestDataMmuCpuSnapshot cpu;
static bool available;
static int registers;
alignas(8) static unsigned char physical[0x10000], distinct[0x10000];
alignas(8) static unsigned char rom[0x1000];
extern "C" { uint64_t ns_m18_natmem_emu_base = 1; }
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out) {
    if (!available || !out) return false;
    *out=cpu; return true;
}
bool guest_data_mmu_live_matches_registers(const void *r, uintptr_t owner, uint64_t scope) {
    return available && r==&registers && owner==cpu.owner_cookie && scope==cpu.scope_serial;
}
}}}
static void store(unsigned char *p, uint32_t v) {
    p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v;
}
static std::map<std::string,std::string> formatted(const Record &r) {
    char buffer[4096]; auto n=format_record(buffer,sizeof buffer,r); CHECK(n>0 && n<sizeof buffer);
    std::string line(buffer,n); CHECK(line.back()=='\n'); CHECK(line.find('\n')==n-1);
    std::istringstream stream(line); std::string token; stream>>token; CHECK(token=="ROUTINGv1");
    std::map<std::string,std::string> fields;
    while(stream>>token) {
        auto eq=token.find('='); CHECK(eq!=std::string::npos && eq>0 && eq+1<token.size());
        CHECK(fields.emplace(token.substr(0,eq),token.substr(eq+1)).second);
    }
    for(unsigned i=0;i<16;++i) { CHECK(fields.count("sr"+std::to_string(i))); CHECK(fields.count("bat"+std::to_string(i))); }
    for(unsigned i=0;i<4;++i) { CHECK(fields.count("before"+std::to_string(i))); CHECK(fields.count("after"+std::to_string(i))); }
    CHECK(fields.count("scope_serial")); CHECK(fields["observation_scope"]=="natural-word-lane");
    CHECK(fields["direct_ram_execution"]=="unproven");
    std::vector<char> exact(n+2,'!'); CHECK(format_record(exact.data()+1,n,r)==n);
    CHECK(exact.front()=='!' && exact.back()=='!'); CHECK(std::string(exact.data()+1,n)==line);
    std::vector<char> shortbuf(n+1,'!'); CHECK(format_record(shortbuf.data()+1,n-1,r)==0);
    CHECK(shortbuf.front()=='!' && shortbuf.back()=='!');
    char sentinel='!'; CHECK(format_record(&sentinel,0,r)==0);CHECK(sentinel=='!');
    return fields;
}
static Input reset() {
    guest_data_mmu_live_reset_geometry(); pml_live_reset();
    cpu=GuestDataMmuCpuSnapshot(); cpu.owner_cookie=0x1234; cpu.scope_serial=7;
    pml_live_notify_msr(0); // Runtime fixture supplies matching, initialized PML context.
    available=true; ns_m18_natmem_emu_base=1;
    std::memset(physical,0,sizeof physical); std::memset(distinct,0,sizeof distinct);
    for (unsigned i=0;i<4;++i) store(physical+0xf20+4*i,0x100+i);
    GuestDataMmuPhysicalGeometry geometry;
    geometry.ram_count=1;
    geometry.ram[0]=GuestDataMmuPhysicalExtent(0,sizeof physical,reinterpret_cast<uintptr_t>(physical));
    geometry.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof rom,reinterpret_cast<uintptr_t>(rom));
    CHECK(guest_data_mmu_live_register_geometry(geometry));
    Input in={}; in.registers=&registers; in.site=17; in.destination=reinterpret_cast<uintptr_t>(physical+0xf20);
    in.generation=4; in.sequence=1; in.pc=0x68061474; in.opcode=0x90910000;
    in.ea=0xf20; in.value=0xdeadbeef; return in;
}
int main() {
    for (unsigned missing=0;missing<2;++missing) {
        Input in=reset(); Record r={};
        if (missing) in.registers=nullptr; else available=false;
        auto reads=guest_data_mmu_live_span_query_count(); begin(r,in);
        CHECK(r.failures&Failure::Owner); CHECK(!r.policy_attempted); CHECK(!r.walk_attempted);
        CHECK(!r.before_mask); finish(r,in); CHECK(r.stage==Stage::Incomplete);
        CHECK(!r.after_mask); CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    for (unsigned separate=0;separate<2;++separate) {
        Input in=reset();
        if (separate) in.destination=reinterpret_cast<uintptr_t>(distinct+0xf20);
        Record r={}; begin(r,in);
        CHECK(r.stage==Stage::Pending); CHECK(r.failures==0); CHECK(r.before_mask==15);
        CHECK(r.walk.status==newsheep::admission::EvaluationStatus::PermittedIdentity);
        for (unsigned i=0;i<4;++i) CHECK(r.before[i]==0x100+i);
        store(reinterpret_cast<unsigned char *>(in.destination),in.value);
        finish(r,in); CHECK(r.stage==Stage::Complete); CHECK(r.after_mask==15);
        CHECK(r.after[0]==(separate?0x100:in.value));
        for (unsigned i=1;i<4;++i) CHECK(r.after[i]==0x100+i);
    }
    // Every identity-bearing pair field is independently adversarial.
    for (unsigned field=0;field<10;++field) {
        Input in=reset(); Record r={}; begin(r,in); Input changed=in;
        switch(field) {
        case 0: changed.registers=nullptr; break;
        case 1: ++changed.site; break; case 2: ++changed.destination; break;
        case 3: ++changed.generation; break; case 4: ++changed.sequence; break;
        case 5: ++changed.pc; break; case 6: ++changed.opcode; break;
        case 7: ++changed.ea; break; case 8: ++changed.value; break;
        case 9: ++changed.lane; break;
        }
        auto reads=guest_data_mmu_live_span_query_count();
        finish(r,changed); CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::Pair);
        CHECK(r.after_mask==0); CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    for (unsigned drift=0;drift<3;++drift) {
        Input in=reset(); Record r={}; begin(r,in);
        if (drift==0) available=false;
        if (drift==1) ++cpu.owner_cookie;
        if (drift==2) ++cpu.scope_serial;
        auto reads=guest_data_mmu_live_span_query_count(); finish(r,in);
        CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::State);
        CHECK(r.after_mask==0); CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    {
        Input in=reset(); Record r={}; begin(r,in);
        guest_data_mmu_live_reset_geometry(); finish(r,in);
        CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::PhysicalAfter); CHECK(!r.after_mask);
    }
    {
        Input in=reset(); Record r={};
        auto reads=guest_data_mmu_live_span_query_count(); finish(r,in);
        CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::Pair);
        CHECK(!r.after_mask); CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    {
        Input in=reset(); Record r={}; begin(r,in); finish(r,in);
        auto reads=guest_data_mmu_live_span_query_count(); finish(r,in);
        CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::Pair);
        CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    // Actual architectural WRITE results, not substituted walker answers.
    for (unsigned mode=0;mode<3;++mode) {
        Input in=reset(); Record r={};
        cpu.state.msr=0x10; pml_live_notify_msr(cpu.state.msr);
        if (mode==0) { // DBAT: VA zero -> PA 0x20000, writable; physical F20 remains independent.
            cpu.state.bat[8]=2; cpu.state.bat[9]=0x20002;
            pml_live_notify_bat(536,cpu.state.bat[8]); pml_live_notify_bat(537,cpu.state.bat[9]);
        } else if (mode==1) { // Direct-store segment: architectural unsupported access/fault.
            cpu.state.sr[0]=0x80000000; pml_live_notify_sr(0,cpu.state.sr[0]);
        } else { // HTAB reader outside the independently registered physical extents.
            cpu.state.sdr1=0x01000000; pml_live_notify_sdr1(cpu.state.sdr1);
        }
        begin(r,in); CHECK(r.walk_attempted);
        const auto wanted=mode==0?newsheep::admission::EvaluationStatus::PermittedTranslation:
            mode==1?newsheep::admission::EvaluationStatus::ArchitecturalFault:
                    newsheep::admission::EvaluationStatus::ReaderFailure;
        CHECK(r.walk.status==wanted);
        if (mode==0) CHECK(r.walk.ranges[0].walk.pa==0x20f20);
        finish(r,in);
        CHECK(r.stage==(mode==2?Stage::Incomplete:Stage::Complete));
        if (mode==2) CHECK(r.failures&Failure::WalkUnavailable);
    }
    for (unsigned mode=0;mode<4;++mode) {
        Input in=reset(); Record r={};
        cpu.state.msr=0x10; pml_live_notify_msr(0x10);
        cpu.state.sr[0]=1|(mode==2?0x40000000u:0u); pml_live_notify_sr(0,cpu.state.sr[0]);
        // VSID1/page0/SDR1=0 -> primary PTEG0x40; PP2 writable, PP0+Ks protection.
        if (mode!=1) { store(physical+0x40,0x80000080); store(physical+0x44,0x20000|(mode==2?0:2)); }
        if (mode==3) ++cpu.state.sdr1; // Available CPU/PML contradiction.
        unsigned char saved[sizeof physical]; std::memcpy(saved,physical,sizeof saved);
        auto original_cpu=cpu; begin(r,in); CHECK(r.walk_attempted);
        const auto expected=mode==0?newsheep::admission::EvaluationStatus::PermittedTranslation:
            mode==3?newsheep::admission::EvaluationStatus::InvalidInput:
                    newsheep::admission::EvaluationStatus::ArchitecturalFault;
        CHECK(r.walk.status==expected);
        if (mode==1) CHECK(r.walk.ranges[0].walk.status==PAGED_MMU_DATA_TRANSLATION_MISS);
        if (mode==2) CHECK(r.walk.ranges[0].walk.status==PAGED_MMU_DATA_PROTECTION);
        auto fields=formatted(r);
        if(mode==0) CHECK(fields["pa0_valid"]=="0x0000000000000001" && fields.count("pa0"));
        else { CHECK(!fields.count("pa0")); CHECK(!fields.count("pa1")); }
        if (mode==0) CHECK(r.walk.ranges[0].walk.pa==0x20f20);
        finish(r,in); CHECK(r.stage==(mode==3?Stage::Incomplete:Stage::Complete));
        CHECK(std::memcmp(saved,physical,sizeof saved)==0); // Including PTE R/C: observer is not a transaction.
        CHECK(std::memcmp(&cpu,&original_cpu,sizeof cpu)==0);
    }
    {
        Input in=reset(); Record r={}; begin(r,in);
        ++cpu.state.sr[0]; pml_live_notify_sr(0,cpu.state.sr[0]);
        auto reads=guest_data_mmu_live_span_query_count(); finish(r,in);
        CHECK(r.stage==Stage::Incomplete); CHECK(r.failures&Failure::State);
        CHECK(!r.after_mask); CHECK(guest_data_mmu_live_span_query_count()==reads);
    }
    {
        Input in=reset(); Record r={}; available=false; begin(r,in); finish(r,in);
        char text[4097]={}; auto n=format_record(text,4096,r);
        CHECK(n>0 && n<4096); CHECK(text[n-1]=='\n');
        CHECK(std::strstr(text,"policy_attempted=0x0000000000000000"));
        CHECK(std::strstr(text,"walk_attempted=0x0000000000000000"));
        CHECK(std::strstr(text,"bracket_site=0x0000000000000011"));
        CHECK(std::strstr(text,"observation_scope=natural-word-lane"));
        CHECK(std::strstr(text,"direct_ram_execution=unproven"));
        CHECK(std::strstr(text,"host=0x"));
        char tiny[3]={'a','b','c'}; CHECK(format_record(tiny,1,r)==0); CHECK(tiny[1]=='b' && tiny[2]=='c');
        CHECK(format_record(nullptr,0,r)==0);
        auto fields=formatted(r); CHECK(!fields.count("pa0") && !fields.count("pa1"));
        CHECK(fields["walk_attempted"]=="0x0000000000000000");
        Record pending={}; pending.input=in; pending.stage=Stage::Pending;
        auto pending_fields=formatted(pending);
        CHECK(!pending_fields.count("pa0") && !pending_fields.count("pa1"));
        CHECK(pending_fields["walk_attempted"]=="0x0000000000000000");
        // Formatter-only adversarial inputs: PA zero is valid with a resolved
        // status, never because a failed/default range happened to contain zero.
        Record zero={}; zero.walk_attempted=true; zero.walk.range_count=1;
        zero.walk.ranges[0].walk.status=PAGED_MMU_DATA_RESOLVED_REAL;
        auto zero_fields=formatted(zero);
        CHECK(zero_fields["pa0_valid"]=="0x0000000000000001");
        CHECK(zero_fields["pa0"]=="0x0000000000000000");
        zero.walk.ranges[0].walk.status=PAGED_MMU_DATA_BACKEND_FAILURE;
        auto unavailable_fields=formatted(zero);
        CHECK(unavailable_fields["pa0_valid"]=="0x0000000000000000");
        CHECK(!unavailable_fields.count("pa0"));
    }
    guest_data_mmu_live_reset_geometry();
    std::printf("PASS %u host observer checks; supplied CPU provider, actual live evaluator/physical receipts\n",checks);
}
