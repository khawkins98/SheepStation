#include "../../src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h"
#include <assert.h>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
static uint64_t now_ns() {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static void pause_once() {std::this_thread::yield();}
static uint64_t fake_now;
static uint64_t fake_clock() {return fake_now++;}
static void fake_pause() {}
static std::string output;
static void out(const char *p) {output+=p;}
int main() {
    static NsContSnapshot snap={};static NsContinuation live={};
    std::atomic<bool> published(false),resume(false);
    std::thread cpu([&] {
        ns_cont_init(&live);
        live.n=1;live.window[0].n=1;live.window[0].event[0].answer_state=NS_CONT_PENDING;
        live.witness=42;live.arrivals=1;
        while(__atomic_load_n(&snap.state,__ATOMIC_ACQUIRE)!=1) std::this_thread::yield();
        ns_cont_snapshot_poll(&snap,&live,1,2,3,4);
        published.store(true,std::memory_order_release);
        while(!resume.load(std::memory_order_acquire)) std::this_thread::yield();
        live.witness=999;live.window[0].event[0].answer_state=NS_CONT_BRIDGE;
        ns_cont_snapshot_poll(&snap,&live,5,6,7,8); // READY must never be overwritten.
    });
    ns_cont_snapshot_request(&snap);
    assert(ns_cont_snapshot_wait(&snap,now_ns,pause_once,1000000000ULL));
    assert(snap.value.witness==42 && snap.extent==3);
    assert(snap.value.window[0].event[0].answer_state==NS_CONT_PENDING);
    resume.store(true,std::memory_order_release);cpu.join();
    assert(published.load() && snap.value.witness==42 && snap.extent==3);
    ns_cont_report_at(&snap.value,out,"CPU_SNAPSHOT");
    assert(output.find("end=CPU_SNAPSHOT")!=std::string::npos);
    assert(output.find("arrivals_end=CPU_SNAPSHOT")!=std::string::npos);
    assert(output.find("answers_end=CPU_SNAPSHOT")!=std::string::npos);
    assert(output.find("PROCESS_END")==std::string::npos);
    assert(output.find("answer_state=0")!=std::string::npos);
    // A requested but unserviced (or still copying) mailbox is not readable.
    static NsContSnapshot late={};ns_cont_snapshot_request(&late);
    assert(!ns_cont_snapshot_wait(&late,fake_clock,fake_pause,3));
    assert(!ns_cont_snapshot_ready(&late));
    // Late publication is harmless: the timed-out reporter has already refused.
    ns_cont_snapshot_poll(&late,&live,1,2,3,4);
    assert(ns_cont_snapshot_ready(&late));
    puts("vm-continuation-snapshot: PASS");
}
