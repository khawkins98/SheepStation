/* #2043 diagnostic only. Reuses #2264's actual FIFO/load/store association
 * and W8b's checked views/Completed byte witness. It never serves a guest
 * access, changes a PTE, or substitutes a diagnostic reread for served data.
 * Retained T proves the resource identity and instruction shapes, not a live
 * PIO-to-consumer join. The latter remains prospective until measured. */
#include "ns_2043_cdef_observer.h"
static ns2043::CdefPio s_cdef_pio = {};
struct CdefWindow {
 uint32_t h, body, ref, length_slot, pb, buffer, source, stage, handle, length;
 uint32_t handle_slot, load_word;
 uint64_t pio_floor;
 uint32_t bytes, served_word, requests, rows, refused, bindings;
 bool active, io, bound_pending, capped, length_ready;
};
static CdefWindow s_cdef = {};

enum CdefCandidateReason {
 CDEF_BOTH_UNAVAILABLE, CDEF_ARCH_UNAVAILABLE, CDEF_FLAT_UNAVAILABLE,
 CDEF_VALUE_MISMATCH, CDEF_AGREED_ID_OTHER, CDEF_ID16_MAP_UNAVAILABLE,
 CDEF_ID16_WRONG_MAP_OR_REF, CDEF_ADMITTED, CDEF_REASON_COUNT
};
static const char *const cdef_candidate_names[CDEF_REASON_COUNT] = {
 "BOTH_UNAVAILABLE", "ARCH_UNAVAILABLE", "FLAT_UNAVAILABLE", "VALUE_MISMATCH",
 "AGREED_ID_OTHER", "ID16_MAP_UNAVAILABLE", "ID16_WRONG_MAP_OR_REF", "ADMITTED"
};
struct CdefCandidateSample {
 uint64_t sequence;
 uint32_t pc, op, ea, r4, r0, r3, r8, r30, msr;
 uint32_t arch_value, flat_value, probe_pa;
 bool arch_ok, flat_ok;
 CdefCandidateReason reason;
};
struct CdefCandidateReasonSamples {
 uint64_t count;
 CdefCandidateSample first, last;
};
struct CdefCandidates {
 uint64_t seen, target_seen;
 unsigned target_kept;
 CdefCandidateReasonSamples reasons[CDEF_REASON_COUNT];
 CdefCandidateSample targets[8];
};
static CdefCandidates s_cdef_candidates = {};
static int s_cdef_candidates_enabled = -1;
static bool cdef_candidates_enabled()
{
 if (s_cdef_candidates_enabled < 0) {
  const char *e=getenv("NS_M18_2043_CDEF16_CANDIDATES");
  s_cdef_candidates_enabled=e && e[0]=='1' && e[1]=='\0';
  if (s_cdef_candidates_enabled) fprintf(stderr,
   "[2043-CDEF16-CANDIDATE] ARMED reasons=8 first_last_cap=16 target_cap=8 "
   "detail_row_cap=24 source=independent-checked-probes live_verdict=UNMEASURED\n");
 }
 return s_cdef_candidates_enabled!=0;
}
static bool cdef_candidate_probe(const powerpc_registers *r, uint32_t pc,
 uint32_t op, CdefCandidateSample *s, uint32_t *id)
{
 *s={}; s->pc=pc; s->op=op; s->ea=r->gpr[9]; s->r4=r->gpr[4];
 s->r0=r->gpr[0]; s->r3=r->gpr[3]; s->r8=r->gpr[8];
 s->r30=r->gpr[30]; s->msr=r->msr;
 // Evaluate BOTH checked views, even when the first is unavailable. Otherwise
 // a short-circuit refusal cannot distinguish no mapping from disagreement.
 // This preserves cdef_meta32's admission predicate; these probes never name
 // the PA/value actually served to a guest instruction or repair either view.
 s->arch_ok=ns_2043_arch_read32(s->ea,&s->arch_value,&s->probe_pa);
 s->flat_ok=ns_2043_flat_read32(s->ea,&s->flat_value);
 if (!s->arch_ok) { s->arch_value=0; s->probe_pa=0; }
 if (!s->flat_ok) s->flat_value=0;
 if (!s->arch_ok || !s->flat_ok || s->arch_value!=s->flat_value) return false;
 *id=s->arch_value; return true;
}
static CdefCandidateReason cdef_candidate_read_refusal(const CdefCandidateSample &s)
{
 if (!s.arch_ok && !s.flat_ok) return CDEF_BOTH_UNAVAILABLE;
 if (!s.arch_ok) return CDEF_ARCH_UNAVAILABLE;
 if (!s.flat_ok) return CDEF_FLAT_UNAVAILABLE;
 return CDEF_VALUE_MISMATCH;
}
static void cdef_candidate_record(CdefCandidateSample s, CdefCandidateReason reason)
{
 s.sequence=++s_cdef_candidates.seen; s.reason=reason;
 CdefCandidateReasonSamples &bucket=s_cdef_candidates.reasons[reason];
 if (++bucket.count==1) bucket.first=s;
 bucket.last=s;
 const bool target=(s.arch_ok && (s.arch_value>>16)==16u) ||
  (s.flat_ok && (s.flat_value>>16)==16u) || s.r8==0x40683ba3u;
 if (target) {
  ++s_cdef_candidates.target_seen;
  if (s_cdef_candidates.target_kept<8u)
   s_cdef_candidates.targets[s_cdef_candidates.target_kept++]=s;
 }
 // Fixed snapshots give 8*2 + 8 = 24 detail rows at exit, independently of
 // request rows/tokens. Even millions of refusals cannot spend cdef_room(),
 // set s_cdef.capped, or prevent a later authentic candidate from admission.
}
static void cdef_candidate_print(FILE *out, const char *which, const CdefCandidateSample &s)
{
 fprintf(out,"[2043-CDEF16-CANDIDATE] sample=%s reason=%s sequence=%llu "
  "pc=%08x op=%08x r9_ea=%08x r4=%08x r0=%08x r3=%08x r8=%08x r30=%08x "
  "msr=%08x arch_ok=%u arch_value=%08x flat_ok=%u flat_value=%08x "
  "probe_pa_ok=%u probe_pa=%08x source=independent-checked-probes\n",
  which,cdef_candidate_names[s.reason],(unsigned long long)s.sequence,
  s.pc,s.op,s.ea,s.r4,s.r0,s.r3,s.r8,s.r30,s.msr,
  unsigned(s.arch_ok),s.arch_value,unsigned(s.flat_ok),s.flat_value,
  unsigned(s.arch_ok),s.probe_pa);
}
static void cdef_candidates_summary(FILE *out=stderr)
{
 if (s_cdef_candidates_enabled!=1) return;
 unsigned rows=0;
 for (unsigned i=0;i<CDEF_REASON_COUNT;++i) {
  const CdefCandidateReasonSamples &b=s_cdef_candidates.reasons[i];
  if (!b.count) continue;
  cdef_candidate_print(out,"FIRST",b.first);
  cdef_candidate_print(out,"LAST",b.last); rows+=2;
 }
 for (unsigned i=0;i<s_cdef_candidates.target_kept;++i) {
  cdef_candidate_print(out,"TARGET",s_cdef_candidates.targets[i]); ++rows;
 }
 fprintf(out,"[2043-CDEF16-CANDIDATE] SUMMARY seen=%llu target_seen=%llu "
  "target_kept=%u target_suppressed=%llu detail_rows=%u",
  (unsigned long long)s_cdef_candidates.seen,
  (unsigned long long)s_cdef_candidates.target_seen,s_cdef_candidates.target_kept,
  (unsigned long long)(s_cdef_candidates.target_seen-s_cdef_candidates.target_kept),rows);
 for (unsigned i=0;i<CDEF_REASON_COUNT;++i)
  fprintf(out," %s=%llu",cdef_candidate_names[i],
   (unsigned long long)s_cdef_candidates.reasons[i].count);
 fprintf(out," scope=candidate-identity-only served_authority=UNMEASURED\n");
}

