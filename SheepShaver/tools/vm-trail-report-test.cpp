#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include "vm_postret_trail.h"
#include "vm_selector_census.h"
static int s_vm_trail_state=1;
static unsigned s_vm_trail_print;
static FILE *sink;
static std::mutex mu;
static std::condition_variable cv;
static bool offered, attempted, finished;
static int lock_result;
static const char *target;
// This wrapper retains every production fprintf. It pauses exactly after a
// selected record prefix, offering a competing stdio writer an insertion point.
static int scheduled_fprintf(FILE *f,const char *format,...) {
    va_list ap;va_start(ap,format);int n=vfprintf(f,format,ap);va_end(ap);
    if(!offered && strstr(format,target)) {
        std::unique_lock<std::mutex> lock(mu);
        offered=true;cv.notify_all();
        cv.wait(lock,[]{return attempted;});
    }
    return n;
}
#undef stderr
#define stderr sink
#define fprintf scheduled_fprintf
// ACTUAL_REPORT
#undef fprintf
#undef stderr

int main(int argc,char **argv) {
    assert(argc==3);target=argv[1];s_vm_trail_print=unsigned(atoi(argv[2]));
    sink=tmpfile();assert(sink);
    static NsTrailCensus t;
    const uint32_t sel=3,a0=0xfffc;const uint8_t any=0;
    ns_trail_init(&t,&sel,&a0,&any,1);
    t.land[3].checked=2;t.land[3].actual.n=2;t.land[3].actual.v[0]=0x1234;t.land[3].actual.c[0]=2;
    t.caller[3].n=2;t.caller[3].v[0]=0x2345;t.caller[3].c[0]=3;
    for(unsigned j=0;j<2;j++) {
        NsTrailOcc &o=t.pred[0].occ[j];o.used=1;o.n=4096;o.truncated=1;o.call=j+1;
        for(unsigned i=0;i<o.n;i++){o.pc[i]=0x50000000+4*i;o.rep[i]=1;}
        o.rep[1]=3;
    }
    t.pred[0].occ[1].pc[975]=0xdeadbeef;
    if(strcmp(target,"controls")==0) {
        offered=true; // no competing writer in the outcome-label controls
        s_vm_trail_state=0;ns_vm_trail_report("off",&t,true);
        assert(ftell(sink)==0);
        s_vm_trail_state=1;ns_vm_trail_report("empty",&t,false);
        t.pred[0].occ[1]=t.pred[0].occ[0];
        ns_vm_trail_report("truncated",&t,true);
        fflush(sink);rewind(sink);std::string out;char buf[8192];size_t n;
        while((n=fread(buf,1,sizeof(buf),sink)))out.append(buf,n);
        assert(out.find("empty VOID-UNMEASURED")!=std::string::npos);
        assert(out.find("empty OCC[")==std::string::npos);
        assert(out.find("IDENTICAL0 (AS FAR AS RETAINED: a trail was TRUNCATED")!=std::string::npos);
        fclose(sink);puts("PASS inactive/VOID/retained-prefix qualifiers");return 0;
    }
    std::thread writer([] {
        {std::unique_lock<std::mutex> lock(mu);cv.wait(lock,[]{return offered;});}
        // Probe completion is safe to wait for: unlike fprintf, ftrylockfile
        // never waits for the producer's FILE lock. A successful probe writes
        // before releasing the producer; a busy probe then attempts fprintf.
        lock_result=ftrylockfile(sink);
        if(lock_result==0){fputs("[COMPETING] completed\n",sink);funlockfile(sink);}
        {std::lock_guard<std::mutex> lock(mu);attempted=true;cv.notify_all();}
        if(lock_result!=0) fputs("[COMPETING] completed\n",sink);
        finished=true;
    });
    ns_vm_trail_report("test",&t,true);writer.join();
    assert(offered&&attempted&&finished);
    fflush(sink);rewind(sink);
    std::string output;char buf[8192];size_t n;
    while((n=fread(buf,1,sizeof(buf),sink)))output.append(buf,n);
    fclose(sink);
    const size_t marker=output.find("[COMPETING] completed\n");
    assert(marker!=std::string::npos);
    assert(marker==0||output[marker-1]=='\n'); // complete record, no interleaving
    assert(lock_result!=0);
    assert(output.find("depth=4096 TRUNCATED trail=")!=std::string::npos);
    assert((output.find("50000004x3")!=std::string::npos)==(s_vm_trail_print>1));
    if(s_vm_trail_print==0) {
        assert(output.find("TRUNCATED trail= ...+4096\n")!=std::string::npos);
        size_t at=0;unsigned rows=0;
        while((at=output.find(" OCC[",at))!=std::string::npos) {
            size_t end=output.find('\n',at);
            assert(output.substr(at,end-at).find("trail= ...+4096")!=std::string::npos);
            ++rows;at=end;
        }
        assert(rows==2);
    }
    assert(output.find("FIRST-DIFF-AT-INDEX 975")!=std::string::npos);
    assert(output.find(">> deadbeefx1")!=std::string::npos); // DIFF ignores print cap
    assert((output.find("...+4088")!=std::string::npos)==(s_vm_trail_print==8));
    assert((output.find("50003ffc")!=std::string::npos)==(s_vm_trail_print==4096));
    printf("PASS record=%s cap=%u bytes=%zu attempted=1 completed=1 lock_busy=1\n",target,s_vm_trail_print,output.size());
}
