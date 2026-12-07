#ifndef NS_SELECTOR12_NORMALIZE_H
#define NS_SELECTOR12_NORMALIZE_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace ns_selector12_normalize {
enum { EXTENT=0x7c20, ACTIVE_CAP=16, HIST_CAP=8, TAIL_CAP=4096,
       IDENTITY_FNV=0xd5e69250 };
// These are r24 offsets (executed 68k PC + 2). observe() converts r24 to an
// executed-PC offset once, so each comparison deliberately subtracts 2 once.
enum { WRAP=0x4ca8, ENTRY=0x1100, HELPER_PRETRIM=0x1132, POST_TRIM=0x115e,
       DIR0=0x1166, DIR1=0x118e, LOOP0=0x1186, LOOP1=0x11bc,
       CB0=0x1170, CB1=0x1198, FE9A=0x117c, FE9B=0x11a4, FE8=0x11b2,
       COMMON_EXIT=0x11c2, WORKER_RTS_FETCH=0x11cc,
       WRAP_RESUME=0x4cb0, WRAP_RTS_READY=0x4cb2,
       HANDLER_RESUME=0x4bc4, HANDLER_RTS_READY=0x4bc6,
       SEL13_RETURN=0x4c58 };
enum Semantic { SEM_OTHER, SEM_FIRST_EXTERNAL, SEM_STARTVM_UNMASK_RETURN,
 SEM_STARTVM_SUCCESS_STORE, SEM_INTERRUPT22, SEM_INTERRUPT26,
 SEM_DEFER_ENTRY, SEM_DEFER_SEL0, SEM_DEFER_SEL1_COMPARE, SEM_DEFER_SEL1,
 SEM_ACQUIRE, SEM_RELEASE };
enum Landmark { LM_HELPER_RESULT, LM_WRAPPER_RTS_READY, LM_FIRST_OUTSIDE,
 LM_INTERRUPT_SERVICE, LM_DEFER_SEL0, LM_ACQUIRE,
 LM_DEFER_SEL1, LM_RELEASE, LM_RESUME_783A, LM_COUNT };