static void ns_2043_cdef_pio_completed(const ns2043::Association &a)
{
 if (a.receipt.lba==0x9f5eeu)
  s_cdef_pio.add(a.receipt.token,a.ea,a.receipt.offset);
}
static bool cdef_room()
{
 if (s_cdef.rows<192u) { ++s_cdef.rows; return true; }
 s_cdef.active=false; s_cdef.io=false; s_cdef.capped=true; return false;
}
static void cdef_refuse(const char *why, uint32_t pc)
{
 ++s_cdef.refused;
 s_cdef.active=false; s_cdef.io=false; s_cdef.bound_pending=false;
 if (cdef_room()) fprintf(stderr,"[2043-CDEF16] REFUSED pc=%08x reason=%s\n",pc,why);
}
static void cdef_summary()
{
 fprintf(stderr,"[2043-CDEF16] SUMMARY requests=%u bindings=%u refused=%u "
  "active=%u capped=%u pio_token=%llu pio_mask=%u pio_refused=%u live_verdict=UNMEASURED\n",
  s_cdef.requests,s_cdef.bindings,s_cdef.refused,s_cdef.active,s_cdef.capped,
  (unsigned long long)s_cdef_pio.token,s_cdef_pio.mask,s_cdef_pio.refused);
 cdef_candidates_summary();
}
// For metadata, require both architectural and flat views to agree. This
// deliberately refuses a moved/mismapped map instead of treating flat RAM as
// authority. Data probes below retain both disagreeing values as evidence.
static bool cdef_meta32(uint32_t ea, uint32_t *v)
{
 uint32_t a=0,f=0,pa=0;
 if (!ns_2043_arch_read32(ea,&a,&pa) || !ns_2043_flat_read32(ea,&f) || a!=f) return false;
 *v=a; return true;
}
static bool cdef_meta16(uint32_t ea, uint16_t *v)
{
 uint16_t a=0,f=0; uint32_t pa=0;
 if (!ns_2043_arch_read16(ea,&a,&pa) || !ns_2043_flat_read16(ea,&f) || a!=f) return false;
 *v=a; return true;
}
static bool cdef_map(uint32_t *h, uint32_t *body, uint32_t *ref, uint32_t *handle)
{
 uint32_t zone=0,tag=0,extent=0,back=0; const char *view="UNREADABLE";
 if (!ns_2043_lowmem_read32(0xa54u,h,&view) ||
     !ns_2043_lowmem_read32(0x2a6u,&zone,&view) || zone!=0x40000u ||
     !*h || !cdef_meta32(*h,body) || *body<12u ||
     !cdef_meta32(*body-12u,&tag) || !cdef_meta32(*body-8u,&extent) ||
     !cdef_meta32(*body-4u,&back) || (tag>>24)!=0xabu ||
     *h<zone || back!=*h-zone || (extent&15u) || extent<12u+(tag&255u)) return false;
 const uint32_t size=extent-12u-(tag&255u);
 if (size<28u || size>0x20000u || *body>0xffffffffu-size) return false;
 uint16_t off=0,count=0;
 if (!cdef_meta16(*body+24u,&off) || off>size-2u ||
     !cdef_meta16(*body+off,&count) || count>=256u ||
     uint64_t(off)+2u+uint64_t(count+1u)*8u>size) return false;
 for (unsigned i=0;i<=count;++i) {
  const uint32_t at=*body+off+2u+i*8u; uint32_t type=0,meta=0;
  if (!cdef_meta32(at,&type)) return false;
  if (type!=0x43444546u) continue;
  if (!cdef_meta32(at+4u,&meta) || (meta>>16)>=64u ||
      uint64_t(off)+(meta&65535u)+uint64_t((meta>>16)+1u)*12u>size) return false;
  for (unsigned j=0;j<=(meta>>16);++j) {
   const uint32_t ra=*body+off+(meta&65535u)+12u*j; uint32_t id=0,attr=0;
   if (!cdef_meta32(ra,&id)) return false;
   if ((id>>16)!=16u) continue;
   if (!cdef_meta32(ra+4u,&attr) || attr!=0x40683ba3u ||
       !cdef_meta32(ra+8u,handle)) return false;
   *ref=ra; return true;
  }
  return false;
 }
 return false;
}
// This observer starts at the Resource Manager's handle decision, before the
// length path observed above. A nonnull pointer can bypass that path even when
// its checked REL logical size is zero. The register at the post-lwz boundary
// is the guest result; metadata reads are only independent checked probes.
struct CdefDecision {
 uint64_t next_token, token, admitted, completed, rejected, unpaired, suppressed;
 uint32_t rows, omitted, sp, map_h, body, ref, ref_off, map_field_h, input_h, resload;
 uint32_t loaded_ptr, probe_ptr, logical, optional_handle, output_h;
 bool active, pointer_seen, probe_ok, rel_ok, reload, resload_off;
 bool optional_store, continuation, store_pending;
};
static CdefDecision s_cdef_decision = {};
static int s_cdef_decision_enabled = -1;
static bool cdef_decision_enabled()
{
 if (s_cdef_decision_enabled<0) {
  const char *e=getenv("NS_M18_2043_CDEF16_DECISION");
  s_cdef_decision_enabled=e && e[0]=='1' && e[1]=='\0';
  if (s_cdef_decision_enabled) fprintf(stderr,
   "[2043-CDEF16-DECISION] ARMED call_cap=8 row_cap=64 "
   "scope=Resource-Manager-decision served_pa=UNMEASURED\n");
 }
 return s_cdef_decision_enabled!=0;
}
static void cdef_decision_summary()
{
 if (s_cdef_decision_enabled!=1) return;
 fprintf(stderr,"[2043-CDEF16-DECISION] SUMMARY admitted=%llu completed=%llu "
  "rejected=%llu unpaired=%llu suppressed=%llu rows=%u omitted=%u active=%u "
  "scope=paired-decision-only served_pa=UNMEASURED\n",
  (unsigned long long)s_cdef_decision.admitted,
  (unsigned long long)s_cdef_decision.completed,
  (unsigned long long)s_cdef_decision.rejected,
  (unsigned long long)s_cdef_decision.unpaired,
  (unsigned long long)s_cdef_decision.suppressed,s_cdef_decision.rows,
  s_cdef_decision.omitted,unsigned(s_cdef_decision.active));
}
static bool cdef_decision_room()
{
 if (s_cdef_decision.rows<64u) { ++s_cdef_decision.rows; return true; }
 ++s_cdef_decision.omitted; return false;
}
static void cdef_decision_refuse(uint32_t pc,const char *reason)
{
 ++s_cdef_decision.rejected;
 if (s_cdef_decision.active && cdef_decision_room())
  fprintf(stderr,"[2043-CDEF16-DECISION] site=REFUSED token=%llu pc=%08x reason=%s\n",
   (unsigned long long)s_cdef_decision.token,pc,reason);
 s_cdef_decision.active=false;
}
static bool cdef_decision_pair(const powerpc_registers *r,uint32_t pc)
{
 if (!s_cdef_decision.active) return false;
 uint32_t h=0,body=0,ref=0,handle=0;
 if (r->gpr[1]!=s_cdef_decision.sp || r->gpr[31]!=s_cdef_decision.map_h ||
     r->gpr[30]!=s_cdef_decision.ref_off ||
     !cdef_map(&h,&body,&ref,&handle) || h!=s_cdef_decision.map_h ||
     body!=s_cdef_decision.body || ref!=s_cdef_decision.ref ||
     handle!=(pc==0x3f8b73d8u ? s_cdef_decision.output_h :
      s_cdef_decision.map_field_h)) {
  cdef_decision_refuse(pc,"frame-or-map-reference-moved"); return false;
 }
 return true;
}
static bool cdef_decision_rel(uint32_t handle,uint32_t ptr,uint32_t *logical)
{
 uint32_t checked=0,tag=0,extent=0,back=0;
 if (!handle || !ptr || ptr<12u || handle<0x40000u ||
     !cdef_meta32(handle,&checked) || checked!=ptr ||
     !cdef_meta32(ptr-12u,&tag) || !cdef_meta32(ptr-8u,&extent) ||
     !cdef_meta32(ptr-4u,&back) || (tag>>24)!=0xabu ||
     (extent&15u) || extent<12u+(tag&255u) || back!=handle-0x40000u)
  return false;
 *logical=extent-12u-(tag&255u); return true;
}
static void cdef_decision_instruction(powerpc_registers *r,uint32_t pc,uint32_t op)
{
 if (!cdef_decision_enabled()) return;
 static bool registered=false;
 if (!registered) { registered=true; atexit(cdef_decision_summary); }
 if (!MachineProfileIsNewWorld() || !PagedMmuEnabled() || !RomCompatIsV0227() ||
     op!=ns2043::cdef_decision_opcode(pc) || !op) {
  if (s_cdef_decision.active) cdef_decision_refuse(pc,"machine-or-opcode-control");
  return;
 }
 if (pc==0x3f8b72acu) {
  if (s_cdef_decision.active) { ++s_cdef_decision.unpaired; s_cdef_decision.active=false; }
  uint32_t h=0,body=0,ref=0,handle=0;
  if (!cdef_map(&h,&body,&ref,&handle) || r->gpr[31]!=h ||
      r->gpr[30]!=ref-body) { ++s_cdef_decision.rejected; return; }
  if (s_cdef_decision.admitted>=8u) { ++s_cdef_decision.suppressed; return; }
  ++s_cdef_decision.admitted;
  s_cdef_decision.token=++s_cdef_decision.next_token;
  s_cdef_decision.sp=r->gpr[1]; s_cdef_decision.map_h=h;
  s_cdef_decision.body=body; s_cdef_decision.ref=ref;
  s_cdef_decision.ref_off=r->gpr[30]; s_cdef_decision.map_field_h=handle;
  s_cdef_decision.input_h=r->gpr[9];
  s_cdef_decision.resload=r->gpr[25]; s_cdef_decision.loaded_ptr=0;
  s_cdef_decision.probe_ptr=s_cdef_decision.logical=
   s_cdef_decision.optional_handle=s_cdef_decision.output_h=0;
  s_cdef_decision.pointer_seen=s_cdef_decision.probe_ok=s_cdef_decision.rel_ok=false;
  s_cdef_decision.reload=s_cdef_decision.resload_off=false;
  s_cdef_decision.optional_store=s_cdef_decision.continuation=
   s_cdef_decision.store_pending=false;
  s_cdef_decision.active=true;
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=BEGIN token=%llu sp=%08x map_h=%08x "
   "map_body=%08x ref=%08x ref_off=%08x map_handle=%08x working_handle=%08x "
   "resload=%08x\n",(unsigned long long)s_cdef_decision.token,
   s_cdef_decision.sp,h,body,ref,s_cdef_decision.ref_off,handle,
   s_cdef_decision.input_h,s_cdef_decision.resload);
  return;
 }
 if (!cdef_decision_pair(r,pc)) return;
 CdefDecision &d=s_cdef_decision;
 if (pc==0x3f8b72c0u) {
  if (!d.resload || !d.input_h || r->gpr[9]!=d.input_h || d.pointer_seen) {
   cdef_decision_refuse(pc,"unexpected-pointee-boundary"); return;
  }
  d.pointer_seen=true; d.loaded_ptr=r->gpr[27];
  d.probe_ok=cdef_meta32(d.input_h,&d.probe_ptr);
  d.rel_ok=d.probe_ok && d.probe_ptr==d.loaded_ptr &&
   cdef_decision_rel(d.input_h,d.loaded_ptr,&d.logical);
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=POINTEE token=%llu loaded_r27=%08x "
   "checked_ok=%u checked_ptr=%08x rel_ok=%u logical=%s%u "
   "source=register-plus-independent-checked-probes\n",
   (unsigned long long)d.token,d.loaded_ptr,unsigned(d.probe_ok),d.probe_ptr,
   unsigned(d.rel_ok),d.rel_ok?"CHECKED/":"UNMEASURED/",d.rel_ok?d.logical:0u);
 } else if (pc==0x3f8b72c8u) {
  if (!d.resload || d.reload || (d.input_h && (!d.pointer_seen || d.loaded_ptr))) {
   cdef_decision_refuse(pc,"unexpected-reload-route"); return;
  }
  d.reload=true;
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=RELOAD token=%llu reason=%s\n",
   (unsigned long long)d.token,d.input_h?"ZERO-POINTEE":"NO-HANDLE");
 } else if (pc==0x3f8b73a8u) {
  if (d.resload || d.resload_off || d.pointer_seen || d.reload) {
   cdef_decision_refuse(pc,"unexpected-ResLoad-off-route"); return;
  }
  d.resload_off=true;
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=RESLOAD-OFF token=%llu working_handle=%08x\n",
   (unsigned long long)d.token,d.input_h);
 } else if (pc==0x3f8b73b4u) {
  if (!d.resload_off || d.input_h || d.optional_store) {
   cdef_decision_refuse(pc,"unexpected-optional-store"); return;
  }
  d.optional_store=true;
  d.optional_handle=r->gpr[3];
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=OPTIONAL-HANDLE-PRE token=%llu r3=%08x "
   "completed=0\n",(unsigned long long)d.token,(uint32_t)r->gpr[3]);
 } else if (pc==0x3f8b73b8u) {
  if (d.continuation || (d.resload && !d.reload &&
      (!d.pointer_seen || !d.loaded_ptr)) ||
      (!d.resload && (!d.resload_off || (!d.input_h && !d.optional_store))) ||
      (d.optional_store && !d.resload_off)) {
   cdef_decision_refuse(pc,"unpaired-continuation"); return;
  }
  uint32_t stored=0;
  if (d.optional_store && (d.sp>0xffffffffu-0x38u ||
      !cdef_meta32(d.sp+0x38u,&stored) || stored!=d.optional_handle)) {
   cdef_decision_refuse(pc,"optional-handle-store-unconfirmed"); return;
  }
  d.continuation=true;
  const char *route=d.resload ? (d.reload?"RELOAD":"NONNULL-POINTEE-BYPASS") :
   "RESLOAD-OFF";
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=CONTINUE token=%llu route=%s "
   "loaded_ptr=%08x rel_ok=%u logical=%s%u\n",
   (unsigned long long)d.token,route,d.loaded_ptr,unsigned(d.rel_ok),
   d.rel_ok?"CHECKED/":"UNMEASURED/",d.rel_ok?d.logical:0u);
 } else if (pc==0x3f8b73d4u) {
  if (!d.continuation || d.store_pending || r->gpr[27]!=d.ref) {
   cdef_decision_refuse(pc,"unpaired-reference-store"); return;
  }
  d.store_pending=true; d.output_h=r->gpr[26];
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=REF-STORE-PRE token=%llu ref=%08x r26=%08x "
   "completed=0\n",(unsigned long long)d.token,d.ref,d.output_h);
 } else if (pc==0x3f8b73d8u) {
  uint32_t h=0,body=0,ref=0,handle=0;
  if (!d.store_pending || !cdef_map(&h,&body,&ref,&handle) ||
      h!=d.map_h || body!=d.body || ref!=d.ref || handle!=d.output_h) {
   cdef_decision_refuse(pc,"reference-store-successor"); return;
  }
  ++d.completed;
  const char *route=d.resload ? (d.reload?"RELOAD":"NONNULL-POINTEE-BYPASS") :
   "RESLOAD-OFF";
  if (cdef_decision_room()) fprintf(stderr,
   "[2043-CDEF16-DECISION] site=REF-BOUND token=%llu route=%s "
   "ref=%08x handle=%08x rel_ok=%u logical=%s%u completed=1\n",
   (unsigned long long)d.token,route,ref,handle,unsigned(d.rel_ok),
   d.rel_ok?"CHECKED/":"UNMEASURED/",d.rel_ok?d.logical:0u);
  d.active=false;
 }
}
static void cdef_word(const char *site, uint32_t ea)
{
 if (!cdef_room()) return;
 uint32_t a=0,f=0,pa=0;
 const bool av=ns_2043_arch_read32(ea,&a,&pa),fv=ns_2043_flat_read32(ea,&f);
 fprintf(stderr,"[2043-CDEF16] site=%s ea=%08x arch_probe=%s%08x probe_pa=%08x "
  "flat=%s%08x source=independent-checked-read\n",site,ea,
  av?"CHECKED/":"UNREADABLE/",a,pa,fv?"CHECKED/":"UNREADABLE/",f);
}
extern "C" void ppc_2043_cdef_loaded_byte(uint32_t pc,uint32_t ea,uint32_t index,
 uint32_t value,uint32_t msr,uint32_t auth,uint32_t route,uint32_t pa)
{
 if (!ns_2043_cdef_armed || !s_cdef.active || !s_cdef.io || s_cdef.stage!=1u ||
     pc!=0x6806ab18u || index>=4u) return;
 if (index!=s_cdef.bytes || ea!=s_cdef.source+index) {
  cdef_refuse("byte-order-or-address",pc); return;
 }
 s_cdef.served_word=(s_cdef.served_word<<8)|(value&255u); ++s_cdef.bytes;
 if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=LOAD-BYTE pc=%08x ea=%08x "
  "index=%u value=%02x msr=%08x route=%s%u pa=%s%08x engine=INTERP-BRIDGE completed=1\n",
  pc,ea,index,value&255u,msr,auth?"AUTH/":"UNMEASURED/",auth?route:0u,
  auth?"AUTH/":"UNMEASURED/",auth?pa:0u);
}
extern "C" void ppc_2043_cdef_instruction(powerpc_registers *r,uint32_t pc,uint32_t op)
{
 if (ns2043::cdef_decision_opcode(pc)) {
  cdef_decision_instruction(r,pc,op);
  // Only the reference-store pair belongs to both witnesses. The other
  // decision sites must never spend or refuse the independent length window.
  if (!ns2043::cdef_opcode(pc)) return;
 }
 if (!ns_2043_cdef_armed || s_cdef.capped) return;
 static bool initialized=false;
 if (!initialized) {
  initialized=true; atexit(cdef_summary);
  if (!MachineProfileIsNewWorld() || !PagedMmuEnabled() || !RomCompatIsV0227()) {
   cdef_refuse("requires-NewWorld-paged-v0227",pc); s_cdef.capped=true; return;
  }
  fprintf(stderr,"[2043-CDEF16] ARMED resource=System/CDEF/16 offset=00683ba3 "
   "lba=0009f5ee length_offset=0a3 request_cap=8 row_cap=192 lane=native-with-interp-bridge\n");
  cdef_candidates_enabled();
 }
 if (!ns2043::cdef_opcode(pc) || op!=ns2043::cdef_opcode(pc)) {
  cdef_refuse("instruction-control",pc); return;
 }
 if (pc==0x3f8b6778u) {
  if (s_cdef.active) cdef_refuse("nested-length-request",pc);
  // Most uncompressed resources are unrelated. Check the candidate ID before
  // walking the map; otherwise startup lookups exhaust the output bound long
  // before CDEF16. Unreadable candidates never open a token.
  uint32_t id=0;
  const bool diagnostic=cdef_candidates_enabled(); CdefCandidateSample sample={};
  const bool readable=diagnostic ? cdef_candidate_probe(r,pc,op,&sample,&id) :
   cdef_meta32(r->gpr[9],&id);
  if (!readable) {
   if (diagnostic) cdef_candidate_record(sample,cdef_candidate_read_refusal(sample));
   ++s_cdef.refused; return;
  }
  if ((id>>16)!=16u) {
   if (diagnostic) cdef_candidate_record(sample,CDEF_AGREED_ID_OTHER);
   return;
  }
  uint32_t h=0,body=0,ref=0,handle=0;
  if (!cdef_map(&h,&body,&ref,&handle)) {
   if (diagnostic) cdef_candidate_record(sample,CDEF_ID16_MAP_UNAVAILABLE);
   // No readable resource identity: do not open a window by heap address.
   cdef_refuse("System-map-identity-unavailable",pc); return;
  }
  if (r->gpr[4]!=h || r->gpr[9]!=ref) {
   if (diagnostic) cdef_candidate_record(sample,CDEF_ID16_WRONG_MAP_OR_REF);
   return;
  }
  // ADMITTED qualifies only the candidate identity. Existing request/row
  // caps below can still refuse a window; a sample never opens one itself.
  if (diagnostic) cdef_candidate_record(sample,CDEF_ADMITTED);
  if (++s_cdef.requests>8u) { cdef_refuse("request-cap",pc); s_cdef.capped=true; return; }
  s_cdef.h=h; s_cdef.body=body; s_cdef.ref=ref; s_cdef.length_slot=r->gpr[30];
  s_cdef.pb=s_cdef.buffer=s_cdef.source=s_cdef.stage=s_cdef.bytes=s_cdef.served_word=0;
  s_cdef.handle=s_cdef.length=s_cdef.handle_slot=s_cdef.load_word=0;
  s_cdef.io=s_cdef.bound_pending=s_cdef.length_ready=false; s_cdef.active=true;
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=LENGTH-BEGIN request=%u "
   "map_h=%08x map_body=%08x ref=%08x previous_handle=%08x length_slot=%08x\n",
   s_cdef.requests,h,body,ref,handle,s_cdef.length_slot);
  return;
 }
 if (!s_cdef.active) return;
 if (pc==0x3f8b6620u) {
  uint32_t pb=r->gpr[3],buffer=0,pos=0,count=0,pa=0;
  if (pb>0xffffffcdu || !ns_2043_arch_read32(pb+0x20u,&buffer,&pa) ||
      !ns_2043_arch_read32(pb+0x24u,&count,&pa) ||
      !ns_2043_arch_read32(pb+0x2eu,&pos,&pa) ||
      pos!=0x683ca3u || count!=0x15du || !buffer || buffer>0xfffffff0u || s_cdef.io) {
   cdef_refuse("PBRead-identity-or-shape",pc); return;
  }
  s_cdef.pb=pb; s_cdef.buffer=buffer; s_cdef.io=true;
  // A cached sector from before this PBRead is not a same-request producer.
  // It may still supply useful consumer evidence, but cannot inherit a token.
  s_cdef.pio_floor=s_cdef_pio.token;
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=PBREAD-BEGIN pb=%08x "
   "buffer=%08x fork_pos=%08x count=%u\n",pb,buffer,pos,count);
 } else if (pc==0x6806ab18u && s_cdef.io && s_cdef.stage==0u) {
  if (r->gpr[17]!=s_cdef.buffer) return;
  s_cdef.source=r->gpr[16]; s_cdef.stage=1;
  if (s_cdef.source>0xfffffff0u) { cdef_refuse("source-span",pc); return; }
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=LSWI-PRE source=%08x dest=%08x "
   "pio_token=%llu pio_mask=%u producer_join=%s\n",s_cdef.source,s_cdef.buffer,
   (unsigned long long)s_cdef_pio.token,s_cdef_pio.mask,
   s_cdef_pio.matches(s_cdef.source,s_cdef.pio_floor)?
    "ADDRESS-AND-REQUEST":"REFUSED-STALE-INCOMPLETE-OR-DIFFERENT-SECTOR");
  cdef_word("SOURCE-PRE",s_cdef.source); cdef_word("DEST-PRE",s_cdef.buffer);
 } else if (pc==0x6806ab1cu && s_cdef.io && s_cdef.stage==1u) {
  if (r->gpr[16]!=s_cdef.source || r->gpr[17]!=s_cdef.buffer ||
      (s_cdef.bytes!=0u && s_cdef.bytes!=4u) ||
      (s_cdef.bytes==4u && r->gpr[3]!=s_cdef.served_word)) {
   cdef_refuse("lswi-successor-registers",pc); return;
  }
  s_cdef.stage=2; s_cdef.load_word=r->gpr[3];
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=LSWI-AFTER "
   "register_word=%08x byte_count=%u served_word=%08x route=%s\n",(uint32_t)r->gpr[3],
   s_cdef.bytes,s_cdef.served_word,s_cdef.bytes==4u?"SEE-LOAD-BYTE":"UNMEASURED");
 } else if (pc==0x6806ab20u && s_cdef.io && s_cdef.stage==2u) {
  if (r->gpr[17]!=s_cdef.buffer || r->gpr[16]!=s_cdef.source+16u ||
      r->gpr[3]!=s_cdef.load_word) { cdef_refuse("stswi-operands",pc); return; }
  s_cdef.stage=3;
 } else if (pc==0x6806ab24u && s_cdef.io && s_cdef.stage==3u) {
  if (r->gpr[17]!=s_cdef.buffer) { cdef_refuse("stswi-successor",pc); return; }
  s_cdef.stage=4; cdef_word("DEST-AFTER",s_cdef.buffer);
 } else if (pc==0x3f8b6624u) {
  if (!s_cdef.io) { cdef_refuse("unpaired-PBRead-return",pc); return; }
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=PBREAD-AFTER status=%08x copy_stage=%u\n",
   (uint32_t)r->gpr[3],s_cdef.stage);
  s_cdef.io=false;
  if (r->gpr[3]!=0u) cdef_refuse("PBRead-error",pc);
 } else if (pc==0x3f8b6798u) {
  cdef_word("LENGTH-SLOT-AFTER-READ",s_cdef.length_slot);
  if (r->gpr[3]!=0u) cdef_refuse("length-read-error",pc);
 } else if (pc==0x3f8b6818u) {
  if (r->gpr[28]!=s_cdef.h || r->gpr[31]!=s_cdef.length_slot ||
      r->gpr[29]!=s_cdef.ref-s_cdef.body) {
   cdef_refuse("length-return-identity",pc); return;
  }
  if (r->gpr[3]!=0u) { cdef_refuse("existing-handle-resize-outside-scope",pc); return; }
  s_cdef.length=r->gpr[4]; s_cdef.handle_slot=r->gpr[30]; s_cdef.length_ready=true;
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=LENGTH-READY length=%u "
   "original_handle=%08x slot=%08x\n",s_cdef.length,(uint32_t)r->gpr[3],s_cdef.length_slot);
 } else if (pc==0x3f8b6828u) {
  if (!s_cdef.length_ready || r->gpr[28]!=s_cdef.h || r->gpr[31]!=s_cdef.length_slot ||
      r->gpr[30]!=s_cdef.handle_slot || !r->gpr[3]) {
   cdef_refuse("new-handle-return-identity",pc); return;
  }
  s_cdef.handle=r->gpr[3];
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=NEW-HANDLE-RETURN handle=%08x length=%u\n",
   s_cdef.handle,s_cdef.length);
 } else if (pc==0x3f8b73d4u || pc==0x3f8b73d8u) {
  uint32_t h=0,body=0,ref=0,handle=0;
  if (!cdef_map(&h,&body,&ref,&handle) || h!=s_cdef.h || body!=s_cdef.body ||
      ref!=s_cdef.ref || r->gpr[27]!=ref || !s_cdef.handle || r->gpr[26]!=s_cdef.handle) {
   cdef_refuse("reference-store-identity",pc); return;
  }
  if (pc==0x3f8b73d4u) { s_cdef.bound_pending=true; return; }
  if (!s_cdef.bound_pending || handle!=s_cdef.handle) { cdef_refuse("reference-store-successor",pc); return; }
  ++s_cdef.bindings;
  uint32_t payload=0,tag=0,extent=0,back=0;
  const bool rel=cdef_meta32(handle,&payload) && payload>=12u &&
   cdef_meta32(payload-12u,&tag) && cdef_meta32(payload-8u,&extent) &&
   cdef_meta32(payload-4u,&back) && (tag>>24)==0xabu && !(extent&15u) &&
   handle>=0x40000u && back==handle-0x40000u && extent>=12u+(tag&255u);
  if (cdef_room()) fprintf(stderr,"[2043-CDEF16] site=REF-BOUND ref=%08x handle=%08x "
   "length=%u payload=%08x rel=%s logical=%s%u completed=1\n",ref,handle,s_cdef.length,
   payload,rel?"VALID":"UNREADABLE-OR-INVALID",rel?"CHECKED/":"UNMEASURED/",
   rel?extent-12u-(tag&255u):0u);
  cdef_word("HANDLE-MASTER",handle);
  s_cdef.active=false; s_cdef.bound_pending=false;
 }
}
