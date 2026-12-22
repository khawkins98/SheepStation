#include "ns_selector12_normalize.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace ns_selector12_normalize;
static uint32_t base=0x2c9ff0,F=0x10000,first=4,count=3,desc=0x20000; static bool fail,hash_fail,hash_bad;
static int r32(uint32_t a,uint32_t*v){if(a==0x1804)*v=base+0x6a6e;else if(a==0x570)*v=base+0x4ba8;else if(fail)return 0;else if(a==F-12)*v=first;else if(a==F-8)*v=count;else if(a==F-4)*v=desc;else return 0;return 1;}
static int r8(uint32_t a,uint8_t*v){if(a>=base&&a<base+64){if(hash_fail)return 0;static const uint8_t tail[4]={111,120,178,192};*v=a-base<60?0:tail[a-base-60];if(hash_bad&&a==base+17)*v^=1;return 1;}if(fail||a!=desc+0x49)return 0;*v=1;return 1;}
static Arch ar(uint32_t a7=0x8000){Arch a;memset(&a,0,sizeof a);a.a[6]=F;a.a[7]=a7;a.a[0]=0x123;a.a[1]=0x456;a.sr=0x2000;return a;}
static void hit(Recorder&r,uint32_t tok,Arch a){r.observe(base+tok,a,r32,r8);}
static bool report_has(Recorder&r,const char*needle){FILE*f=tmpfile();assert(f);r.report(f);fflush(f);rewind(f);char b[8192];size_t n=fread(b,1,sizeof(b)-1,f);b[n]=0;fclose(f);return strstr(b,needle)!=0;}
int main(){Recorder auth_fail;hash_fail=true;assert(!auth_fail.derive(r32,r8));assert(report_has(auth_fail,"identity_read_fail=1")&&report_has(auth_fail,"liveness=0 read_fail=1 close_chain="));hash_fail=false;Recorder auth_bad;hash_bad=true;assert(!auth_bad.derive(r32,r8));assert(report_has(auth_bad,"identity_mismatch=1")&&report_has(auth_bad,"liveness=0 read_fail=1 close_chain="));hash_bad=false;Recorder r;Arch a=ar();r.observe(1,a,r32,r8);assert(r.depth()==0);assert(r.derive(r32,r8));

	// PC+2 boundaries: 0/1 cannot underflow, and the token at base+extent
	// names the final in-payload instruction rather than an outside transition.
	Recorder bounds;assert(bounds.derive(r32,r8));bounds.observe(0,a,r32,r8);bounds.observe(1,a,r32,r8);bounds.observe(base+EXTENT,a,r32,r8);assert(bounds.depth()==0);
	hit(bounds,WRAP,a);hit(bounds,WRAP,a);hit(bounds,WRAP,a);hit(bounds,ENTRY,a);bounds.observe(base+EXTENT,a,r32,r8);assert(bounds.depth()==1);
	hit(bounds,WRAP_RTS_READY,a);assert(bounds.depth()==0);
	assert(report_has(bounds,"entries_total=1")&&report_has(bounds,"completed_total=1"));
	Recorder trims;assert(trims.derive(r32,r8));first=10;count=20;hit(trims,WRAP,a);hit(trims,ENTRY,a);hit(trims,HELPER_PRETRIM,a);first=11;count=18;hit(trims,POST_TRIM,a);hit(trims,WRAP_RTS_READY,a);const Gen*tg=trims.latest();assert(tg&&tg->helper_first==10&&tg->helper_count==20&&tg->norm_first==11&&tg->norm_count==18);
	first=4;count=3;
	// An intervening transition makes the same wrapper token genuine again,
	// preserving recursive same-PC calls rather than globally de-duplicating it.
	Recorder recursive;assert(recursive.derive(r32,r8));hit(recursive,WRAP,a);hit(recursive,ENTRY,a);recursive.observe(base+0x1200,a,r32,r8);hit(recursive,WRAP,ar(0x7000));hit(recursive,ENTRY,ar(0x7000));assert(recursive.depth()==2);hit(recursive,WRAP_RTS_READY,ar(0x7000));recursive.observe(base+0x1200,a,r32,r8);hit(recursive,WRAP_RTS_READY,a);assert(recursive.depth()==0);
	// Outcome 7 (fully paired/equal candidate), including callback mix and
	// forward progress through the direction-1 loop.
 hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));a.d[0]=0;hit(r,HELPER_PRETRIM,a);hit(r,POST_TRIM,a);hit(r,DIR1,a);
 hit(r,CB1,a);hit(r,LOOP1,a);a.d[0]=1;hit(r,CB1,a);first++;count--;hit(r,LOOP1,a);hit(r,FE8,a);hit(r,FE9B,a);
 a.d[6]=0;hit(r,COMMON_EXIT,a);hit(r,WORKER_RTS_FETCH,a);hit(r,WRAP_RTS_READY,ar(0x7000));assert(r.depth()==1); // wrong A7
 hit(r,WRAP_RTS_READY,ar());assert(r.depth()==0&&r.completed()==1);const Gen*g=r.latest();assert(g&&g->norm&&g->dir1&&g->loops==2&&!g->bad_progress&&g->cb_zero==1&&g->cb_nonzero==1&&g->fe0a8==1&&g->fe0a9==1&&g->exit&&g->rts);
	assert(g->arg_sum==0x579&&g->norm_first==4&&g->norm_count==3&&g->first==5&&g->count==2);
	// Outcome 1: helper reject takes the common return with no normalization.
 hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));a.d[0]=0xffffffce;hit(r,HELPER_PRETRIM,a);a.d[6]=0x12345678;hit(r,COMMON_EXIT,a);hit(r,WORKER_RTS_FETCH,a);hit(r,WRAP_RTS_READY,ar());assert(r.latest()->helper_status==0xffffffce&&r.latest()->exit_status==0x12345678&&!r.latest()->norm);
	// Outcome 2: a normalization read failure is loud, never forged.
 fail=true;hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));hit(r,POST_TRIM,a);hit(r,WRAP_RTS_READY,ar());fail=false;
	assert(report_has(r,"read_fail=3"));
	// Outcomes 3/4: direction zero and corrupt/non-unit loop progress.
	first=10;count=5;hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));hit(r,POST_TRIM,a);hit(r,DIR0,a);hit(r,LOOP0,a);hit(r,CB0,a);first+=2;count-=1;hit(r,LOOP0,a);hit(r,WRAP_RTS_READY,ar());assert(r.latest()->dir_seen&&r.latest()->dir1==false&&r.latest()->bad_progress);
	// Outcome 6: worker return without wrapper return remains visibly active;
	// an unrelated A7 cannot close it.
	hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));hit(r,COMMON_EXIT,a);hit(r,WORKER_RTS_FETCH,a);hit(r,WRAP_RTS_READY,ar(0xdead));assert(r.depth()==1);hit(r,WRAP_RTS_READY,ar());assert(r.depth()==0);
	Recorder incomplete;assert(incomplete.derive(r32,r8));hit(incomplete,WRAP,a);hit(incomplete,ENTRY,ar(0x7ff4));assert(report_has(incomplete,"INCOMPLETE")&&!report_has(incomplete,"NON-MEASUREMENT"));
	// Invalid frame and wrapping descriptor pointers are rejected before reads.
	Recorder badptr;assert(badptr.derive(r32,r8));Arch low=ar();low.a[6]=8;hit(badptr,WRAP,a);hit(badptr,ENTRY,low);hit(badptr,POST_TRIM,low);assert(report_has(badptr,"read_fail=3"));
	desc=0xfffffff0u;Recorder wrapdesc;assert(wrapdesc.derive(r32,r8));hit(wrapdesc,WRAP,a);hit(wrapdesc,ENTRY,ar(0x7ff4));hit(wrapdesc,POST_TRIM,a);assert(report_has(wrapdesc,"read_fail=1"));desc=0x20000;
	// Outcome 5 is represented by the independent callback/FE8/FE9 counters
	// asserted in the successful generation above.
 for(int i=0;i<10;i++){hit(r,WRAP,a);hit(r,ENTRY,ar(0x7ff4));hit(r,WRAP_RTS_READY,ar());}assert(r.completed()==HIST_CAP);
	assert(report_has(r,"entries_total=15")&&report_has(r,"completed_total=15")&&report_has(r,"retained=8")&&report_has(r,"dropped=7"));
	assert(report_has(r,"FIRST-ENTRY-SNAPSHOT gen=1"));
 Recorder ov;assert(ov.derive(r32,r8));for(int i=0;i<ACTIVE_CAP+1;i++){hit(ov,WRAP,a);ov.observe(base+0x1200,a,r32,r8);}hit(ov,WRAP_RTS_READY,a);assert(ov.depth()==ACTIVE_CAP); // overflow owner pinned
	assert(report_has(ov,"active_overflow=1")&&report_has(ov,"overflow_depth=0"));
	// The oracle relationship starts only after selector 13 returns. A prior
	// selector-12 is untagged; duplicate return samples arm once; unrelated
	// external tokens preserve the marker. A nested selector-12 may complete
	// first without stealing the tagged outer generation's final record.
	Recorder post;assert(post.derive(r32,r8));hit(post,WRAP,a);hit(post,ENTRY,a);hit(post,WRAP_RTS_READY,a);
	hit(post,SEL13_RETURN,a);hit(post,SEL13_RETURN,a);post.observe(0x07e13532,a,r32,r8);
	hit(post,WRAP,a);hit(post,ENTRY,a);post.observe(base+0x1200,a,r32,r8);
	// A handler-looking transition before the wrapper return is unrelated and
	// must neither advance the tagged owner nor diagnose its A7.
	hit(post,HANDLER_RESUME,ar(0xdead));
	hit(post,WRAP,ar(0x7000));hit(post,ENTRY,ar(0x7000));Arch inner=ar(0x7000);inner.d[6]=0x11;hit(post,COMMON_EXIT,inner);hit(post,WRAP_RTS_READY,inner);
	post.observe(base+0x1200,a,r32,r8);hit(post,HELPER_PRETRIM,a);a.d[6]=0x22;hit(post,COMMON_EXIT,a);hit(post,WORKER_RTS_FETCH,a);hit(post,WRAP_RESUME,ar(0x7ff8));hit(post,WRAP_RTS_READY,a);hit(post,HANDLER_RESUME,ar(0x8004));hit(post,HANDLER_RTS_READY,ar(0x8006));post.observe(0x07e13532,ar(0x800a),r32,r8);
	hit(post,0x4728,a);hit(post,0x4740,a);hit(post,0x4f9c,a);hit(post,0x3aec,a);
	hit(post,0x4fa4,a);hit(post,0x3b4c,a);hit(post,0x783c,a);
	assert(report_has(post,"COMPLETE gen=1 post_sel13=0"));
	assert(report_has(post,"POST-SEL13-ENTRY-SNAPSHOT gen=2 post_sel13=1"));
	assert(report_has(post,"POST-SEL13-FINAL gen=2 post_sel13=1")&&report_has(post,"exit_status=00000022")&&report_has(post,"external=1/07e13532/0000800a"));
	assert(report_has(post,"[SEL12-TAIL] seq=1 domain=EXTERNAL")&&report_has(post,"semantic=FIRST_EXTERNAL"));
	assert(report_has(post,"semantic=STARTVM_SUCCESS_STORE")&&report_has(post,"semantic=INTERRUPT22")&&report_has(post,"semantic=INTERRUPT26"));
	assert(report_has(post,"semantic=DEFER_SEL0")&&report_has(post,"semantic=DEFER_SEL1"));
	assert(report_has(post,"semantic=ACQUIRE")&&report_has(post,"semantic=RELEASE")&&report_has(post,"wrong_a7=0"));
	assert(report_has(post,"[SEM-LANDMARK-ARM] event_id=resume-783a identity=ptch420:7c20:d5e69250 base=authenticated postpublish=1 anchor=ptch420-post-selector13 liveness=1 read_fail=0 close_chain=defer0-acquire-defer1-release-resume783a closed=1 overflow=0 pc_convention=r24-pc-plus-2"));
	assert(report_has(post,"[SEM-LANDMARK] seq=1 event_id=selector12-helper-result hits=1 first"));
	assert(!report_has(post,"[SEM-LANDMARK-ARM] event_id=selector12-worker-rts-fetch"));
	assert(report_has(post,"[SEM-LANDMARK] seq=2 event_id=selector12-wrapper-rts-ready hits=1 first"));
	assert(report_has(post,"[SEM-LANDMARK] seq=3 event_id=continuation-first-outside hits=1 first"));
	assert(report_has(post,"[SEM-LANDMARK] seq=4 event_id=interrupt-service hits=2 first route=22"));
	assert(report_has(post,"semantic=INTERRUPT22 route=22")&&report_has(post,"semantic=INTERRUPT26 route=26"));
	assert(report_has(post,"[SEM-LANDMARK] seq=6 event_id=defer-selector0 hits=1 first")&&report_has(post,"[SEM-LANDMARK] seq=7 event_id=critical-acquire hits=1 first"));
	assert(report_has(post,"[SEM-LANDMARK] seq=8 event_id=defer-selector1 hits=1 first")&&report_has(post,"[SEM-LANDMARK] seq=9 event_id=critical-release hits=1 first")&&report_has(post,"[SEM-LANDMARK] seq=10 event_id=resume-783a hits=1 first"));
	// A wrong phase A7 is loud and cannot advance; a correct retry can. Fill
	// the first-N tail with alternating genuine transitions and prove it freezes.
	Recorder capped;assert(capped.derive(r32,r8));hit(capped,SEL13_RETURN,a);hit(capped,WRAP,a);hit(capped,ENTRY,a);hit(capped,WRAP_RESUME,ar(0xdead));hit(capped,WRAP_RESUME,ar(0x7ff8));hit(capped,WRAP_RTS_READY,a);hit(capped,HANDLER_RESUME,ar(0x8004));hit(capped,HANDLER_RTS_READY,ar(0x8006));capped.observe(0x70000000,ar(0x800a),r32,r8);
	for(unsigned i=0;i<TAIL_CAP;i++)capped.observe(0x70000002+(i&1)*2,ar(),r32,r8);
	assert(report_has(capped,"wrong_a7=1")&&report_has(capped,"tail=4096/4096")&&report_has(capped,"tail_overflow=1"));
	assert(report_has(capped,"event_id=resume-783a identity=ptch420:7c20:d5e69250 base=authenticated postpublish=1 anchor=ptch420-post-selector13 liveness=1 read_fail=0 close_chain=defer0-acquire-defer1-release-resume783a closed=0 overflow=1"));
	assert(report_has(capped,"[SEM-LANDMARK] seq=1 event_id=selector12-wrapper-rts-ready hits=1 first"));
	Recorder order;assert(order.derive(r32,r8));hit(order,SEL13_RETURN,a);hit(order,WRAP,a);hit(order,ENTRY,a);hit(order,WRAP_RTS_READY,a);hit(order,HANDLER_RESUME,ar(0x8004));hit(order,HANDLER_RTS_READY,ar(0x8006));order.observe(0x70000000,ar(0x800a),r32,r8);hit(order,0x783c,a);assert(report_has(order,"event_id=resume-783a identity=ptch420:7c20:d5e69250 base=authenticated postpublish=1 anchor=ptch420-post-selector13 liveness=1 read_fail=0 close_chain=defer0-acquire-defer1-release-resume783a closed=0 overflow=0"));
 Recorder rel;base=0x300000;assert(rel.derive(r32,r8));assert(rel.base()==base);puts("test_ns_selector12_normalize: PASS");}
