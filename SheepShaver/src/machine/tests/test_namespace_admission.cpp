// Synthetic offline fixtures. C13/C14 live cache integration and C15/C16 retained
// guest fault/return cases are NOT certified by these immutable unit inputs.
#include "namespace_admission.h"
#include "ppc_memory_realm.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
using namespace newsheep::admission;
static unsigned checks, parity_cases, evaluated;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); std::abort(); } } while (0)

static AdmissionRequest base(bool arena=false, bool write=false)
{
    AdmissionRequest q={};
    q.representations_available=true; q.emulator_ready=true; q.family_v0227=true;
    q.opcode=write?0x7c4921ceu:0x7c4918ceu;
    q.realm.instruction_pc=arena?0x68061000u:(write?0x500f5108u:0x500f50f4u);
    q.realm.arena_context=arena; q.realm.ea=0x30000000u;
    q.realm.width=16; q.realm.atomic=true; q.realm.msr=0x10;
    q.realm.access=write?VM_DATA_WRITE:VM_DATA_READ;
    q.realm.mmio=MMIO_SPAN_ABSENT; q.realm.logical_ready=true;
    q.realm.arena_mmu32_available=true;
    q.realm.ram_base=0x10000000; q.realm.ram_size=0x10000000;
    q.realm.rom_base=0x50000000; q.realm.rom_size=0x00400000;
    q.realm.dr0_backing_valid=true;
    return q;
}
static AdmissionResult classified(const AdmissionRequest &q)
{
    const AdmissionRequest before=q;
    AdmissionResult r=classify(q);
    CHECK(std::memcmp(&before,&q,sizeof(q))==0);
    return r;
}
static void parity(const AdmissionRequest &q)
{
    const VmDataRealmResult expected=VmDataRealmClassify(q.realm);
    const AdmissionResult got=classified(q);
    CHECK(got.status==AdmissionStatus::PreservedDisposition);
    CHECK(got.disposition.kind==expected.kind);
    ++parity_cases;
}
static void classification()
{
    // Actual old classifier is the oracle for preserved paths, never a copied
    // test-side routing algorithm. Cross products contest precedence interactions.
    const uint32_t eas[]={0u,0x2ff0u,0x2fffu,0x3000u,0x68fefff0u,
        0x68ff4000u,0x68ff4fffu,0x68fffff0u,0x69000000u,0x00efffffu,
        0x00f00000u,0x0fbfffffu,0x0fc00000u,0x00381000u,0x00480fffu,
        0x00481000u,0x00484fffu,0x00485000u,0x30000000u};
    const uint32_t widths[]={1,2,4,16,32};
    for (unsigned hint=0;hint<2;++hint) for(unsigned wr=0;wr<2;++wr)
    for(unsigned dr=0;dr<2;++dr) for(unsigned mode=0;mode<3;++mode)
    for(unsigned treatment=0;treatment<8;++treatment)
    for(unsigned mmu=0;mmu<3;++mmu) for(uint32_t ea:eas) for(uint32_t width:widths) {
        AdmissionRequest q=base(true,wr);
        q.realm.ea=ea; q.realm.width=width; q.realm.atomic=width>8;
        q.realm.msr=dr?0x10:0; q.realm.dr1_bat_identity_span=hint;
        q.realm.arena_mmu32_available=mmu!=2; q.realm.arena_mmu32_enabled=mmu==1;
        q.realm.arena_walk_htab=treatment&1;
        q.realm.arena_walk_htab_packed=treatment&2;
        q.realm.arena_walk_htab_shadow=treatment&4;
        q.realm.shadow_active=mode!=0;
        q.realm.shadow={0x00381000u,0x00385000u,0x100000u,0x00485000u,
            mode==2?NS_VM_SHADOW_ACTIVE_SUBPAGE:NS_VM_SHADOW_ACTIVE_HOST_ALIAS,0,0x123400000000ULL};
        parity(q);
    }
    AdmissionRequest q=base(true);
    for(unsigned atomic=0;atomic<2;++atomic) for(unsigned hint=0;hint<2;++hint)
    for(unsigned wr=0;wr<2;++wr) for(unsigned mmio=0;mmio<2;++mmio) {
        q=base(true,wr); q.realm.atomic=atomic; q.realm.width=4;
        q.realm.mmio=mmio?MMIO_SPAN_INVALID:MMIO_SPAN_RESOLVED;
        q.realm.ea=0x68ff4000; q.realm.dr1_bat_identity_span=hint; parity(q);
    }
    // A nonzero RAM base must not inherit the measured base-0 packed-bank
    // policy.  Ordinary arena routing remains EMU-direct even with MMU32;
    // this fixture is deliberately outside #1685's validated geometry.
    q=base(true); q.realm.ea=0x00f00000;
    CHECK(classified(q).disposition.kind==VM_DATA_EMU_DIRECT);
    q.realm.arena_mmu32_enabled=true;
    CHECK(classified(q).disposition.kind==VM_DATA_EMU_DIRECT);
    // The logical route and its readiness precondition remain covered on the
    // sole measured base-0/256 MiB layout.
    q.realm.ram_base=0u;
    CHECK(classified(q).disposition.kind==VM_DATA_LOGICAL_DIRECT);
    q.realm.logical_ready=false; parity(q);
    CHECK(classified(q).disposition.kind==VM_DATA_FATAL);
    q.realm.logical_ready=true; q.realm.arena_mmu32_enabled=false;
    CHECK(classified(q).disposition.kind==VM_DATA_EMU_DIRECT);
    // Authenticated native exceptions, plus intentional ordinary-DR1 delta.
    for(unsigned wr=0;wr<2;++wr) for(unsigned hint=0;hint<2;++hint) {
        q=base(false,wr); q.realm.dr1_bat_identity_span=hint;
        for(uint32_t ea:{0u,0x2ff0u,0x68ff0000u,0x68fffff0u}) { q.realm.ea=ea; parity(q); }
        q.realm.ea=0x10001000; q.realm.msr=0; parity(q);
        q.realm.dr0_backing_valid=false; parity(q);
        for(unsigned shadow=1;shadow<=2;++shadow) {
            q=base(false,wr); q.realm.dr1_bat_identity_span=hint;
            q.realm.shadow_active=true;
            q.realm.shadow={0x00381000u,0x00385000u,0x100000u,0x00485000u,
                shadow==2?NS_VM_SHADOW_ACTIVE_SUBPAGE:NS_VM_SHADOW_ACTIVE_HOST_ALIAS,0,0x123400000000ULL};
            for(uint32_t ea:{0x00381000u,0x00480ff0u,0x00481000u}) { q.realm.ea=ea; parity(q); }
        }
        q=base(false,wr); q.realm.ea=0x10001000; q.realm.dr1_bat_identity_span=hint;
        CHECK(!NsPpcCanonicalDataAuthority(q.realm.instruction_pc,true,false,false));
        CHECK(classified(q).status==AdmissionStatus::ArchitecturalEvaluationRequired);
        q.realm.mmio=MMIO_SPAN_RESOLVED; parity(q);
        q.realm.mmio=MMIO_SPAN_INVALID; parity(q);
    }
    q=base(); q.family_v0227=false; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(); q.realm.instruction_pc=0x00123400; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(); q.realm.instruction_pc+=4; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(); q.opcode^=1; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(); q.realm.access=VM_DATA_WRITE; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(false,true); q.realm.access=VM_DATA_READ; CHECK(classified(q).status==AdmissionStatus::UnsupportedExecution);
    q=base(); q.realm.width=8; CHECK(classified(q).status==AdmissionStatus::UnsupportedSpan);
    q=base(); q.realm.ea++; CHECK(classified(q).status==AdmissionStatus::UnsupportedSpan);
    q=base(); q.realm.atomic=false; CHECK(classified(q).status==AdmissionStatus::UnsupportedSpan);
    q=base(); q.representations_available=false; CHECK(classified(q).status==AdmissionStatus::UnavailableContext);
    q=base(); q.realm.arena_context=true; CHECK(classified(q).status==AdmissionStatus::UnavailableContext);
    q=base(true); q.emulator_ready=false; CHECK(classified(q).status==AdmissionStatus::UnavailableContext);
    for(uint32_t width:{0u,33u}) { q=base(true); q.realm.width=width; CHECK(classified(q).status==AdmissionStatus::UnsupportedSpan); }
    q=base(true); q.realm.ea=0xfffffff0; q.realm.width=32;
    CHECK(classified(q).status==AdmissionStatus::UnsupportedSpan);
}

