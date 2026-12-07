#include "vm_execution_map.h"
#include "vm_caller_continuation.h"
#include <assert.h>
#include <atomic>
#include <chrono>
#include <pthread.h>
#include <string>
#include <thread>
#include <stdlib.h>
#include <time.h>
static std::string output;
static uint64_t test_ns;
static int clock_bad;
static int map_clock(clockid_t,struct timespec *t) {
    if(clock_bad)return -1;t->tv_sec=test_ns/1000000000;t->tv_nsec=test_ns%1000000000;return 0;
}
static uint64_t ns_vm_cont_now_ns() {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static void ns_vm_cont_pause() {std::this_thread::sleep_for(std::chrono::milliseconds(1));}
static void ns_vm_cont_out(const char *s) {output+=s;}
static int no_exit(void (*)(void)) {return 0;}
static size_t test_write(const void *p,size_t a,size_t n,FILE *) {output.append((const char *)p,a*n);return n;}
static int s_vm_cont_state=1;
static NsContinuation s_vm_cont;
static uint64_t ns_m18_natmem_emu_base=1;
static unsigned char ram[0x20000];
static bool ns_boot3_tx_ram(uint32_t ea,uint32_t n) {return ea>=0x1000 && (uint64_t)ea+n<=sizeof(ram);}
static unsigned read_calls;
static uint32_t ns_boot3_tx_be32(uint32_t ea) {++read_calls;return (uint32_t)ram[ea]<<24|(uint32_t)ram[ea+1]<<16|(uint32_t)ram[ea+2]<<8|ram[ea+3];}
#define clock_gettime map_clock
#define atexit no_exit
#define fwrite test_write
/* ACTUAL_BINDING */
#undef fwrite
#undef atexit
#undef clock_gettime
static void reset() {
    s_vm_exec_state=-1;s_vm_exec_owner_ready=0;s_vm_exec_snapshot.state=0;
    s_vm_cont_state=1;ns_cont_init(&s_vm_cont);output.clear();test_ns=1000000000;clock_bad=0;
    setenv("NS_VM_EXECUTION_MAP","1",1);ns_vm_exec_arm();assert(s_vm_exec_state==1);
}
static NsContEvent event() {
    NsContEvent e={};e.sel=3;e.a0=0xfffc;e.a0_ok=e.caller_ok=e.bytes_ok=e.owner_ok=1;
    e.base=0x10000;e.extent=0x6b82;e.prefix=0xd5e69250;e.caller=e.base+0x1196;
    e.words[0]=0xfff4206c;e.words[1]=0x00044e90;e.words[2]=0x4a00584f;e.words[3]=0x670a206e;return e;
}
static void arrive() {NsContEvent e=event();ns_vm_exec_arrival(&e,1);ns_cont_arrival(&s_vm_cont,e,1);}
static void anchor() {arrive();ns_vm_exec_return(0);assert(s_vm_exec.map.started);}
static void observe(unsigned lane,uint32_t pc,unsigned n) {for(unsigned i=0;i<n;++i)ns_vm_exec_observe(lane,pc);}
int main() {
    unsetenv("NS_VM_EXECUTION_MAP");ns_vm_exec_arm();assert(s_vm_exec_state==0 && output.empty());
    s_vm_exec_state=-1;setenv("NS_VM_EXECUTION_MAP","1",1);s_vm_cont_state=0;ns_vm_exec_arm();
    assert(s_vm_exec_state==0 && output.find("UNARMABLE")!=std::string::npos);
    reset();arrive();assert(!s_vm_exec.map.started);ns_vm_exec_foreign();ns_vm_exec_return(0);assert(!s_vm_exec.map.started);
    reset();NsContEvent bad=event();bad.words[0]^=1;ns_vm_exec_arrival(&bad,1);ns_vm_exec_return(0);assert(!s_vm_exec.map.started && s_vm_exec.refused==1);
    reset();arrive();clock_bad=1;ns_vm_exec_return(0);assert(!s_vm_exec.map.started && s_vm_exec.clock_failures==1);
    reset();anchor();ram[0x1000-8+8]=0x12;
    observe(NS_EXEC_PPC_CALLBACK,0x50000000,1);observe(NS_EXEC_DR68K_RAW,0x1008,1);
    assert(s_vm_exec.map.bin[0][0].bytes_unknown==1);
    assert(s_vm_exec.map.bin[0][1].first[0].key.words[0]==0x12000000);
    uint64_t clocks=s_vm_exec.clock_calls;observe(NS_EXEC_PPC_CALLBACK,0x50000000,4096*3);
    assert(s_vm_exec.clock_calls-clocks==3 && s_vm_exec.map.bin[0][0].samples==1);
    uint64_t before0=s_vm_exec.map.witness[0],before1=s_vm_exec.map.witness[1];
    arrive();ns_vm_exec_return(0);
    assert(s_vm_exec.map.marker[1].witness[0]==before0 && s_vm_exec.map.marker[1].witness[1]==before1);
    assert(s_vm_exec.map.marker[0].witness[0]==0 && s_vm_exec.map.marker[0].witness[1]==0);
    test_ns+=100000000;ram[0x1000]=0x34;observe(NS_EXEC_DR68K_RAW,0x1008,4096);
    assert(s_vm_exec.map.bin[0][1].nfreq==2);
    unsigned reads=read_calls;ns_m18_natmem_emu_base=0;test_ns+=100000000;
    observe(NS_EXEC_DR68K_RAW,0x1008,4096);assert(read_calls==reads);
    assert(s_vm_exec.map.bin[0][1].bytes_unknown==1);
    ns_m18_natmem_emu_base=1;test_ns+=100000000;
    observe(NS_EXEC_DR68K_RAW,sizeof(ram),4096);assert(read_calls==reads);
    assert(s_vm_exec.map.bin[0][1].bytes_unknown==2);
    for(unsigned i=0;i<40;++i){arrive();ns_vm_exec_return(0);}
    assert(s_vm_cont.n==4 && s_vm_cont.overflow>0 && s_vm_exec.map.marker_n==16);
    test_ns=129000000000ULL;observe(NS_EXEC_PPC_CALLBACK,0x50000004,4096);
    assert(s_vm_exec.map.bin[64][0].samples>0);
    ns_vm_exec_native_result(0);ns_vm_exec_native_result(1);
    assert(s_vm_exec.native_completed==1 && s_vm_exec.native_faults==1);
    test_ns=150500000000ULL;
    std::thread reporter([] {ns_vm_exec_summary();});
    while(__atomic_load_n(&s_vm_exec_snapshot.state,__ATOMIC_ACQUIRE)!=1)std::this_thread::yield();
    ns_vm_exec_snapshot_poll();
    s_vm_exec.map.witness[0]=0; // An immutable published copy must not change.
    reporter.join();
    assert(s_vm_exec_snapshot.value.map.witness[0]>0);
    assert(output.find("end=CPU_SNAPSHOT")!=std::string::npos);
    assert(output.find("END structural_complete=1")!=std::string::npos);
    assert(output.find("witnesses=0")==std::string::npos);
    // Early native health must not certify the later anchor's native phase.
    reset();anchor();observe(NS_EXEC_PPC_CALLBACK,0x50000000,5);anchor();
    observe(NS_EXEC_DR68K_RAW,0x1008,4097);ns_vm_exec_summary();
    const NsExecutionMap &phase=s_vm_exec_snapshot.value.map;
    assert(phase.marker_n==2 && phase.witness[0]==phase.marker[1].witness[0]);
    assert(phase.witness[0]>phase.marker[0].witness[0]);
    assert(phase.witness[1]>phase.marker[1].witness[1]);
    reset();output.clear();ns_vm_exec_summary(); // Same-owner direct copy, no anchor.
    assert(output.find("started=0")!=std::string::npos && output.find("structural_complete=0")!=std::string::npos);
    reset();anchor();output.clear();
    std::thread timeout([] {ns_vm_exec_summary();});timeout.join();
    assert(output.find("SNAPSHOT UNAVAILABLE")!=std::string::npos && output.find("[EXEC-MAP] BEGIN")==std::string::npos);
    ns_vm_exec_snapshot_poll(); // Late publication cannot retroactively certify refused output.
    puts("sheep-execution-map-wiring: PASS");
}
