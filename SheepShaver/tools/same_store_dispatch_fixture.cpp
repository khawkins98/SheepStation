/* Actual trace dispatcher; explicitly supplied begin/finish/formatter callbacks.
 * Complements, never substitutes for, actual-runtime and native emitter tests. */
#include "cpu/jit/aarch64/arena_tracedb.h"
uint32_t RAMBase=0;
static unsigned checks, begins, finishes, formats;
static bool interrupt_begin;
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); abort(); } ++checks; } while(0)
namespace ns_same_store {
void begin(Record &r,const Input &in) {
    ++begins; r={}; r.input=in; r.stage=Stage::Pending;
    // Deliberately poison mutable payload while a synthetic fatal drain runs.
    r.policy_attempted=true; r.walk_attempted=true; r.before_mask=15; r.before[0]=0xdeadbeef;
    if(interrupt_begin) { int fd=open("/dev/null",O_WRONLY); CHECK(fd>=0); arena_routing_drain(fd); close(fd); }
}
void finish(Record &r,const Input &) { ++finishes; r.stage=Stage::Complete; }
size_t format_record(char *out,size_t cap,const Record &r) {
    ++formats;
    if(interrupt_begin) {
        CHECK(r.stage==Stage::Pending); CHECK(!r.policy_attempted); CHECK(!r.walk_attempted);
        CHECK(!r.before_mask && !r.after_mask); CHECK(!r.before[0]);
        CHECK(r.input.site==s_routing_pending_identity.site);
    }
    CHECK(cap>=2); out[0]='X';out[1]='\n';return 2;
}
}
static uint32_t ring[32];
static ns_same_store::Record records[4];
static const uint64_t pcop=UINT64_C(0x6806147490910000);
static void reset() {
    memset(ring,0,sizeof ring); for(auto &r:records) r={};
    g_arena_ring=ring;g_arena_head=0;g_arena_cap=4;s_arena_generation=7;
    s_routing_records=records;s_routing_count=0;s_routing_pending_live=0;
    s_routing_orphans=0;s_routing_output_failed=0;begins=finishes=formats=0;interrupt_begin=false;
}
static void before(uint64_t site=1) { arena_routing_before(nullptr,0x1230,0xf20,0x78563412,pcop,site,0); }
static void after(uint64_t site=1) { arena_routing_after(nullptr,0x1230,0xf20,0x78563412,pcop,site,0); }
int main() {
    reset();before();before(2);after(2);
    CHECK(begins==1 && finishes==0);CHECK(s_routing_pending_live);CHECK(s_routing_pending_identity.site==1);
    CHECK(!s_routing_count);CHECK(!ring[5] && !ring[6] && !ring[7]);CHECK(s_routing_orphans==1);
    after();CHECK(finishes==1 && s_routing_count==1 && !s_routing_pending_live);
    CHECK(ring[5]==0x90910000 && ring[6]==0x1230 && ring[7]==0);
    // Fatal interruption after completed sidecar publication, before pending clear.
    s_routing_pending_live=1; formats=0;
    int published_fd=open("/dev/null",O_WRONLY); CHECK(published_fd>=0);
    arena_routing_drain(published_fd);close(published_fd);
    CHECK(formats==1); // One identity, not complete plus contradictory pending duplicate.
    CHECK(g_arena_head==0); // Sidecar completion does not forge legacy ST head publication.
    for(unsigned change=0;change<2;++change) {
        reset();before();if(change) ++s_arena_generation;else ++g_arena_head;
        after();CHECK(!finishes && !s_routing_count && s_routing_pending_live);
        for(auto word:ring) CHECK(word==0);
    }
    reset();interrupt_begin=true;before();CHECK(formats==1);CHECK(s_routing_pending_live);
    CHECK(!s_routing_count && !finishes);
    reset();g_arena_head=g_arena_cap;before();CHECK(!begins && !s_routing_pending_live);
    reset();s_routing_count=g_arena_cap;int fd=open("/dev/null",O_WRONLY);CHECK(fd>=0);
    arena_routing_drain(fd);close(fd);CHECK(formats==g_arena_cap);
    CHECK(!arena_routing_write(-1,"x",1));CHECK(s_routing_output_failed);
    // Dispatcher rejects partial spans and byte-half callbacks have no word bracket.
    CHECK(arena_routing_match(0xf2c));CHECK(!arena_routing_match(0xf2d));
    CHECK(arena_routing_match(0x68fecf2c));CHECK(!arena_routing_match(0x68fecf2d));
    printf("PASS %u dispatcher checks; supplied runtime callbacks, no native execution\n",checks);
}
