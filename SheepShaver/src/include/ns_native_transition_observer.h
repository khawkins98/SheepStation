#ifndef NS_NATIVE_TRANSITION_OBSERVER_H
#define NS_NATIVE_TRANSITION_OBSERVER_H

// Passive register-commit evidence only. Numeric register values, including
// DR/IR edges and nonzero SDR1, confer neither native ownership nor VM activity.
// No guest memory, MMU shadow, cache, fault or BoundaryState API is used here.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <mutex>
#include <thread>

namespace ns_native_transition {
struct State {
    uint32_t msr, sdr1, sr[16], ibat[8], dbat[8];
};
// Read named fields on the executing CPU; never use the asynchronous mailbox
// as an instruction-event snapshot. BAT arrays contain U/L pairs for initialized BAT0..3 only.
// high_bat is not cold-initialized by init_registers: reading it would turn
// an observer into an indeterminate-state read. Report unavailable, never zero.
template<class Registers> State capture(const Registers &r) {
    State s = {};
    s.msr=r.msr; s.sdr1=r.sdr1;
    for (unsigned i=0;i<16;++i) s.sr[i]=r.sr[i];
    for (unsigned i=0;i<8;++i) {
        s.ibat[i]=r.bat[i]; s.dbat[i]=r.bat[i+8];
    }
    return s;
}
inline bool nonce_valid(const char *s) {
    if (!s) return false;
    unsigned n=0;
    for (;s[n] && n<=64;++n) {
        const unsigned char c=s[n];
        if (!((c>='a' && c<='z') || (c>='A' && c<='Z') ||
              (c>='0' && c<='9') || c=='_' || c=='-')) return false;
    }
    return n>=16 && n<=64;
}
typedef bool (*Sink)(void *,const char *,size_t);
class Core {
    struct ErrnoGuard { int saved=errno; ~ErrnoGuard(){errno=saved;} };
    struct Row {
        char bytes[4096]; size_t size=0; bool ok=true;
        void add(const char *fmt,...) {
            if (!ok) return;
            va_list ap; va_start(ap,fmt);
            int n=vsnprintf(bytes+size,sizeof(bytes)-size,fmt,ap); va_end(ap);
            if (n<0 || size_t(n)>=sizeof(bytes)-size) { ok=false; return; }
            size+=size_t(n);
        }
        void state(const char *name,const State &s) {
            add(",\"%s\":{\"msr\":\"%08x\",\"sdr1\":\"%08x\",\"sr\":[",name,s.msr,s.sdr1);
            for(unsigned i=0;i<16;++i) add("%s\"%08x\"",i?",":"",s.sr[i]);
            add("],\"ibat\":[");
            for(unsigned i=0;i<8;++i) add("%s\"%08x\"",i?",":"",s.ibat[i]);
            add("],\"dbat\":[");
            for(unsigned i=0;i<8;++i) add("%s\"%08x\"",i?",":"",s.dbat[i]);
            add("],\"high_bat_status\":\"unavailable-uninitialized-not-read\"}");
        }
    };
    std::mutex mutex_;
    bool armed_=false, bound_=false, closed_=false, failed_=false;
    bool dr_=false, ir_=false, sdr1_=false;
    char nonce_[65]={};
    uint64_t ordinal_=0, observed_=0, emitted_=0, dropped_=0;
    unsigned ordinary_=0;
    unsigned long pid_=0;
    const void *cpu_=nullptr;
    std::thread::id thread_;
    Sink sink_=nullptr; void *context_=nullptr;
    Row row(const char *kind) {
        Row r;
        r.add("[NATIVE-TRANSITION] {\"schema\":\"ns-native-transition-v1\",\"kind\":\"%s\","
              "\"nonce\":\"%s\",\"ordinal\":%llu,\"pid\":%lu,\"cpu\":\"%016llx\","
              "\"source_lane\":\"architectural-helper\",\"full_native_authority\":false",
              kind,nonce_,(unsigned long long)++ordinal_,pid_,(unsigned long long)(uintptr_t)cpu_);
        return r;
    }
    void emit(Row &r) {
        r.add("}\n");
        if(!r.ok || !sink_ || !sink_(context_,r.bytes,r.size)) { failed_=true; closed_=true; }
    }
    void coverage(Row &r) {
        r.add(",\"coverage\":\"bounded-register-commits\",\"missing_coverage\":["
              "\"high-bat-state\",\"direct-register-writes\",\"sr-bat-write-events\",\"data-access\",\"instruction-fetch\","
              "\"hle-serving\",\"device-serving\",\"native-ownership\"],\"ordinary_limit\":128,\"priority_limit\":3");
    }
public:
    // Configuration is latched by the runtime adapter. Malformed identity
    // refuses observation, never stops or repairs guest execution.
    bool configure(const char *gate,const char *nonce,unsigned long pid,Sink sink,void *context) {
        ErrnoGuard guard;
        armed_=gate && !strcmp(gate,"1") && nonce_valid(nonce) && pid && sink;
        if(armed_) { strcpy(nonce_,nonce); pid_=pid; sink_=sink; context_=context; }
        return armed_;
    }
    bool enabled() const { return armed_; }
    void transition(const void *cpu,const char *site,uint32_t pc,const State &pre,const State &post) {
        ErrnoGuard guard;
        if(!armed_) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(closed_) return;
        if(!bound_) {
            cpu_=cpu; thread_=std::this_thread::get_id(); bound_=true;
            Row r=row("coverage"); coverage(r); emit(r);
            if(closed_) return;
        }
        if(cpu!=cpu_ || thread_!=std::this_thread::get_id()) {
            Row r=row("end"); coverage(r);
            r.add(",\"reason\":\"foreign-cpu-or-thread\",\"truncated\":true");
            emit(r); closed_=true; return;
        }
        ++observed_;
        const bool dr=!dr_ && !(pre.msr&0x10u) && (post.msr&0x10u);
        const bool ir=!ir_ && !(pre.msr&0x20u) && (post.msr&0x20u);
        const bool sdr1=!sdr1_ && !pre.sdr1 && post.sdr1;
        dr_|=dr; ir_|=ir; sdr1_|=sdr1;
        // Reserve first observed edges/nonzero install even after ordinary
        // traffic exhausts the cap. This does not certify an earlier absent
        // event: direct writers and pre-hook initialization are uncovered.
        if(ordinary_>=128 && !dr && !ir && !sdr1) { ++dropped_; return; }
        if(ordinary_<128) ++ordinary_;
        ++emitted_;
        Row r=row("transition");
        r.add(",\"site\":\"%s\",\"pc\":\"%08x\",\"observed\":%llu,"
              "\"first_dr_edge\":%s,\"first_ir_edge\":%s,\"first_nonzero_sdr1\":%s",
              site,pc,(unsigned long long)observed_,dr?"true":"false",ir?"true":"false",sdr1?"true":"false");
        r.state("pre",pre); r.state("post",post); emit(r);
    }
    void finish() {
        ErrnoGuard guard;
        if(!armed_) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(closed_) return;
        Row r=row("end"); coverage(r);
        r.add(",\"reason\":\"normal-exit\",\"observed\":%llu,\"emitted\":%llu,\"dropped\":%llu,"
              "\"truncated\":%s,\"io_failed\":%s,\"first_dr_edge_seen\":%s,\"first_ir_edge_seen\":%s,"
              "\"first_nonzero_sdr1_seen\":%s",
              (unsigned long long)observed_,(unsigned long long)emitted_,(unsigned long long)dropped_,
              dropped_?"true":"false",failed_?"true":"false",dr_?"true":"false",ir_?"true":"false",sdr1_?"true":"false");
        emit(r); closed_=true;
    }
};
}
#endif
