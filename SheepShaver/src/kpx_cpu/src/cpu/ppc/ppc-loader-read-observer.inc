/* Original Resource Manager synchronous Read, media v02.28 only.
 * The table entries own these preinstruction observations: Read has r24=a8,
 * r27=6008; the first post-trap BRA has r24=aa,r27=7400. This is NOT a
 * universal r24-2 conversion. The Write path joins at b2, so b2 is not used.
 * Request identity does not identify a guest allocation; lifetime stays UNKNOWN.
 * Dependencies are checked diagnostic reads/context and the output stream. */
#include "ns_loader_read_observer.h"
static int ns_loader_read_on;
struct NsLoaderReadLane { uint64_t issued=0,completed=0,refused_after=0,rows=0,printed=0,lost=0; };
struct NsLoaderReadState {
 NsLoaderReadLane lanes[2][3];
 uint64_t lane_slots[3]={};
 unsigned event_lane=0;
 uint64_t slots=0, non_target=0, candidates=0, issued=0, completed=0;
 uint64_t refused_issue=0, refused_after=0, unpaired=0, writes=0, unsupported=0;
 uint64_t rows=0, printed=0, lost=0, next=0;
 bool pending=false, incomplete=false, output_failed=false, capped=false, request_known=false;
 uintptr_t owner=0; uint64_t scope=0, token=0;
 unsigned depth=0, lane=0, bucket=0;
 uint64_t bucket_issued[2]={},bucket_completed[2]={},bucket_rows[2]={},bucket_printed[2]={},bucket_lost[2]={};
 bool bucket_incomplete[2]={};
 uint64_t mapping_generation=0; uint32_t frame[6]={};
 uint32_t pb=0, sp=0, a6=0, buffer=0, request=0, position=0;
 uint16_t ref=0, mode=0;
};
static NsLoaderReadState s_loader_read;
static FILE *ns_loader_read_output() { return stderr; }
// This supplemental stream identifies only the first evaluated outer refusal.
// It cannot authorize serving or classify unevaluated context/code predicates.
enum class NsLoaderReadAdmissionReason { None, Family, Opcode, R29, R27, Context, Code };
struct NsLoaderReadAdmissionDiagnostic {
 bool on=false, capped=false, output_failed=false;
 uint64_t attempts=0,printed=0,lost=0,original_cap_refused=0;
};
static NsLoaderReadAdmissionDiagnostic s_loader_read_admission;
static bool ns_loader_read_reject(bool failed,NsLoaderReadAdmissionReason reason,
 NsLoaderReadAdmissionReason *first)
{
 if (failed) *first=reason;
 return failed;
}
static void ns_loader_read_admission_reason(NsLoaderReadAdmissionReason reason,
 uint32_t pc,uint32_t lane)
{
 auto &d=s_loader_read_admission;
 if (!d.on) return;
 ++d.attempts;
 // The original row has already run. Its cap remains authoritative, and this
 // independent 16-attempt budget never consumes or extends the original budget.
 if (s_loader_read.bucket_rows[s_loader_read.bucket]>128u) {
  ++d.original_cap_refused; ++d.lost; return;
 }
 if (d.attempts>16u || d.output_failed) {
  d.capped=d.capped || d.attempts>16u; ++d.lost; return;
 }
 const char *names[]={"none","family","opcode","r29","r27","context","code"};
 const int n=fprintf(ns_loader_read_output(),
  "[LOADER-READ-ADMISSION] version=1 pc=%08x lane=%u first_failed=%s later_predicates=UNMEASURED\n",
  pc,lane,names[unsigned(reason)]);
 if (n<0 || fflush(ns_loader_read_output())!=0) { ++d.lost; d.output_failed=true; }
 else ++d.printed;
}
static void ns_loader_read_row(const char *kind, const char *reason,
 uint32_t pc, uint32_t actual=0, uint16_t result=0, uint32_t d0=0,
 uint16_t res_err=0, uint32_t final_position=0)
{
 auto &s=s_loader_read; ++s.rows; ++s.bucket_rows[s.bucket];
 auto &events=s.lanes[s.bucket][s.event_lane]; ++events.rows;
 if (s.bucket_rows[s.bucket]>128u) { ++s.lost; ++events.lost; ++s.bucket_lost[s.bucket]; s.bucket_incomplete[s.bucket]=s.incomplete=true; return; }
 char request_text[256]="request_fields=UNKNOWN";
 if (s.request_known) snprintf(request_text,sizeof(request_text),
  "pb=%08x buffer=%08x requested=%u refnum=%04x posmode=%04x issue_position=%08x",
  s.pb,s.buffer,s.request,s.ref,s.mode,s.position);
 char actual_text[24]="UNKNOWN",result_text[16]="UNKNOWN",d0_text[16]="UNKNOWN",res_text[16]="UNKNOWN",position_text[16]="UNKNOWN";
 if (!strncmp(kind,"READ-",5)) {
  snprintf(actual_text,sizeof(actual_text),"%u",actual);
  snprintf(result_text,sizeof(result_text),"%04x",result);
  snprintf(d0_text,sizeof(d0_text),"%08x",d0);
  snprintf(res_text,sizeof(res_text),"%04x",res_err);
  snprintf(position_text,sizeof(position_text),"%08x",final_position);
 }
 const int n=fprintf(ns_loader_read_output(),"[LOADER-READ] status=%s reason=%s "
  "invocation=%llu pc=%08x issue_lane=%u event_lane=%u bucket=%u selection=request-count-only %s "
  "actual=%s ioResult=%s d0=%s ResErr_before_store=%s "
  "return_position=%s request_continuity=UNKNOWN pairing=guarded-endpoints-only "
  "temporal_phase=UNKNOWN lifetime=UNKNOWN resource=UNKNOWN file_fork=UNKNOWN handle_master=UNKNOWN "
  "request_token_is_allocation_token=0\n",kind,reason,
  (unsigned long long)s.token,pc,s.lane,s.event_lane,s.bucket,request_text,actual_text,result_text,d0_text,
  res_text,position_text);
 if (n<0 || fflush(ns_loader_read_output())!=0) {
  ++s.lost; ++events.lost; ++s.bucket_lost[s.bucket]; s.bucket_incomplete[s.bucket]=s.incomplete=s.output_failed=true;
 } else { ++s.printed; ++events.printed; ++s.bucket_printed[s.bucket]; }
}
static void ns_loader_read_invalidate(const char *why,uint32_t pc)
{
 if (!s_loader_read.pending) return;
 s_loader_read.pending=false; ++s_loader_read.refused_after;
 ++s_loader_read.lanes[s_loader_read.bucket][s_loader_read.lane].refused_after;
 ns_loader_read_row("UNPAIRED/REENTRANT",why,pc);
}
static void ns_loader_read_summary()
{
 const auto &s=s_loader_read;
 fprintf(ns_loader_read_output(),"[LOADER-READ] SUMMARY slots=%llu non_target=%llu "
  "candidates=%llu issued=%llu completed=%llu refused_issue=%llu refused_after=%llu "
  "pending=%u unpaired=%llu writes=%llu unsupported=%llu rows=%llu printed=%llu "
  "lost=%llu incomplete=%u output_failed=%u capped=%u temporal_phase=UNKNOWN lifetime=UNKNOWN request_continuity=UNKNOWN coverage=%s "
  "native_resource_manager=UNSUPPORTED dynamic_recompiler=UNSUPPORTED\n",
  (unsigned long long)s.slots,(unsigned long long)s.non_target,
  (unsigned long long)s.candidates,(unsigned long long)s.issued,
  (unsigned long long)s.completed,(unsigned long long)s.refused_issue,
  (unsigned long long)s.refused_after,s.pending,(unsigned long long)s.unpaired,
  (unsigned long long)s.writes,(unsigned long long)s.unsupported,
  (unsigned long long)s.rows,(unsigned long long)s.printed,(unsigned long long)s.lost,
  s.incomplete,s.output_failed,s.capped,s.issued ? "EXACT-DR-TRANSACTIONS-ONLY":"UNSUPPORTED-LANE");
 for (unsigned w=0;w<2;++w) fprintf(ns_loader_read_output(),
  "[LOADER-READ] BUCKET bucket=%u selection=%s issued=%llu completed=%llu rows=%llu printed=%llu lost=%llu incomplete=%u resource=UNKNOWN\n",
  w,w?"requested58192":"other",
  (unsigned long long)s.bucket_issued[w],(unsigned long long)s.bucket_completed[w],
  (unsigned long long)s.bucket_rows[w],(unsigned long long)s.bucket_printed[w],
  (unsigned long long)s.bucket_lost[w],s.bucket_incomplete[w]);
 for (unsigned w=0;w<2;++w) for (unsigned lane=0;lane<3;++lane) {
  const auto &l=s.lanes[w][lane];
  fprintf(ns_loader_read_output(),"[LOADER-READ] LANE bucket=%u lane=%u slots_all_buckets=%llu issued=%llu completed=%llu refused_after=%llu pending=%u rows=%llu printed=%llu lost=%llu\n",
   w,lane,(unsigned long long)s.lane_slots[lane],(unsigned long long)l.issued,
   (unsigned long long)l.completed,(unsigned long long)l.refused_after,
   s.pending && s.bucket==w && s.lane==lane,
   (unsigned long long)l.rows,(unsigned long long)l.printed,(unsigned long long)l.lost);
 }
 if (s_loader_read_admission.on) {
  const auto &d=s_loader_read_admission;
  fprintf(ns_loader_read_output(),"[LOADER-READ-ADMISSION] SUMMARY version=1 attempts=%llu printed=%llu lost=%llu cap=16 capped=%u output_failed=%u original_cap_refused=%llu first_failure_only=1\n",
   (unsigned long long)d.attempts,(unsigned long long)d.printed,(unsigned long long)d.lost,
   d.capped,d.output_failed,(unsigned long long)d.original_cap_refused);
 }
 // A missing/failed summary is UNPRINTED, never a measured zero.
 fflush(ns_loader_read_output());
}
static void ns_loader_read_init(const char *provided=nullptr)
{
 static bool initialized=false;
 if (initialized) return;
 initialized=true;
 const char *e=provided?provided:getenv("NS_LOADER_READ_OBSERVE");
 if (!e || strcmp(e,"1")) return;
 ns_loader_read_on=1; atexit(ns_loader_read_summary);
 const char *verify=getenv("NS_JIT_VERIFY");
 if (verify && *verify=='1') {
  ns_loader_read_on=0; ++s_loader_read.unsupported;
  ns_loader_read_row("UNSUPPORTED-LANE","instruction-replay-enabled",0); return;
 }
 const char *admission=getenv("NS_LOADER_READ_ADMISSION_REASON");
 s_loader_read_admission.on=admission && !strcmp(admission,"1");
 ns_loader_read_row("ARMED","default-off-read-only",0);
}
static bool ns_loader_read_code(uint32_t pc,uint32_t op)
{
 uint32_t word=0;
 // These are actual PPC instruction-fetch namespace reads, not saved-r24 data.
 if (!ns_loader_read_ifetch32(pc,&word) || word!=op ||
     !ns_loader_read_ifetch32(pc+4,&word) ||
     word!=(pc==0x680b0040u?0x4bfb7e7cu:
           pc==0x680d0010u?0x4bf9964cu:0x4bf99644u)) return false;
 const uint32_t engine[][2]={{0x68069660,0x80bc0028},{0x68069664,0x57a7fdba},
  {0x68069670,0x7f04c378},{0x68069678,0x7f06382e},
  {0x68069684,0xab780000},{0x680696a8,0xaf780002},
  {0x68067ec4,0x537d1b78},{0x68067ecc,0xaf780002}};
 for (const auto &v:engine)
  if (!ns_loader_read_ifetch32(v[0],&word) || word!=v[1]) return false;
 // Independent PB-builder and original trap/continuation bytes. A runtime
 // patch, different ROM, or unavailable namespace refuses the observation.
 const uint16_t builder[]={0x41ee,0xffe4,0x30c6,0x5c48,0x20c1,0x20c0,
  0x5848,0x30fc,0x0001,0x20c2,0x41ee,0xffcc,0x4e75};
 const uint16_t traps[]={0x611c,0x61ca,0xa002,0x6008,0x7400,0x6112,
  0x61c0,0xa003,0x31c0,0x0a60};
 uint16_t half=0;
 for (unsigned i=0;i<sizeof(builder)/sizeof(builder[0]);++i)
  if (!ns_loader_read_data16(0x50066770u+2*i,&half) || half!=builder[i]) return false;
 for (unsigned i=0;i<sizeof(traps)/sizeof(traps[0]);++i)
  if (!ns_loader_read_data16(0x500667a2u+2*i,&half) || half!=traps[i]) return false;
 return true;
}
static bool ns_loader_read_pb32(uint32_t pb,unsigned offset,uint32_t *out)
{
 uint16_t hi=0,lo=0;
 if (pb>0xffffffffu-offset-3u ||
     !ns_loader_read_data16(pb+offset,&hi) ||
     !ns_loader_read_data16(pb+offset+2u,&lo)) return false;
 *out=(uint32_t(hi)<<16)|lo; return true;
}
extern "C" void ns_loader_read_instruction(powerpc_registers *r,uint32_t pc,
 uint32_t op,uint32_t lane)
{
 ns_loader_read_init();
 if (!ns_loader_read_on || !nsloader::site(pc) || !r) return;
 auto &s=s_loader_read;
 if (lane>2u) { ++s.unsupported; ns_loader_read_invalidate("unknown-PPC-lane",pc); return; }
 s.event_lane=lane;
 if (pc==0x6806d7acu) { ns_loader_read_invalidate("DR-exception-stack-transition",pc); return; }
 ++s.slots; ++s.lane_slots[lane];
 const bool read=pc==0x680d0010u,write=pc==0x680d0018u;
 if (write) ++s.writes;
 // Any observed nested A002/A003 invalidates the pending transaction, including
 // a non-Resource-Manager caller or a reused PB. Never replace it with the inner.
 if ((read || write) && s.pending) {
  ns_loader_read_invalidate("another-Read-or-Write-before-return",pc);
  if (read) ++s.refused_issue;
  return;
 }
 const uint32_t expected=read?0x500667a8u:write?0x500667b2u:0x500667aau;
 if (r->gpr[24]!=expected) { ++s.non_target; return; }
 ++s.candidates;
 if (!s.pending) { s.request_known=false; s.token=0; s.bucket=0; }
 uintptr_t owner=0; uint64_t scope=0; unsigned depth=0;
 NsLoaderReadAdmissionReason first_failure=NsLoaderReadAdmissionReason::None;
 // Keep the original OR order and single evaluation: once a clause refuses,
 // neither the diagnostic nor the observer reads any later predicate.
 if (ns_loader_read_reject(!ns_loader_read_family(),NsLoaderReadAdmissionReason::Family,&first_failure) ||
     ns_loader_read_reject(op!=nsloader::opcode(pc),NsLoaderReadAdmissionReason::Opcode,&first_failure) ||
     ns_loader_read_reject(r->gpr[29]!=pc,NsLoaderReadAdmissionReason::R29,&first_failure) ||
     ns_loader_read_reject((uint16_t)r->gpr[27]!=(read?0x6008u:write?0x31c0u:0x7400u),NsLoaderReadAdmissionReason::R27,&first_failure) ||
     ns_loader_read_reject(!ns_loader_read_context(r,&owner,&scope,&depth),NsLoaderReadAdmissionReason::Context,&first_failure) ||
     ns_loader_read_reject(!ns_loader_read_code(pc,op),NsLoaderReadAdmissionReason::Code,&first_failure)) {
  ++s.unsupported;
  if (s.pending) ns_loader_read_invalidate("unsupported-family-code-engine-or-prefetch",pc);
  else if (read) ++s.refused_issue;
  ns_loader_read_row("UNSUPPORTED-LANE","family-code-engine-prefetch-or-context",pc);
  ns_loader_read_admission_reason(first_failure,pc,lane);
  return;
 }
 if (write) { ns_loader_read_row("WRITE-EXCLUDED","A003-is-not-Read",pc); return; }
 const uint32_t pb=r->gpr[16],a6=r->gpr[22];
 if (a6<0x34u || pb!=a6-0x34u || pb>0xffffffcdu) {
  if (read) ++s.refused_issue; else ++s.unpaired;
  ns_loader_read_invalidate("PB-frame-shape",pc); return;
 }
 uint32_t buffer=0,request=0,position=0; uint16_t ref=0,mode=0;
 if (!ns_loader_read_pb32(pb,32,&buffer) || !ns_loader_read_pb32(pb,36,&request) ||
     !ns_loader_read_pb32(pb,46,&position) ||
     !ns_loader_read_data16(pb+24,&ref) || !ns_loader_read_data16(pb+44,&mode)) {
  if (read) ++s.refused_issue; else ++s.unpaired;
  ns_loader_read_invalidate("PB-unreadable",pc); return;
 }
 uint32_t frame[6]={};
 if (r->gpr[1]>0xffffffe7u) {
  if (read) ++s.refused_issue;
  ns_loader_read_invalidate("caller-frame-overflow",pc); return;
 }
 for (unsigned i=0;i<6;++i)
  if (!ns_loader_read_pb32(r->gpr[1],i*4,&frame[i])) {
   if (read) ++s.refused_issue;
   ns_loader_read_invalidate("caller-frame-unreadable",pc); return;
  }
 if (read) {
  s.pb=pb; s.buffer=buffer; s.request=request; s.position=position;
  s.ref=ref; s.mode=mode; s.request_known=true;
  // Select before I/O from original count only. This reserve is not gpch identity.
  s.bucket=request==58192u?1u:0u;
  if (ref!=(uint16_t)r->gpr[14] || buffer!=r->gpr[9] ||
      request!=r->gpr[8] || position!=r->gpr[10] || mode!=1u) {
   ++s.refused_issue; ns_loader_read_row("REFUSED","PB-builder-register-disagreement",pc); return;
  }
  if (request>0x7fffffffu || position>0x7fffffffu || uint64_t(position)+request>0x7fffffffu || uint64_t(buffer)+request>UINT64_C(0x100000000) ||
      s.bucket_issued[s.bucket]>=64u || s.next==UINT64_MAX) {
   ++s.refused_issue;
   if (s.bucket_issued[s.bucket]>=64u || s.next==UINT64_MAX) s.bucket_incomplete[s.bucket]=s.capped=s.incomplete=true;
   ns_loader_read_row("REFUSED","request-overflow-or-cap",pc); return;
  }
  s.mapping_generation=ns_loader_read_generation();
  memcpy(s.frame,frame,sizeof(frame));
  s.owner=owner; s.scope=scope; s.depth=depth; s.lane=lane;
  s.pb=pb; s.sp=r->gpr[1]; s.a6=a6; s.buffer=buffer;
  s.request=request; s.position=position; s.ref=ref; s.mode=mode;
  s.token=++s.next; ++s.issued; ++s.lanes[s.bucket][lane].issued; ++s.bucket_issued[s.bucket]; s.pending=true;
  // ioActCount/ioResult at ISSUE are stale and never used as completion.
  ns_loader_read_row("ISSUE","actual-status-UNKNOWN",pc); return;
 }
 if (!s.pending) { ++s.unpaired; ns_loader_read_row("UNPAIRED","return-without-issue",pc); return; }
 if (owner!=s.owner || scope!=s.scope || depth!=s.depth || pb!=s.pb ||
     s.mapping_generation!=ns_loader_read_generation() || memcmp(s.frame,frame,sizeof(frame)) ||
     r->gpr[1]!=s.sp || a6!=s.a6 || buffer!=s.buffer || request!=s.request ||
     ref!=s.ref || mode!=s.mode) {
  ns_loader_read_invalidate("owner-scope-depth-stack-or-PB-reused",pc); return;
 }
 uint32_t actual=0; uint16_t result=0,res_err=0;
 if (!ns_loader_read_pb32(pb,40,&actual) || !ns_loader_read_data16(pb+16,&result) ||
     !ns_loader_read_data16(0xa60u,&res_err)) {
  ns_loader_read_invalidate("completion-unreadable",pc); return;
 }
 if (actual>request || actual>0x7fffffffu || uint64_t(buffer)+actual>UINT64_C(0x100000000)) {
  s.pending=false; ++s.refused_after; ++s.lanes[s.bucket][s.lane].refused_after;
  ns_loader_read_row("READ-RAW-REFUSED","actual-count-overflow",pc,
   actual,result,r->gpr[8],res_err,position); return;
 }
 s.pending=false; ++s.completed; ++s.lanes[s.bucket][s.lane].completed; ++s.bucket_completed[s.bucket];
 const char *kind=result || (uint16_t)r->gpr[8] ? "ERROR" :
  actual<request ? "SHORT" : "COMPLETE";
 ns_loader_read_row(s.bucket_incomplete[s.bucket]?"READ-RAW-INCOMPLETE":"READ-RAW",kind,
  pc,actual,result,r->gpr[8],res_err,position);
}
