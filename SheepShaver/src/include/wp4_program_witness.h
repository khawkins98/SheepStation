#ifndef WP4_PROGRAM_WITNESS_H
#define WP4_PROGRAM_WITNESS_H
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <mutex>
#include "exc_entry_plan.h"
#include "ns_dispatch_observe.h"
struct powerpc_registers;
namespace wp4_program_witness {
struct Identity { uintptr_t owner=0,registers=0; uint64_t scope=0; unsigned depth=0; };
struct Snapshot {
    uint32_t pc=0,msr=0,srr0=0,srr1=0,sprg1=0,sprg2=0,r1=0,lr=0,r5=0,r6=0,r7=0;
};
template<class R> Snapshot capture(const R &r) {
    return {r.pc,r.msr,r.srr0,r.srr1,r.sprg[1],r.sprg[2],r.gpr[1],r.lr,r.gpr[5],r.gpr[6],r.gpr[7]};
}
using Sink=bool (*)(void *,const char *,size_t);
extern std::atomic<bool> active;
extern std::atomic<bool> enabled;
// One cause attempt, one committed entry, one returned execution interval and
// its next distinct observed boundary. This is deliberately NOT a prefix,
// retirement, physical-700, caller-edge, full-handler or application-health
// witness. Native direct chains hide everything inside their C call interval.
class Core {
    std::mutex mutex_;
    Sink sink_=nullptr; void *opaque_=nullptr;
    enum Phase { idle,captured,permitted,applied,committed,running,returned,closed } phase_=idle;
    Identity owner_; Snapshot cause_,entry_; ExcEntryPlan expected_{ExcTransition{}};
    uint64_t nonce_=0,token_=0; unsigned cause_index_=0,rows_=0,boundaries_=0;
    uint32_t interval_pc_=0,interval_op_=0; bool configured_=false,native_=false,attempted_=false,cause_observed_=false,entry_observed_=false,interval_observed_=false;
    bool same(Identity i) const { return i.owner && i.registers && i.scope && i.depth==1 &&
        i.owner==owner_.owner && i.registers==owner_.registers && i.scope==owner_.scope; }
    bool row(const char *event,const char *format,...) {
        if(rows_++>=16) { status="output-cap";phase_=closed;active.store(false);wp4_program_witness::enabled.store(false);return false; }
        char line[1024]; int n=snprintf(line,sizeof line,"[WP4-PROGRAM-WITNESS] attempt=1 nonce=%016llx cause=%s event=%s ",
            (unsigned long long)nonce_,cause_index_ ? "privileged":"illegal",event);
        va_list args;va_start(args,format);int m=vsnprintf(line+n,sizeof(line)-size_t(n),format,args);va_end(args);
        if(n<0 || m<0 || size_t(n)+size_t(m)+1>=sizeof line) {status="output-size";phase_=closed;active.store(false);wp4_program_witness::enabled.store(false);return false;}
        n+=m;line[n++]='\n';
        if(!sink_ || !sink_(opaque_,line,size_t(n))) {status="output-failed";phase_=closed;active.store(false);wp4_program_witness::enabled.store(false);return false;}
        return true;
    }
    void end(const char *result,const char *reason) {
        if(phase_==closed)return;
        status=result;
        row("end","status=%s reason=%s cause_observed=%u entry_observed=%u interval_observed=%u external_before=required prefix_retirement=unmeasured handler_completion=unmeasured app_after=external app_health=unmeasured",
            result,reason,unsigned(cause_observed_),unsigned(entry_observed_),unsigned(interval_observed_));
        phase_=closed;active.store(false);wp4_program_witness::enabled.store(false);
    }
public:
    bool enabled=false,scope_supported=false;
    const char *status="off"; // Tests read this after synchronous calls only.
    bool configure(const char *nonce,bool illegal,bool privileged,bool default_wp3,Sink sink,void *opaque) {
        std::lock_guard<std::mutex> lock(mutex_);
        // Startup re-entry cannot reopen a consumed attempt or a closed window.
        if(configured_)return enabled && phase_!=closed;
        configured_=true;sink_=sink;opaque_=opaque;
        if(!nonce || !*nonce)return false;
        bool valid=strlen(nonce)==16;
        uint64_t value=0;
        if(valid)for(unsigned i=0;i<16;++i) {
            const char c=nonce[i];unsigned digit;
            if(c>='0' && c<='9')digit=unsigned(c-'0');
            else if(c>='a' && c<='f')digit=unsigned(c-'a'+10);
            else {valid=false;break;}
            value=(value<<4)|digit;
        }
        nonce_=value;cause_index_=privileged ? 1:0;
        if(!valid || !value || illegal==privileged || !default_wp3) {
            end("refused","startup-contract");return false;
        }
        enabled=true;status="waiting-cause";
        return row("armed","status=unmeasured one_attempt=1 before_identity=external nonce_freshness=external");
    }
    void begin(Snapshot s,Identity i,unsigned cause,uint32_t opcode,bool scope) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!enabled || phase_==closed)return;
        if(attempted_) {end("refused","duplicate-cause");return;}
        attempted_=true;owner_=i;cause_=s;phase_=captured;
        const uint64_t actual=(uint64_t(s.r5)<<32)|s.r6;
        const bool valid=same(i) && scope && cause==cause_index_ && actual==nonce_ && s.r7==0x6a17 &&
            (cause!=1 || (s.msr&0x4000u)) && opcode==(cause?0x7ce000a6u:0u);
        if(!row("cause","status=partial validated=%u actual_cause=%s pc=%08x opcode=%08x msr=%08x lr=%08x r1=%08x r5=%08x r6=%08x r7=%08x owner=%llx scope=%llu depth=%u prefix_retirement=unmeasured",
            unsigned(valid),cause?"privileged":"illegal",s.pc,opcode,s.msr,s.lr,s.r1,s.r5,s.r6,s.r7,
            (unsigned long long)i.owner,(unsigned long long)i.scope,i.depth))return;
        cause_observed_=true;
        if(!valid) {end("refused","cause-contract");return;}
        // Publish all state before requesting the existing cold dispatcher.
        active.store(true);ns_dispatch_observe_arm(NS_DOBS_WP4_PROGRAM);
    }
    void permit(const ExcEntryPlan &plan,Identity i,uint32_t opcode) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active.load())return;
        if(phase_!=captured || !same(i) || plan.entry.pc==EXC_PC_UNRESOLVED ||
            opcode!=(cause_index_?0x7ce000a6u:0u) || plan.entry.srr0!=cause_.pc ||
            plan.entry.srr1!=((cause_.msr&EXC_SRR1_KEEP_MASK)|(cause_index_?0x40000u:0x80000u)) ||
            plan.writes!=(ExcEntryPlan::SaveSprg1|ExcEntryPlan::SaveSprg2) ||
            plan.sprg1!=cause_.r1 || plan.sprg2!=cause_.lr) {end("refused","unresolved-or-source");return;}
        expected_=plan;phase_=permitted;
    }
    void applying(const ExcEntryPlan &plan,Identity i) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active.load())return;
        const auto &a=plan.entry,&b=expected_.entry;
        if(phase_!=permitted || !same(i) || a.pc!=b.pc || a.msr!=b.msr || a.srr0!=b.srr0 || a.srr1!=b.srr1 ||
            plan.writes!=expected_.writes || plan.sprg1!=expected_.sprg1 || plan.sprg2!=expected_.sprg2) {
            end("refused","competing-or-duplicate-entry");return;
        }
        phase_=applied; // The one pending permit is consumed BEFORE any write.
    }
    void committed_entry(Snapshot s,Identity i) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active.load())return;
        const auto &e=expected_.entry;
        if(phase_!=applied || !same(i) || s.pc!=e.pc || s.msr!=e.msr || s.srr0!=e.srr0 || s.srr1!=e.srr1 ||
            s.sprg1!=cause_.r1 || s.sprg2!=cause_.lr || s.r5!=cause_.r5 || s.r6!=cause_.r6 ||
            s.r7!=cause_.r7 || s.lr!=cause_.lr || s.r1!=cause_.r1) {end("refused","entry-readback");return;}
        entry_=s;phase_=committed;
        entry_observed_=row("entry","status=partial observed_pc=%08x observed_msr=%08x observed_srr0=%08x observed_srr1=%08x observed_sprg1=%08x observed_sprg2=%08x expected_pc=%08x expected_msr=%08x expected_srr0=%08x expected_srr1=%08x physical_700=unmeasured",
            s.pc,s.msr,s.srr0,s.srr1,s.sprg1,s.sprg2,e.pc,e.msr,e.srr0,e.srr1);
    }
    uint64_t before(Snapshot s,Identity i,uint32_t pc,uint32_t opcode,bool native) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active.load())return 0;
        if(!same(i) || s.pc!=pc) {end("refused","boundary-owner-scope-depth-or-pc");return 0;}
        if(++boundaries_>8) {end("unmeasured","boundary-cap");return 0;}
        if(phase_==returned) {
            if(pc!=interval_pc_) {
                row("next-boundary","status=partial pc=%08x lane=%s",pc,native?"native-C":"interpreter");
                end("interval-observed","distinct-next-boundary");
            }
            return 0;
        }
        if(phase_!=committed || pc!=entry_.pc) {end("refused","unexpected-first-or-pre-only-boundary");return 0;}
        native_=native;interval_pc_=pc;interval_op_=opcode;phase_=running;++token_;
        char op[16];snprintf(op,sizeof op,"%08x",opcode);
        row("handler-before","status=partial pc=%08x opcode=%s lane=%s execution=not-yet-observed",pc,native?"unmeasured":op,native?"native-C":"interpreter");
        return active.load()?token_:0;
    }
    void after(uint64_t token,Snapshot s,Identity i,bool native) {
        if(!token)return; // Arming inside an origin call cannot certify that call as handler execution.
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active.load())return;
        if(phase_!=running || token!=token_ || native!=native_ || !same(i)) {end("refused","stale-or-missing-pre-token");return;}
        phase_=returned;
        char op[16];snprintf(op,sizeof op,"%08x",interval_op_);
        interval_observed_=row("handler-executed","status=partial kind=%s start_pc=%08x opcode=%s returned_pc=%08x retirement=unmeasured chain_interiors=unmeasured",
            native?"native-C-interval-returned":"interpreter-instruction-completed",interval_pc_,native?"unmeasured":op,s.pc);
    }
    void stop(const char *reason) {std::lock_guard<std::mutex> lock(mutex_);if(enabled && phase_!=closed)end("unmeasured",reason);}
};
Core &core();
Identity identity(const powerpc_registers *);
Identity observation_identity(const powerpc_registers *);
void init();
uint64_t before_active(const powerpc_registers *,uint32_t,uint32_t,bool);
void after_active(uint64_t,const powerpc_registers *,bool);
inline uint64_t ns_wp4_program_before(const powerpc_registers *r,uint32_t pc,uint32_t op,bool native) {
    return active.load(std::memory_order_relaxed)?before_active(r,pc,op,native):0;
}
inline void ns_wp4_program_after(uint64_t token,const powerpc_registers *r,bool native) {
    if(token && active.load(std::memory_order_relaxed))after_active(token,r,native);
}
}
#endif
