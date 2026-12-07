#ifndef NS_PASSIVE_CALLER_OBSERVER_H
#define NS_PASSIVE_CALLER_OBSERVER_H
// Passive diagnostic values only: scope serial/parity are freshness evidence,
// never an ownership lease, PTE exclusion, permission or serving admission.
#include <atomic>
#include <algorithm>
#include <functional>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <mutex>
#include <thread>

namespace ns_passive_caller {
struct ErrnoGuard { int saved; ErrnoGuard():saved(errno){} ~ErrnoGuard(){errno=saved;} };
struct Snapshot {
    uintptr_t cpu=0;
    uint64_t scope=0, pml_generation=0;
    uint32_t depth=0, pc=0, lr=0, ctr=0, cr=0, sp=0, gpr[32]={};
    uint32_t msr=0, sdr1=0, sr[16]={}, bat[16]={};
    bool available=false, pml_available=false, pml_equal=false;
};
typedef bool (*Reader)(void *, Snapshot &);
typedef bool (*Sink)(void *, const char *, size_t);
enum Kind : uint32_t { PRE_ASSIGN, POST_ASSIGN, POST_NOTIFY, BRANCH };
struct Event {
    Kind kind=PRE_ASSIGN; Snapshot state; uint64_t sequence=0;
    uint32_t opcode=0, source=0, site=0, target=0, lr_before=0;
    bool taken=false, notified=false, native=false, execution_pc_valid=true;
};
inline bool valid_nonce(const char *s) {
    if (!s) return false;
    unsigned n=0;
    for (; n<=64 && s[n]; ++n) {
        char c=s[n];
        if (!((c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c=='-')) return false;
    }
    return n>=16 && n<=64;
}
inline bool is_sdr1(uint32_t op) {
    return (op>>26)==31 && ((op>>1)&1023)==467 && !(op&1) &&
           (((op>>16)&31)|((op>>6)&992))==25;
}
inline bool is_branch(uint32_t op) {
    return (op>>26)==18 || (op>>26)==16 ||
        ((op>>26)==19 && (((op>>1)&1023)==16 || ((op>>1)&1023)==528));
}
class Core {
    std::atomic<bool> enabled_{false};
    std::mutex mutex_;
    Event events_[256]; unsigned size_=0, branches_=0, writers_=0;
    uint64_t sequence_=0;
    uint64_t dropped_=0;
    bool closed_=false, bound_=false;
    uintptr_t cpu_=0; uint64_t scope_=0; uint32_t depth_=0;
    std::thread::id thread_;
    const char *failure_=nullptr;
    char nonce_[65]={};
    void fail(const char *why) { if (!failure_) failure_=why; }
public:
    bool configure(const char *gate,const char *nonce) {
        ErrnoGuard guard;
        std::lock_guard<std::mutex> lock(mutex_);
        // One-shot configuration: no identity reset can relabel old samples.
        if (enabled_ || closed_) return false;
        if (!gate || strcmp(gate,"1") || !valid_nonce(nonce)) return false;
        strcpy(nonce_,nonce); enabled_=true; return true;
    }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
    static bool accepts_branch(uint32_t site,uint32_t target) {
        return site-0x00f10000u<0x1000u || target-0x00f10000u<0x1000u;
    }
    static bool accepts_writer(uint32_t site) { return site==0x00f10604u; }
    void refuse(const char *why) {
        ErrnoGuard guard; if (!enabled()) return;
        std::lock_guard<std::mutex> lock(mutex_); if (!closed_) fail(why);
    }
    void record(const Event &event) {
        ErrnoGuard guard; if (!enabled()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) return;
        if (event.kind<PRE_ASSIGN || event.kind>BRANCH) { fail("invalid-event-kind"); return; }
        const Snapshot &s=event.state;
        if (!s.available || !s.cpu || !s.scope || !s.depth) { fail("cpu-state-unavailable"); return; }
        if (!bound_) { cpu_=s.cpu; scope_=s.scope; depth_=s.depth; thread_=std::this_thread::get_id(); bound_=true; }
        // A different execute scope may restore identical registers. Refuse it;
        // numeric architectural equality cannot certify uninterrupted observation.
        if (cpu_!=s.cpu || thread_!=std::this_thread::get_id() || scope_!=s.scope || depth_!=s.depth) {
            fail("foreign-cpu-thread-depth-or-scope"); return;
        }
        Event stored=event; stored.sequence=++sequence_;
        if (event.kind==BRANCH) {
            // Rolling incoming history has its own slots. Early branch traffic
            // must not starve writer triplets; overwritten edges remain an
            // explicit continuity refusal, never evidence that no edge existed.
            if (branches_>=224) { ++dropped_; fail("ring-overflow"); }
            events_[branches_%224]=stored; ++branches_;
        } else {
            if (writers_>=32) { ++dropped_; fail("ring-overflow"); return; }
            events_[224+writers_++]=stored;
        }
        size_=std::min(branches_,224u)+writers_;
    }
    bool finish(Sink sink,void *context) {
        ErrnoGuard guard; if (!enabled()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) return false;
        closed_=true;
        // One drain under the same lock as producers; no guest-thread formatting
        // or sink callbacks during capture, and no late event after shutdown.
        if (!sink) return false;
        char line[4096];
        int n=snprintf(line,sizeof(line),"{\"schema\":\"ns-passive-caller-v1\",\"kind\":\"coverage\",\"nonce\":\"%s\",\"native_branch\":\"partial-executed-codegen\",\"interpreter_branch\":\"executed-helper\",\"high_bat\":\"unavailable-not-read\",\"serving\":\"unmeasured\",\"caller_ready\":false,\"branch_window\":\"source-or-target-[00f10000,00f11000)\",\"writer_pc\":15795716,\"exception_rfi_incoming\":\"unavailable\",\"legacy_dyngen\":\"unavailable\",\"code_backing\":\"unmeasured\"}\n",nonce_);
        bool ok=n>0 && sink(context,line,size_t(n));
        const char *names[]={"PRE_ASSIGN","POST_ASSIGN","POST_NOTIFY","BRANCH"};
        const Event *ordered[256]; unsigned count=0;
        for(unsigned i=0;i<std::min(branches_,224u);++i) ordered[count++]=&events_[i];
        for(unsigned i=0;i<writers_;++i) ordered[count++]=&events_[224+i];
        std::sort(ordered,ordered+count,[](const Event *a,const Event *b){return a->sequence<b->sequence;});
        for (unsigned i=0;i<count;++i) {
            const Event &e=*ordered[i]; const Snapshot &s=e.state;
            n=snprintf(line,sizeof(line),"{\"schema\":\"ns-passive-caller-v1\",\"kind\":\"%s\",\"nonce\":\"%s\",\"lane\":\"%s\",\"opcode_provenance\":\"%s\",\"ordinal\":%llu,\"cpu\":\"%llx\",\"thread\":\"%llx\",\"scope\":%llu,\"depth\":%u,\"pc\":%u,\"opcode\":%u,\"source\":%u,\"site\":%u,\"target\":%u,\"taken\":%s,\"execution_pc_valid\":%s,\"lr_before\":%u,\"lr\":%u,\"ctr\":%u,\"cr\":%u,\"sp\":%u,\"msr\":%u,\"sdr1\":%u,\"available\":%s,\"notified\":%s,\"pml_available\":%s,\"pml_equal\":%s,\"pml_generation\":%llu,\"gpr\":[",
                names[e.kind],nonce_,e.native?"native-a64":"architectural-helper",e.native?"compiled-word":"already-fetched-helper-word",(unsigned long long)e.sequence,(unsigned long long)s.cpu,(unsigned long long)std::hash<std::thread::id>()(thread_),(unsigned long long)s.scope,s.depth,s.pc,e.opcode,e.source,e.site,e.target,e.taken?"true":"false",e.execution_pc_valid?"true":"false",e.lr_before,s.lr,s.ctr,s.cr,s.sp,s.msr,s.sdr1,s.available?"true":"false",e.notified?"true":"false",s.pml_available?"true":"false",s.pml_equal?"true":"false",(unsigned long long)s.pml_generation);
            size_t used=size_t(n);
            for(unsigned j=0;j<32;++j) used+=size_t(snprintf(line+used,sizeof(line)-used,"%s%u",j?",":"",s.gpr[j]));
            used+=size_t(snprintf(line+used,sizeof(line)-used,"],\"sr\":["));
            for(unsigned j=0;j<16;++j) used+=size_t(snprintf(line+used,sizeof(line)-used,"%s%u",j?",":"",s.sr[j]));
            used+=size_t(snprintf(line+used,sizeof(line)-used,"],\"bat\":["));
            for(unsigned j=0;j<16;++j) used+=size_t(snprintf(line+used,sizeof(line)-used,"%s%u",j?",":"",s.bat[j]));
            used+=size_t(snprintf(line+used,sizeof(line)-used,"]}\n"));
            // Maximum fixed-field row is below 4096 even with all uint32 maxima.
            if (used>=sizeof(line)) return false;
            ok=sink(context,line,used) && ok;
        }
        n=snprintf(line,sizeof(line),"{\"schema\":\"ns-passive-caller-v1\",\"kind\":\"end\",\"nonce\":\"%s\",\"events\":%u,\"dropped\":%llu,\"io_failed\":%s,\"reason\":\"%s\",\"caller_ready\":false}\n",nonce_,size_,(unsigned long long)dropped_,ok?"false":"true",failure_?failure_:"bounded-window");
        return sink(context,line,size_t(n)) && ok;
    }
};
// The production adapter and compiled fixture use these exact phase seams.
// Destructor detects an omitted notification boundary; it never repairs state.
class Writer {
    Core &core_; Reader reader_; void *context_; Event event_;
    unsigned phase_=0; Snapshot pre_;
    bool sample(Kind kind) {
        Snapshot s;
        if (!reader_(context_,s)) { core_.refuse("cpu-state-unavailable"); return false; }
        event_.state=s; event_.kind=kind;
        if (kind!=PRE_ASSIGN && (s.pc!=pre_.pc || s.lr!=pre_.lr || s.ctr!=pre_.ctr || s.cr!=pre_.cr || s.sp!=pre_.sp ||
            memcmp(s.gpr,pre_.gpr,sizeof(s.gpr)) || s.msr!=pre_.msr || memcmp(s.sr,pre_.sr,sizeof(s.sr)) || memcmp(s.bat,pre_.bat,sizeof(s.bat)) || s.sdr1!=event_.source)) core_.refuse("writer-state-mismatch");
        core_.record(event_); return true;
    }
public:
    Writer(Core &core,Reader reader,void *context,uint32_t opcode,uint32_t source)
        :core_(core),reader_(reader),context_(context) {
        ErrnoGuard guard;
        event_.opcode=opcode; event_.source=source;
        if (!core_.enabled()) return;
        if (!reader_ || !reader_(context_,pre_) || !pre_.available) { core_.refuse("cpu-state-unavailable"); return; }
        if (!Core::accepts_writer(pre_.pc)) return;
        if (!is_sdr1(opcode) || pre_.gpr[(opcode>>21)&31]!=source || (pre_.pc&3)) { core_.refuse("writer-opcode-source-or-pc"); return; }
        event_.site=pre_.pc; event_.state=pre_; event_.kind=PRE_ASSIGN;
        core_.record(event_); phase_=1;
    }
    void assigned() {
        ErrnoGuard guard;
        if (!phase_) return;
        if (phase_!=1) { core_.refuse("writer-phase-order"); return; }
        sample(POST_ASSIGN); phase_=2;
    }
    void notified(bool called) {
        ErrnoGuard guard;
        if (!phase_) return;
        if (phase_!=2) { core_.refuse("writer-phase-order"); return; }
        event_.notified=called; sample(POST_NOTIFY); phase_=3;
    }
    ~Writer() { if (phase_ && phase_!=3) core_.refuse("missed-notify-boundary"); }
};
inline void branch(Core &core,Reader reader,void *context,uint32_t site,uint32_t opcode,
                   uint32_t lr_before,uint32_t target,bool taken,bool native=false,bool pc_published=true) {
    ErrnoGuard guard; if (!core.enabled()) return;
    if (!Core::accepts_branch(site,target)) return;
    Event e; e.kind=BRANCH; e.site=site; e.opcode=opcode; e.lr_before=lr_before; e.target=target; e.taken=taken; e.native=native; e.execution_pc_valid=pc_published;
    if (!reader || !reader(context,e.state)) { core.refuse("cpu-state-unavailable"); return; }
    const unsigned major=opcode>>26, bo=(opcode>>21)&31, bi=(opcode>>16)&31;
    const bool expected_taken=major==18 ||
        (((bo&4) || ((e.state.ctr==0)==bool(bo&2))) &&
         ((bo&16) || (((e.state.cr>>(31-bi))&1)==unsigned(bool(bo&8)))));
    uint32_t implied=0;
    if (major==18) {
        const int32_t displacement=int32_t((opcode&0x03fffffc)<<6)>>6;
        implied=((opcode&2)?0:site)+uint32_t(displacement);
    } else if (major==16) {
        const int32_t displacement=int32_t((opcode&0xfffc)<<16)>>16;
        implied=((opcode&2)?0:site)+uint32_t(displacement);
    } else implied=(((opcode>>1)&1023)==16?lr_before:e.state.ctr)&~3u;
    if (!taken) implied=site+4;
    if ((major==19 && ((opcode>>1)&1023)==528 && !(bo&4)) || expected_taken!=taken || implied!=target || !is_branch(opcode) || (!native && !pc_published) || (pc_published && e.state.pc!=target) || e.state.lr!=((opcode&1)?site+4:lr_before)) core.refuse("branch-state-mismatch");
    core.record(e);
}
}
#endif
