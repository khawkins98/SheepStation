// Real program recorder dependency for the extracted production TLS scope.
// Inactive recorders must survive a scope change; armed ones must close.
#include "wp4_program_witness.h"
namespace wp4_program_witness {
std::atomic<bool> active{false};
std::atomic<bool> enabled{false};
static Core fixture_program_core;
Core &core() { return fixture_program_core; }
static std::string fixture_program_output;
static bool fixture_program_sink(void *,const char *data,size_t size) {
    fixture_program_output.append(data,size);return true;
}
}
extern "C" void ns_dispatch_observe_arm(uint64_t bits) {
    CHECK(bits==NS_DOBS_WP4_PROGRAM && wp4_program_witness::active.load());
}
static void check_program_scope_dependency(void (*advance)()) {
    using namespace wp4_program_witness;
    CHECK(core().configure("0123456789abcdef",true,false,true,fixture_program_sink,nullptr));
    CHECK(!active.load());advance();
    CHECK(!strcmp(core().status,"waiting-cause"));
    Snapshot snapshot{};snapshot.pc=0x400c;snapshot.r5=0x01234567;
    snapshot.r6=0x89abcdef;snapshot.r7=0x6a17;
    core().begin(snapshot,{1,2,3,1},0,0,true);CHECK(active.load());
    advance();CHECK(!active.load());CHECK(!strcmp(core().status,"unmeasured"));
    CHECK(fixture_program_output.find("reason=execution-scope-change")!=std::string::npos);
    fprintf(stderr,"PROGRAM-SCOPE-CONTROL inactive=preserved active=closed recorder=production\n");
}