typedef int (*Read32)(uint32_t,uint32_t*); typedef int (*Read8)(uint32_t,uint8_t*);
struct Arch { uint32_t d[8],a[8]; uint16_t sr; };
struct Tail { uint32_t seq,r24,executed,offset; uint8_t payload,semantic; };
struct Gen {
 uint64_t id; uint32_t wrap_a7,worker_a7,fp,arg0,arg1,arg_sum,first,count,helper_first,helper_count,norm_first,norm_count,desc,external_r24,external_a7;
 uint16_t sr; uint32_t helper_status,exit_status; uint8_t desc49; uint32_t valid;
 uint32_t loops,cb_zero,cb_nonzero,fe0a8,fe0a9; bool post_sel13,entry,helper,norm,dir_seen,dir1,exit,rts,wrap_resume,wrap_rts,handler_resume,handler_rts,external,bad_progress;
};
class Recorder {
public:
 Recorder(){reset();} void reset(){memset(this,0,sizeof *this);}
 bool derive(Read32 rd,Read8 rb){uint32_t a=0,b=0;++derive_; if(!rd||!rd(0x1804,&a)||!rd(0x0570,&b)||a<0x6a6e||b<0x4ba8)return false;
  uint32_t aa=a-0x6a6e,bb=b-0x4ba8; if(!aa||aa!=bb||(uint64_t)aa+EXTENT>0x100000000ULL){++reject_;return false;}
  uint32_t hash=2166136261u;for(unsigned i=0;i<64;++i){uint8_t v;if(!rb||!rb(aa+i,&v)){++identity_read_fail_;return false;}hash=(hash^v)*16777619u;}
  identity_hash_=hash;if(hash!=IDENTITY_FNV){++identity_mismatch_;return false;}base_=aa;armed_=true;return true;}
 void observe(uint32_t r24,const Arch&a,Read32 r32,Read8 r8){if(!armed_)return;postpublish_observed_=true;if(r24<2)return;
  // Match r24stream's event identity: repeated host observations of one r24
  // are one 68k transition. Any intervening r24, including outside payload,
  // re-arms the same token for a genuine recursive call or loop backedge.
  if(have_last_&&r24==last_r24_)return;have_last_=true;last_r24_=r24;
  uint32_t executed=r24-2,o=executed-base_;bool in_payload=o<EXTENT;
  Gen*g=top();
  if(g&&g->post_sel13&&g->handler_rts&&!g->external&&!in_payload){
   if(a.a[7]!=g->wrap_a7+10){++wrong_a7_;have_last_=false;return;}
   g->external=true;g->external_r24=r24;g->external_a7=a.a[7];tail_active_=true;landmark(LM_FIRST_OUTSIDE,0);tail_add(r24,executed,o,false,SEM_FIRST_EXTERNAL);finish();return;}
  if(tail_active_)tail_add(r24,executed,o,in_payload,semantic(o,in_payload));
  if(!in_payload)return;
  if(o==SEL13_RETURN-2&&!post_assigned_){post_pending_=true;return;}
  if(overflow_depth_){if(o==WRAP-2)++overflow_depth_;else if(o==WRAP_RTS_READY-2)--overflow_depth_;return;}
  if(o==WRAP-2){push(a);return;} g=top(); if(!g)return;
  if(o==ENTRY-2){if(!g->entry){++entries_total_;g->entry=true;}g->worker_a7=a.a[7];g->fp=a.a[6];g->arg0=a.a[0];g->arg1=a.a[1];g->arg_sum=a.a[0]+a.a[1];g->sr=a.sr;if(!first_entered_have_){first_entered_=*g;first_entered_have_=true;}if(g->post_sel13&&!post_entry_have_){post_entry_=*g;post_entry_have_=true;}return;}
  if(!g->entry)return;
  if(o==HELPER_PRETRIM-2){g->helper=true;g->helper_status=a.d[0];read(g,a,r32,r8);g->helper_first=g->first;g->helper_count=g->count;if(g->post_sel13)landmark(LM_HELPER_RESULT,0);return;}
  if(o==POST_TRIM-2){g->norm=true;read(g,a,r32,r8);g->norm_first=g->first;g->norm_count=g->count;return;}
  if(o==DIR0-2||o==DIR1-2){g->dir_seen=true;g->dir1=o==DIR1-2;return;}
  if(o==LOOP0-2||o==LOOP1-2){progress(g,a,r32);return;}
  if(o==CB0-2||o==CB1-2){if((uint8_t)a.d[0])++g->cb_nonzero;else ++g->cb_zero;return;}
  if(o==FE8-2){++g->fe0a8;return;} if(o==FE9A-2||o==FE9B-2){++g->fe0a9;return;}
  if(o==COMMON_EXIT-2){g->exit=true;g->exit_status=a.d[6];return;} if(o==WORKER_RTS_FETCH-2){g->rts=true;return;}
  if(o==WRAP_RESUME-2){if(g->post_sel13&&a.a[7]!=g->wrap_a7-8){++wrong_a7_;have_last_=false;return;}g->wrap_resume=true;return;}
  if(o==WRAP_RTS_READY-2){if(a.a[7]!=g->wrap_a7){++wrong_a7_;have_last_=false;return;}g->wrap_rts=true;if(g->post_sel13)landmark(LM_WRAPPER_RTS_READY,0);else finish();return;}
  if(g->post_sel13&&g->wrap_rts&&o==HANDLER_RESUME-2){if(a.a[7]!=g->wrap_a7+4){++wrong_a7_;have_last_=false;return;}g->handler_resume=true;return;}
  if(g->post_sel13&&g->handler_resume&&o==HANDLER_RTS_READY-2){if(a.a[7]!=g->wrap_a7+6){++wrong_a7_;have_last_=false;return;}g->handler_rts=true;return;}
 }
 uint32_t base()const{return base_;} unsigned depth()const{return depth_;} unsigned completed()const{return hist_n_;}
 const Gen*latest()const{return hist_n_?&hist_[(hist_next_+HIST_CAP-1)%HIST_CAP]:0;}
 void report(FILE*f)const{fprintf(f,"[SEL12-NORM] armed=%u base=%08x identity_hash=%08x identity_read_fail=%u identity_mismatch=%u depth=%u overflow_depth=%u entries_total=%llu completed_total=%llu retained=%u dropped=%u active_overflow=%u wrong_a7=%u read_fail=%u post_pending=%u post_assigned=%u tail=%u/%u tail_overflow=%u\n",armed_,base_,identity_hash_,identity_read_fail_,identity_mismatch_,depth_,overflow_depth_,(unsigned long long)entries_total_,(unsigned long long)completed_total_,hist_n_,dropped_,active_overflow_,wrong_a7_,read_fail_,post_pending_,post_assigned_,tail_n_,TAIL_CAP,tail_overflow_);
  // Emit every arm before any positive. A reached row retains its own
  // liveness even when an unclosed/overflowed tail makes later absences
  // non-measurements; only closed=1,overflow=0 authenticates a negative.
  const unsigned poisoned=read_fail_||identity_read_fail_||identity_mismatch_||!armed_||identity_hash_!=IDENTITY_FNV;
  for(unsigned n=0;n<LM_COUNT;++n)fprintf(f,"[SEM-LANDMARK-ARM] event_id=%s identity=%s base=%s postpublish=%u anchor=ptch420-post-selector13 liveness=%u read_fail=%u close_chain=defer0-acquire-defer1-release-resume783a closed=%u overflow=%u pc_convention=r24-pc-plus-2\n",lm_name(n),armed_&&identity_hash_==IDENTITY_FNV?"ptch420:7c20:d5e69250":"unavailable",armed_?"authenticated":"unavailable",postpublish_observed_,post_entry_have_,poisoned?1:0,closed_,tail_overflow_?1:0);
  for(unsigned n=0;n<LM_COUNT;++n)if(lm_hits_[n])fprintf(f,"[SEM-LANDMARK] seq=%llu event_id=%s hits=%u first%s%s\n",(unsigned long long)lm_first_[n],lm_name(n),lm_hits_[n],lm_route_[n]?" route=":"",lm_route_[n]?(lm_route_[n]==22?"22":"26"):"");
  if(!entries_total_)fprintf(f,"[SEL12-NORM] NON-MEASUREMENT: no selector-12 worker entry observed\n");
  for(unsigned n=0;n<hist_n_;++n)print(f,hist_[(hist_next_+HIST_CAP-hist_n_+n)%HIST_CAP],"COMPLETE");
  for(unsigned n=0;n<depth_;++n)if(active_[n].entry)print(f,active_[n],"INCOMPLETE");
  if(first_entered_have_)print(f,first_entered_,"FIRST-ENTRY-SNAPSHOT");
  if(post_entry_have_)print(f,post_entry_,"POST-SEL13-ENTRY-SNAPSHOT");
  if(post_final_have_)print(f,post_final_,"POST-SEL13-FINAL");
  for(unsigned n=0;n<tail_n_;++n){const Tail&t=tail_[n];unsigned route=t.semantic==SEM_INTERRUPT22?22:t.semantic==SEM_INTERRUPT26?26:0;fprintf(f,"[SEL12-TAIL] seq=%u domain=%s r24=%08x executed=%08x offset=%s%08x semantic=%s%s%s\n",t.seq,t.payload?"PAYLOAD":"EXTERNAL",t.r24,t.executed,t.payload?"+":"run-local:",t.payload?t.offset:t.executed,sem_name(t.semantic),route?" route=":"",route?(route==22?"22":"26"):"");}}
private:
	static const char*sem_name(unsigned s){static const char*const n[]={"OTHER","FIRST_EXTERNAL","STARTVM_UNMASK_RETURN","STARTVM_SUCCESS_STORE","INTERRUPT22","INTERRUPT26","DEFER_ENTRY","DEFER_SEL0","DEFER_SEL1_COMPARE","DEFER_SEL1","ACQUIRE","RELEASE"};return s<sizeof(n)/sizeof(n[0])?n[s]:"INVALID";}
	static const char*lm_name(unsigned n){static const char*const v[]={"selector12-helper-result","selector12-wrapper-rts-ready","continuation-first-outside","interrupt-service","defer-selector0","critical-acquire","defer-selector1","critical-release","resume-783a"};return n<LM_COUNT?v[n]:"invalid";}
	static unsigned semantic(uint32_t o,bool p){if(!p)return SEM_OTHER;if(o==0x7838)return SEM_STARTVM_UNMASK_RETURN;if(o==0x783a)return SEM_STARTVM_SUCCESS_STORE;if(o==0x4726)return SEM_INTERRUPT22;if(o==0x473e)return SEM_INTERRUPT26;if(o==0x4f96)return SEM_DEFER_ENTRY;if(o==0x4f9a)return SEM_DEFER_SEL0;if(o==0x4f9c)return SEM_DEFER_SEL1_COMPARE;if(o==0x4fa2)return SEM_DEFER_SEL1;if(o==0x3aea)return SEM_ACQUIRE;if(o==0x3b4a)return SEM_RELEASE;return SEM_OTHER;}
	void landmark(unsigned n,unsigned route){if(n>=LM_COUNT)return;++landmark_seq_;if(!lm_hits_[n])lm_first_[n]=landmark_seq_;++lm_hits_[n];if(route&&!lm_route_[n])lm_route_[n]=route;advance_close(n);}
	void advance_close(unsigned n){if(n==LM_DEFER_SEL0){close_phase_=1;return;}if(n==LM_ACQUIRE&&close_phase_==1){close_phase_=2;return;}if(n==LM_DEFER_SEL1&&close_phase_==2){close_phase_=3;return;}if(n==LM_RELEASE&&close_phase_==3){close_phase_=4;return;}if(n==LM_RESUME_783A&&close_phase_==4){closed_=true;return;}if(n==LM_ACQUIRE||n==LM_DEFER_SEL1||n==LM_RELEASE||n==LM_RESUME_783A)close_phase_=0;}
	void tail_add(uint32_t r24,uint32_t ex,uint32_t o,bool p,unsigned s){if(tail_n_==TAIL_CAP){++tail_overflow_;return;}Tail&t=tail_[tail_n_];t.seq=tail_n_+1;t.r24=r24;t.executed=ex;t.offset=p?o:0;t.payload=p;t.semantic=(uint8_t)s;++tail_n_;if(s==SEM_INTERRUPT22)landmark(LM_INTERRUPT_SERVICE,22);else if(s==SEM_INTERRUPT26)landmark(LM_INTERRUPT_SERVICE,26);else if(s==SEM_DEFER_SEL0)landmark(LM_DEFER_SEL0,0);else if(s==SEM_ACQUIRE)landmark(LM_ACQUIRE,0);else if(s==SEM_DEFER_SEL1)landmark(LM_DEFER_SEL1,0);else if(s==SEM_RELEASE)landmark(LM_RELEASE,0);else if(s==SEM_STARTVM_SUCCESS_STORE)landmark(LM_RESUME_783A,0);}
	static void print(FILE*f,const Gen&g,const char*state){fprintf(f,"[SEL12-NORM] %s gen=%llu post_sel13=%u args=%08x/%08x sum32=%08x helper=%u helper_status=%08x pretrim=%08x/%08x posttrim=%u/%08x/%08x/%08x final=%08x/%08x desc49=%02x valid=%x dir_seen/dir=%u/%u loops=%u cb=%u/%u fe0a8=%u fe0a9=%u bad_progress=%u common_exit=%u exit_status=%08x worker_rts_fetch=%u wrap_resume/ready=%u/%u handler_resume/ready=%u/%u external=%u/%08x/%08x\n",state,(unsigned long long)g.id,g.post_sel13,g.arg0,g.arg1,g.arg_sum,g.helper,g.helper_status,g.helper_first,g.helper_count,g.norm,g.norm_first,g.norm_count,g.desc,g.first,g.count,g.desc49,g.valid,g.dir_seen,g.dir1,g.loops,g.cb_zero,g.cb_nonzero,g.fe0a8,g.fe0a9,g.bad_progress,g.exit,g.exit_status,g.rts,g.wrap_resume,g.wrap_rts,g.handler_resume,g.handler_rts,g.external,g.external_r24,g.external_a7);}
 void push(const Arch&a){++seq_;if(depth_>=ACTIVE_CAP){++active_overflow_;++overflow_depth_;return;}Gen&g=active_[depth_++];memset(&g,0,sizeof g);g.id=seq_;g.wrap_a7=a.a[7];if(post_pending_&&!post_assigned_){g.post_sel13=true;post_pending_=false;post_assigned_=true;}}
 Gen*top(){return depth_?&active_[depth_-1]:0;}
 void finish(){Gen g=active_[--depth_];if(g.post_sel13){post_final_=g;post_final_have_=true;}if(hist_n_==HIST_CAP){++dropped_;}else ++hist_n_;hist_[hist_next_]=g;hist_next_=(hist_next_+1)%HIST_CAP;++completed_total_;}
 void read(Gen*g,const Arch&a,Read32 rd,Read8 rb){uint32_t v;if(a.a[6]<12){read_fail_+=3;return;}if(rd&&rd(a.a[6]-12,&v)){g->first=v;g->valid|=1;}else++read_fail_;if(rd&&rd(a.a[6]-8,&v)){g->count=v;g->valid|=2;}else++read_fail_;if(rd&&rd(a.a[6]-4,&v)){g->desc=v;g->valid|=4;if(v<=0xffffffffu-0x49u&&rb&&rb(v+0x49,&g->desc49))g->valid|=8;else++read_fail_;}else++read_fail_;}
 void progress(Gen*g,const Arch&a,Read32 rd){uint32_t f,c;if(a.a[6]<12||!rd||!rd(a.a[6]-12,&f)||!rd(a.a[6]-8,&c)){++read_fail_;return;}if(g->loops&&(f!=g->first+1||c+1!=g->count))g->bad_progress=true;g->first=f;g->count=c;++g->loops;}
 bool armed_,postpublish_observed_,have_last_,first_entered_have_,post_pending_,post_assigned_,post_entry_have_,post_final_have_,tail_active_,closed_;uint32_t base_,last_r24_,identity_hash_;uint64_t derive_,reject_,seq_,entries_total_,completed_total_,landmark_seq_;unsigned identity_read_fail_,identity_mismatch_,depth_,overflow_depth_,hist_n_,hist_next_,dropped_,active_overflow_,wrong_a7_,read_fail_,tail_n_,tail_overflow_,close_phase_,lm_hits_[LM_COUNT],lm_route_[LM_COUNT];uint64_t lm_first_[LM_COUNT];Gen active_[ACTIVE_CAP],hist_[HIST_CAP],first_entered_,post_entry_,post_final_;Tail tail_[TAIL_CAP];
};}
#endif
