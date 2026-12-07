#ifndef NS_DECODE_TRACE_RECEIPT_H
#define NS_DECODE_TRACE_RECEIPT_H
#include <atomic>
#include <stdint.h>
#include <stdio.h>

// Counts name hook observations, never retirement or an unobserved interval.
// Writers are CPU callbacks; shutdown reads relaxed atomics individually. This
// avoids adding a counter race, but is deliberately not a coherent snapshot.
// NS_DT_VECTOR_FETCH and the VECTOR attempts/refused line stay in the schema for
// consumer stability, but are always zero since #2210 retired their producer.
enum NsDtraceUnit { NS_DT_DECODE, NS_DT_JIT_LEADER, NS_DT_JIT_CONTAINS,
                    NS_DT_ISI_ATTEMPT, NS_DT_VECTOR_FETCH, NS_DT_UNITS };
static inline const char *ns_dtrace_unit(unsigned u) {
    static const char *names[] = {"decode-pre-handler", "jit-block-leader",
        "jit-block-containment", "isi-fetch-attempt", "vector-fetch-success"};
    return u < NS_DT_UNITS ? names[u] : "UNKNOWN";
}
struct NsDtraceReceipt {
    enum { MAX_TARGETS=16, MAX_ANCHORS=3 };
    std::atomic<uint64_t> events[NS_DT_UNITS];
    std::atomic<uint64_t> targets[NS_DT_UNITS][MAX_TARGETS][2];
    std::atomic<uint64_t> anchors[NS_DT_UNITS][MAX_ANCHORS][2];
    std::atomic<uint64_t> attempts, refused;
    NsDtraceReceipt() : attempts(0), refused(0) {
        for(unsigned u=0;u<NS_DT_UNITS;u++) {
            events[u].store(0);
            for(unsigned i=0;i<MAX_TARGETS;i++)for(unsigned f=0;f<2;f++)targets[u][i][f].store(0);
            for(unsigned i=0;i<MAX_ANCHORS;i++)for(unsigned f=0;f<2;f++)anchors[u][i][f].store(0);
        }
    }
    static uint64_t read(const std::atomic<uint64_t> &v) { return v.load(std::memory_order_relaxed); }
    static uint64_t count(std::atomic<uint64_t> &v) { return v.fetch_add(1,std::memory_order_relaxed)+1; }
    void report(FILE *out,unsigned nt,const uint32_t (*tp)[2],unsigned na,const uint32_t (*ap)[2]) const {
        if(nt>MAX_TARGETS||na>MAX_ANCHORS) {
            fprintf(out,"[DECODE-TRACE V2] UNMEASURED invalid-dimensions\n");return;
        }
        fprintf(out,"[DECODE-TRACE V2] BEGIN targets=%u anchors=%u units=%u snapshot=noncoherent completion=UNMEASURED retirement=UNMEASURED\n",nt,na,unsigned(NS_DT_UNITS));
        for(unsigned u=0;u<NS_DT_UNITS;u++) {
            fprintf(out,"[DECODE-TRACE V2] LANE unit=%s observations=%llu\n",ns_dtrace_unit(u),(unsigned long long)read(events[u]));
            for(unsigned i=0;i<nt;i++)for(unsigned f=0;f<2;f++)
                fprintf(out,"[DECODE-TRACE V2] TARGET index=%u requested=%08x alt=%08x form=%u unit=%s address=%08x observations=%llu identity=%s\n",i,tp[i][0],tp[i][1],f,ns_dtrace_unit(u),tp[i][f],(unsigned long long)read(targets[u][i][f]),u==NS_DT_JIT_CONTAINS?"contained-target":"observed-pc");
            for(unsigned i=0;i<na;i++)for(unsigned f=0;f<2;f++)
                fprintf(out,"[DECODE-TRACE V2] ANCHOR index=%u requested=%08x alt=%08x form=%u unit=%s address=%08x observations=%llu identity=%s\n",i,ap[i][0],ap[i][1],f,ns_dtrace_unit(u),ap[i][f],(unsigned long long)read(anchors[u][i][f]),u==NS_DT_JIT_CONTAINS?"contained-target":"observed-pc");
        }
        fprintf(out,"[DECODE-TRACE V2] VECTOR attempts=%llu refused=%llu\n",(unsigned long long)read(attempts),(unsigned long long)read(refused));
        fprintf(out,"[DECODE-TRACE V2] END targets=%u anchors=%u units=%u\n",nt,na,unsigned(NS_DT_UNITS));
    }
};
#endif