// Literal synthetic HTAB words. Setup computes addresses only; translation is
// exclusively the production walker via evaluate_span, not an oracle clone.
struct Memory {
    std::map<uint32_t,uint32_t> words;
    std::vector<uint32_t> reads;
    bool fail=false; uint32_t fail_address=0;
};
static bool read_word(void *opaque,uint32_t pa,uint32_t *out)
{
    Memory &m=*static_cast<Memory*>(opaque); m.reads.push_back(pa);
    if(m.fail && pa==m.fail_address) return false;
    auto it=m.words.find(pa); *out=it==m.words.end()?0:it->second; return true;
}
static uint32_t group(const paged_mmu_arch_state_t &s,uint32_t ea,bool secondary)
{
    // Fixture deliberately limits SDR1 to aligned 64-KiB tables (mask=0).
    CHECK((s.sdr1&0xffffu)==0);
    uint32_t h=(s.sr[ea>>28]&0xffffffu)^((ea>>12)&0xffffu);
    if(secondary) h=~h;
    return (s.sdr1&0xffff0000u)|((h&0x3ffu)<<6);
}
static uint32_t install(Memory &m,const paged_mmu_arch_state_t &s,uint32_t ea,
    uint32_t pa,unsigned pp=2,bool secondary=false,unsigned slot=0)
{
    uint32_t addr=group(s,ea,secondary)+slot*8;
    m.words[addr]=0x80000000u|((s.sr[ea>>28]&0xffffffu)<<7)|(secondary?0x40:0)|((ea>>22)&0x3f);
    m.words[addr+4]=(pa&0xfffff000u)|pp;
    return addr;
}
static SpanEvaluation eval(const paged_mmu_arch_state_t &s,Memory &m,uint32_t ea,
    uint32_t width=16,VmDataAccessKind access=VM_DATA_READ)
{
    const paged_mmu_arch_state_t before=s; const auto words=m.words;
    m.reads.clear(); SpanEvaluation r=evaluate_span(&s,ea,width,access,read_word,&m);
    CHECK(std::memcmp(&before,&s,sizeof(s))==0); CHECK(words==m.words);
    CHECK(r.attempted_reads==m.reads.size()); CHECK(r.attempted_reads<=34);
    ++evaluated; return r;
}
static void evaluation()
{
    paged_mmu_arch_state_t s={}; s.mapping_generation=7;
    Memory m; SpanEvaluation r;
    for(unsigned width=1;width<=32;++width) {
        r=eval(s,m,0x80001fffu,width);
        CHECK(r.status==EvaluationStatus::PermittedIdentity); CHECK(r.attempted_reads==0);
        CHECK(r.first_failure==0xff); CHECK(r.range_count==(width==1?1:2));
        CHECK(r.ranges[0].ea==0x80001fff && r.ranges[0].width==1);
        CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_RESOLVED_REAL);
        if(width>1) { CHECK(r.ranges[1].width==width-1); CHECK(r.ranges[1].walk.pa==0x80002000); }
    }
    for(uint32_t width:{0u,33u,0xffffffffu}) {
        r=eval(s,m,0x80000000,width); CHECK(r.status==EvaluationStatus::InvalidInput);
        CHECK(r.range_count==0 && r.first_failure==0xff && r.attempted_reads==0);
    }
    r=eval(s,m,0xfffffff0,32); CHECK(r.status==EvaluationStatus::InvalidInput && r.attempted_reads==0);
    r=eval(s,m,0xffffffff,1); CHECK(r.status==EvaluationStatus::PermittedIdentity);
    r=eval(s,m,0x80000000,16,static_cast<VmDataAccessKind>(9)); CHECK(r.status==EvaluationStatus::InvalidInput && r.attempted_reads==0);
    r=evaluate_span(nullptr,0,1,VM_DATA_READ,read_word,&m); CHECK(r.status==EvaluationStatus::InvalidInput && r.attempted_reads==0);
    // BAT privilege versus permission: matching protected BAT never falls
    // through to a writable PTE. A privilege-invalid BAT does.
    s.msr=0x10; s.sdr1=0x10000; s.sr[8]=1;
    const uint32_t ea=0x80001000;
    install(m,s,ea,0x5000);
    s.bat[8]=0x80000002; s.bat[9]=0x80000002;
    r=eval(s,m,ea,16,VM_DATA_WRITE); CHECK(r.status==EvaluationStatus::PermittedIdentity && r.attempted_reads==0);
    s.bat[9]=0x80000001;
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::PermittedIdentity);
    r=eval(s,m,ea,16,VM_DATA_WRITE); CHECK(r.status==EvaluationStatus::ArchitecturalFault);
    CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_PROTECTION && r.attempted_reads==0 && r.first_failure==0);
    s.msr|=0x4000;
    r=eval(s,m,ea,16,VM_DATA_WRITE); CHECK(r.status==EvaluationStatus::PermittedTranslation && r.attempted_reads==2);
    CHECK(r.ranges[0].walk.pa==0x5000);
    s.bat[10]=0x80000001; s.bat[11]=0x90000002;
    r=eval(s,m,ea,16,VM_DATA_WRITE); CHECK(r.ranges[0].walk.bat_pair==1 && r.ranges[0].walk.pa==0x90001000 && r.attempted_reads==0);
    std::memset(s.bat,0,sizeof(s.bat));
    static const bool permission[2][4][2]={{{1,1},{1,1},{1,1},{1,0}},{{0,0},{1,0},{1,1},{1,0}}};
    for(unsigned problem=0;problem<2;++problem) for(unsigned key=0;key<2;++key)
    for(unsigned pp=0;pp<4;++pp) for(unsigned wr=0;wr<2;++wr)
    for(unsigned secondary=0;secondary<2;++secondary) {
        s.msr=0x10|(problem?0x4000:0); s.sr[8]=1|(key<<(problem?29:30));
        m.words.clear(); uint32_t addr=install(m,s,ea,0x7000,pp,secondary,7);
        r=eval(s,m,ea,16,wr?VM_DATA_WRITE:VM_DATA_READ);
        CHECK(r.status==(permission[key][pp][wr]?EvaluationStatus::PermittedTranslation:EvaluationStatus::ArchitecturalFault));
        CHECK(r.ranges[0].walk.pte0_address==addr && r.ranges[0].walk.pte1_address==addr+4);
        CHECK(r.ranges[0].walk.pte_secondary==bool(secondary));
        CHECK(r.ranges[0].walk.selected_key==key && r.ranges[0].walk.pp==pp);
        CHECK(r.attempted_reads==(secondary?17u:9u));
        CHECK(r.first_failure==(permission[key][pp][wr]?0xff:0));
    }
    // PTE identity is still a typed translation with outstanding R/C work,
    // not a direct-access certificate. The read-only evaluator must leave both
    // initially clear bits untouched for READ and WRITE alike.
    s.msr=0x10; s.sr[8]=1;
    for(unsigned wr=0;wr<2;++wr) {
        m.words.clear(); const uint32_t identity=install(m,s,ea,ea,2);
        const uint32_t pte0=m.words.at(identity), pte1=m.words.at(identity+4);
        CHECK((pte1&0x180u)==0);
        r=eval(s,m,ea,16,wr?VM_DATA_WRITE:VM_DATA_READ);
        CHECK(r.status==EvaluationStatus::PermittedIdentity);
        CHECK(r.range_count==1 && r.first_failure==0xff);
        CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_RESOLVED_PTE);
        CHECK(r.ranges[0].walk.pa==ea);
        CHECK(r.ranges[0].walk.pte0==pte0 && r.ranges[0].walk.pte1==pte1);
        CHECK(r.attempted_reads==2 && m.reads.size()==2);
        CHECK(m.reads[0]==identity && m.reads[1]==identity+4);
        CHECK(m.words.at(identity)==pte0 && m.words.at(identity+4)==pte1);
    }
    s.msr=0x10; s.sr[8]=1; m.words.clear();
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ArchitecturalFault && r.attempted_reads==16);
    CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_TRANSLATION_MISS);
    m.fail=true; m.fail_address=group(s,ea,false);
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ReaderFailure && r.attempted_reads==1);
    uint32_t addr=install(m,s,ea,0x7000); m.fail_address=addr+4;
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ReaderFailure && r.attempted_reads==2);
    m.fail=false;
    r=evaluate_span(&s,ea,16,VM_DATA_READ,nullptr,nullptr);
    CHECK(r.status==EvaluationStatus::ReaderFailure && r.attempted_reads==0);
    s.sr[8]|=0x80000000;
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ArchitecturalFault && r.attempted_reads==0);
    CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_DIRECT_STORE);
    s.sr[8]=1;
    // Each exact subrange retains its own noncontiguous PA and failure status.
    m.words.clear(); install(m,s,0x80001000,0xa000); uint32_t second=install(m,s,0x80002000,0xf000);
    r=eval(s,m,0x80001ff0,32,VM_DATA_WRITE);
    CHECK(r.status==EvaluationStatus::PermittedTranslation && r.range_count==2 && r.first_failure==0xff && r.attempted_reads==4);
    CHECK(r.ranges[0].ea==0x80001ff0 && r.ranges[0].width==16 && r.ranges[0].walk.pa==0xaff0);
    CHECK(r.ranges[1].ea==0x80002000 && r.ranges[1].width==16 && r.ranges[1].walk.pa==0xf000);
    m.words[second+4]=0xf003;
    r=eval(s,m,0x80001ff0,32,VM_DATA_WRITE); CHECK(r.status==EvaluationStatus::ArchitecturalFault && r.first_failure==1 && r.range_count==2 && r.attempted_reads==4);
    CHECK(r.ranges[0].walk.status==PAGED_MMU_DATA_RESOLVED_PTE && r.ranges[1].walk.status==PAGED_MMU_DATA_PROTECTION);
    m.fail=true; m.fail_address=second;
    r=eval(s,m,0x80001ff0,32); CHECK(r.status==EvaluationStatus::ReaderFailure && r.first_failure==1 && r.attempted_reads==3);
    m.fail_address=second+4; r=eval(s,m,0x80001ff0,32); CHECK(r.status==EvaluationStatus::ReaderFailure && r.first_failure==1 && r.attempted_reads==4);
    m.fail=false; m.words.erase(second); m.words.erase(second+4);
    r=eval(s,m,0x80001ff0,32); CHECK(r.status==EvaluationStatus::ArchitecturalFault && r.first_failure==1 && r.attempted_reads==18);
    // Maximum present traversal: slot7 secondary for both pages => 34 reads.
    m.words.clear(); install(m,s,0x80001000,0xa000,2,true,7); install(m,s,0x80002000,0xf000,2,true,7);
    r=eval(s,m,0x80001ff0,32); CHECK(r.status==EvaluationStatus::PermittedTranslation && r.attempted_reads==34);
    // Fresh evaluation must see changed PTE bytes with identical generation,
    // and independently supplied changed SR/SDR1/MSR/BAT snapshots.
    m.words.clear(); addr=install(m,s,ea,0x7000);
    r=eval(s,m,ea); CHECK(r.ranges[0].walk.pa==0x7000);
    m.words[addr+4]=0x9002; r=eval(s,m,ea); CHECK(r.ranges[0].walk.pa==0x9000 && s.mapping_generation==7);
    s.sr[8]=2; r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ArchitecturalFault);
    install(m,s,ea,0xb000); r=eval(s,m,ea); CHECK(r.ranges[0].walk.pa==0xb000);
    s.sdr1=0x20000; r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::ArchitecturalFault);
    install(m,s,ea,0xd000); r=eval(s,m,ea); CHECK(r.ranges[0].walk.pa==0xd000);
    s.msr=0; r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::PermittedIdentity && r.attempted_reads==0);
    s.msr=0x10; s.bat[8]=0x80000002; s.bat[9]=0x80000002;
    r=eval(s,m,ea); CHECK(r.status==EvaluationStatus::PermittedIdentity && r.attempted_reads==0);
}
int main()
{
    classification(); evaluation();
    std::printf("test_namespace_admission: PASS checks=%u parity_cases=%u evaluations=%u\n",checks,parity_cases,evaluated);
    std::puts("PUBLIC 64-read exhaustion UNEXERCISED: current maximum is 34; private limiter tested separately. Live cache/fault-return/boot UNEXERCISED.");
}
