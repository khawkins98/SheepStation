#ifndef WP4_DEC_FRAME_H
#define WP4_DEC_FRAME_H
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <mutex>
#include "exc_entry_plan.h"
#include "ns_dispatch_observe.h"
#include "wp4_ext_trial.h"
struct powerpc_registers;
namespace wp4_dec_frame {
struct Identity { uintptr_t cpu=0,registers=0;uint64_t serial=0;unsigned depth=0; };
struct Context { uint32_t kdp=0,tcb=0,cb=0,tcb_cb=0;bool readable=false; };
struct Snapshot {
    uint32_t pc=0,msr=0,srr0=0,srr1=0,sprg[4]={},gpr[32]={},lr=0,ctr=0,cr=0,xer=0;
};
template<class R> Snapshot capture(const R &r) {
    Snapshot s;s.pc=r.pc;s.msr=r.msr;s.srr0=r.srr0;s.srr1=r.srr1;
    for(unsigned i=0;i<4;++i)s.sprg[i]=r.sprg[i];
    for(unsigned i=0;i<32;++i)s.gpr[i]=r.gpr[i];
    s.lr=r.lr;s.ctr=r.ctr;s.cr=r.cr.get();s.xer=r.xer.get();return s;
}
struct RfiOperands {uint32_t pc,opcode,srr0,srr1,old_msr,next_pc,next_msr;bool fast;};
using Sink=bool (*)(void *,const char *,size_t);
extern std::atomic<bool> enabled,active,pending_boundary;
// Raw integer provenance only: no DEC preservation policy exists until an
// actual DEC oracle supplies one. Equal PC alone never authenticates context.
class Core {
    static_assert(wp4_arena_poll::site_count==13,"DEC attempt bounds require the registered 13-site list");
    std::mutex mutex_;Sink sink_=nullptr;void *opaque_=nullptr;
    enum Phase { idle,captured,permitted,applying,entered,handler,rfi_pending } phase_=idle;
    unsigned attempts_[13]={},seq_=0,rows_=0;uint64_t nonce_=0,token_=0;
    bool configured_=false,failed_=false;Identity owner_;Snapshot interrupted_;Context context_;
    ExcEntryPlan plan_{ExcTransition{}};uint32_t target_=0,expected_pc_=0,expected_msr_=0;
    bool same(Identity i)const{return i.cpu && i.registers && i.serial && i.depth==1 &&
        i.cpu==owner_.cpu && i.registers==owner_.registers && i.serial==owner_.serial;}
    bool eligible(uint32_t pc)const {int site=wp4_arena_poll::site_index(pc);return enabled.load() && site>=0 && attempts_[site]<8;}
    void close(){phase_=idle;active.store(false);pending_boundary.store(false);}
    bool log(const char *event,const char *format,...) {
        if(failed_ || rows_++>=1457){failed_=true;enabled.store(false);close();return false;}
        char text[1024];int n=snprintf(text,sizeof text,"[WP4-DEC-FRAME] nonce=%016llx seq=%u event=%s ",
            (unsigned long long)nonce_,seq_,event);
        va_list args;va_start(args,format);int m=vsnprintf(text+n,sizeof(text)-size_t(n),format,args);va_end(args);
        if(n<0 || m<0 || size_t(n)+size_t(m)+1>=sizeof text){failed_=true;enabled.store(false);close();return false;}
        n+=m;text[n++]='\n';
        if(!sink_ || !sink_(opaque_,text,size_t(n))){failed_=true;enabled.store(false);close();return false;}return true;
    }
    void end(const char *status,const char *reason){
        log("end","status=%s reason=%s register_policy=unmeasured changed_context_restore=unmeasured postcommit_execution=unmeasured",status,reason);close();
    }
    void bank(const char *event,const Snapshot &s){
        log(event,"pc=%08x msr=%08x srr0=%08x srr1=%08x sprg0=%08x sprg1=%08x sprg2=%08x sprg3=%08x lr=%08x ctr=%08x cr=%08x xer=%08x",
            s.pc,s.msr,s.srr0,s.srr1,s.sprg[0],s.sprg[1],s.sprg[2],s.sprg[3],s.lr,s.ctr,s.cr,s.xer);
        for(unsigned base=0;base<32;base+=16)log(event,"gpr_base=%u values=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
            base,s.gpr[base],s.gpr[base+1],s.gpr[base+2],s.gpr[base+3],s.gpr[base+4],s.gpr[base+5],s.gpr[base+6],s.gpr[base+7],s.gpr[base+8],s.gpr[base+9],s.gpr[base+10],s.gpr[base+11],s.gpr[base+12],s.gpr[base+13],s.gpr[base+14],s.gpr[base+15]);
    }
public:
    bool configure(const char *nonce,bool ordinary_wp3,Sink sink,void *opaque){
        std::lock_guard<std::mutex> guard(mutex_);if(configured_)return enabled.load();
        configured_=true;sink_=sink;opaque_=opaque;if(!nonce || !*nonce)return false;
        bool valid=strlen(nonce)==16;uint64_t value=0;
        if(valid)for(unsigned i=0;i<16;++i){char c=nonce[i];unsigned d;
            if(c>='0'&&c<='9')d=c-'0';else if(c>='a'&&c<='f')d=c-'a'+10;else{valid=false;break;}value=(value<<4)|d;}
        nonce_=value;if(!valid || !value || !ordinary_wp3){end("refused","startup-contract");return false;}
        enabled.store(true);return log("armed","status=unmeasured quota_per_site=8 total_attempt_cap=104 register_policy=unmeasured nonce_freshness=external media_run_identity=external");
    }
    bool owns(Identity i){std::lock_guard<std::mutex> guard(mutex_);return active.load() && same(i);}
    bool wants(uint32_t pc){std::lock_guard<std::mutex> guard(mutex_);return eligible(pc);}
    void begin(Snapshot s,Context c,Identity i,bool supported){
        std::lock_guard<std::mutex> guard(mutex_);if(!eligible(s.pc))return;
        if(active.load())end("unmeasured","competing-dec");
        ++attempts_[wp4_arena_poll::site_index(s.pc)];++seq_;owner_=i;interrupted_=s;context_=c;phase_=captured;target_=0;active.store(true);
        if(!same(i)||!supported){end("refused","scope-owner-depth");return;}
        bank("interrupted",s);
        log("context","kdp=%08x active_tcb=%08x active_cb=%08x tcb_cb=%08x readable=%u owner=%llx registers=%llx serial=%llu depth=%u",
            c.kdp,c.tcb,c.cb,c.tcb_cb,unsigned(c.readable),(unsigned long long)i.cpu,(unsigned long long)i.registers,(unsigned long long)i.serial,i.depth);
    }
    void resolved(uint32_t base,uint32_t target){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return;
        target_=target;if(phase_!=captured || base!=interrupted_.sprg[3] || !target){end("unmeasured","unresolved-or-changed-table");return;}
        log("selected-target","sprg3=%08x slot_offset=0x24 target=%08x physical_900=unmeasured",base,target);
    }
    void permit(const ExcEntryPlan &p,Identity i,bool published){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return;
        if(phase_!=captured || !same(i) || !published || !target_ || p.entry.pc!=target_ ||
            p.entry.srr0!=interrupted_.pc || p.entry.srr1!=(interrupted_.msr&EXC_SRR1_KEEP_MASK) ||
            p.writes!=(ExcEntryPlan::SaveSprg1|ExcEntryPlan::SaveSprg2) || p.sprg1!=interrupted_.gpr[1] || p.sprg2!=interrupted_.lr){end("refused","entry-plan-source");return;}
        plan_=p;phase_=permitted;
    }
    void applying_entry(const ExcEntryPlan &p,Identity i){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return;
        const auto &a=p.entry,&b=plan_.entry;
        if(phase_!=permitted || !same(i) || a.pc!=b.pc || a.msr!=b.msr || a.srr0!=b.srr0 || a.srr1!=b.srr1 ||
            p.writes!=plan_.writes || p.sprg1!=plan_.sprg1 || p.sprg2!=plan_.sprg2){end("refused","competing-or-duplicate-entry");return;}
        // Consume the sole matching permit before guest writes. Equal frame
        // values on a second entry cannot masquerade as this DEC application.
        phase_=applying;
    }
    void applied(Snapshot s,Identity i){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return;
        const auto &p=plan_;if(phase_!=applying || !same(i) || s.pc!=p.entry.pc || s.msr!=p.entry.msr || s.srr0!=p.entry.srr0 ||
            s.srr1!=p.entry.srr1 || s.sprg[1]!=p.sprg1 || s.sprg[2]!=p.sprg2){end("refused","entry-readback");return;}
        phase_=entered;if(!log("entry","observed_pc=%08x observed_msr=%08x observed_srr0=%08x observed_srr1=%08x observed_sprg1=%08x observed_sprg2=%08x expected_pc=%08x expected_msr=%08x",
            s.pc,s.msr,s.srr0,s.srr1,s.sprg[1],s.sprg[2],p.entry.pc,p.entry.msr))return;
        pending_boundary.store(true);ns_dispatch_observe_arm(NS_DOBS_WP4_DEC_FRAME);
    }
    void boundary(uint32_t pc,Identity i){
        std::lock_guard<std::mutex> guard(mutex_);if(!pending_boundary.load())return;
        if(phase_!=entered || !same(i)||pc!=target_){end("refused","first-handler-boundary");return;}
        phase_=handler;pending_boundary.store(false);log("handler-boundary","pc=%08x execution=not-yet-observed direct_chain_interiors=unmeasured",pc);
    }
    uint64_t rfi_before(Snapshot s,Identity i,uint32_t opcode,uint32_t next_pc,uint32_t next_msr,bool fast){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return 0;
        if(phase_!=handler || !same(i)||opcode!=0x4c000064u){end("refused","rfi-owner-scope-sequence");return 0;}
        phase_=rfi_pending;expected_pc_=next_pc;expected_msr_=next_msr;++token_;
        if(!log("rfi-operands","pc=%08x opcode=%08x srr0=%08x srr1=%08x old_msr=%08x expected_pc=%08x expected_msr=%08x path=%s execution=actual-rfi",
            s.pc,opcode,s.srr0,s.srr1,s.msr,next_pc,next_msr,fast?"fast":"slow"))return 0;return token_;
    }
    void rfi_after(uint64_t token,Snapshot s,Context c,Identity i){
        std::lock_guard<std::mutex> guard(mutex_);if(!active.load())return;
        if(!token || phase_!=rfi_pending || token!=token_ || !same(i)){end("refused","rfi-token-scope");return;}
        bank("rfi-committed",s);if(!active.load())return;
        if(s.pc!=expected_pc_ || s.msr!=expected_msr_){end("refused","rfi-readback");return;}
        const bool same_context=context_.readable && c.readable && context_.kdp==c.kdp && context_.tcb==c.tcb &&
            context_.cb==c.cb && context_.tcb_cb==c.tcb_cb && s.pc==interrupted_.pc;
        uint32_t diff=0;for(unsigned n=0;n<32;++n)if(s.gpr[n]!=interrupted_.gpr[n])diff|=uint32_t(1)<<n;
        log("raw-differences","gpr_mask=%08x lr_xor=%08x ctr_xor=%08x cr_xor=%08x xer_xor=%08x msr_xor=%08x kdp=%08x active_tcb=%08x active_cb=%08x tcb_cb=%08x readable=%u same_context=%u register_policy=unmeasured",
            diff,s.lr^interrupted_.lr,s.ctr^interrupted_.ctr,s.cr^interrupted_.cr,s.xer^interrupted_.xer,s.msr^interrupted_.msr,
            c.kdp,c.tcb,c.cb,c.tcb_cb,unsigned(c.readable),unsigned(same_context));
        end(same_context?"same-context-immediate-commit-observed":"unmeasured",same_context?"raw-only-no-dec-oracle":"changed-or-unreadable-context");
    }
    void stop(const char *reason){std::lock_guard<std::mutex> guard(mutex_);if(active.load())end("unmeasured",reason);}
};
Core &core();Identity identity(const powerpc_registers *);
void init();void begin(const powerpc_registers *);void applied(const powerpc_registers *);
void boundary_active(const powerpc_registers *,uint32_t);
uint64_t rfi_before_active(const powerpc_registers *,RfiOperands);
void rfi_after_active(uint64_t,const powerpc_registers *);
inline void ns_wp4_dec_boundary(const powerpc_registers *r,uint32_t pc){if(pending_boundary.load(std::memory_order_relaxed))boundary_active(r,pc);}
}
#endif
