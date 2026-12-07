// Calls the production observer against checked synthetic views. This tests
// refusal/state/metadata contracts, not PPC execution or live translation.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <string.h>
#include <map>
#include <string>
#include "ns_2043_pio_observer.h"
struct powerpc_registers { uint32_t gpr[32],msr; };
bool ns_2043_cdef_armed=true;
static std::map<uint32_t,uint8_t> memory;
static uint32_t disagree=0;
// Independent candidate views: no architectural stub may implement its read
// by calling the flat stub. The truth table must catch short-circuit sampling.
static uint32_t candidate_ea=0, candidate_arch=0, candidate_flat=0;
static uint32_t candidate_pa=0, arch_calls=0, flat_calls=0;
static bool candidate_override=false, candidate_arch_ok=false, candidate_flat_ok=false;
static void put32(uint32_t ea,uint32_t word) {
 for(unsigned i=0;i<4;++i) memory[ea+i]=(word>>(24-8*i))&255;
}
static bool ns_2043_flat_read16(uint32_t ea,uint16_t *v) {
 if (!memory.count(ea) || !memory.count(ea+1)) return false;
 *v=(uint16_t(memory[ea])<<8)|memory[ea+1]; return true;
}
static bool ns_2043_flat_read32(uint32_t ea,uint32_t *v) {
 if (candidate_override && ea==candidate_ea) {
  ++flat_calls; *v=candidate_flat; return candidate_flat_ok;
 }
 uint16_t hi=0,lo=0;
 if(!ns_2043_flat_read16(ea,&hi)||!ns_2043_flat_read16(ea+2,&lo)) return false;
 *v=(uint32_t(hi)<<16)|lo; return true;
}
static bool ns_2043_arch_read16(uint32_t ea,uint16_t *v,uint32_t *pa) {
 *pa=ea; return ea!=disagree && ns_2043_flat_read16(ea,v);
}
static bool ns_2043_arch_read32(uint32_t ea,uint32_t *v,uint32_t *pa) {
 if (candidate_override && ea==candidate_ea) {
  ++arch_calls; *v=candidate_arch; *pa=candidate_pa; return candidate_arch_ok;
 }
 *pa=ea;
 if(!ns_2043_flat_read32(ea,v)) return false;
 if(ea==disagree) *v^=1;
 return true;
}
static bool ns_2043_lowmem_read32(uint32_t ea,uint32_t *v,const char **view) {
 *view="FIXTURE"; return ns_2043_flat_read32(ea,v);
}
static bool MachineProfileIsNewWorld() { return true; }
static bool PagedMmuEnabled() { return true; }
static bool RomCompatIsV0227() { return true; }
#include "../kpx_cpu/src/cpu/ppc/ppc-2043-cdef-observer.inc"
static void map_fixture() {
 memory.clear(); disagree=0; candidate_override=false;
 put32(0xa54,0x40400); put32(0x2a6,0x40000); put32(0x40400,0x60000);
 put32(0x5fff4,0xab000004); put32(0x5fff8,0x210); put32(0x5fffc,0x400);
 put32(0x60018,0x001c0000); // type offset28; type count minus one0
 put32(0x6001c,0x00004344); put32(0x60020,0x45460000);
 put32(0x60024,0x000a0010); // ref offset10; ID16 at0x60026
 put32(0x60026,0x0010ffff); put32(0x6002a,0x40683ba3); put32(0x6002e,0);
}
static void map_contract() {
 uint32_t h=0,b=0,r=0,handle=1;
 map_fixture(); assert(cdef_map(&h,&b,&r,&handle));
 assert(h==0x40400 && b==0x60000 && r==0x60026 && handle==0);
 disagree=0x6002a; assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x5fffc,0); assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x60018,0x02000000); assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x60022,0x0040000a); assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x60022,0x000001f0); assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x60026,0x0011ffff); assert(!cdef_map(&h,&b,&r,&handle));
 map_fixture(); put32(0x6002a,0x40683ba4); assert(!cdef_map(&h,&b,&r,&handle));
}
static void pio_contract() {
 uint8_t bytes[512]={}; bytes[0xa5]=1; bytes[0xa6]=0x8c; bytes[0xa7]=0x60;
 ns2043::Source src={}; src.enabled=true; src.cdef16=true;
 src.open(1,0x9f5ee,0x40,1,bytes); assert(src.current.word==396);
 for (unsigned off=0xa2;off<=0xa6;off+=2) {
  uint64_t before=src.generation; ns2043::Receipt r={}; ns2043::Association a={};
  src.consume(1,off,2,bytes[off]|(uint32_t(bytes[off+1])<<8));
  assert(src.fresh(before,r));
  assert(a.load(r,0xb43c8+(off-0xa2)*8,0xa01e0000,0xd032,r.value));
  const uint32_t pc=a.load_pc+4,op=0xb01f0000|(off&31),ea=0xfc61e00+off;
  assert(a.store(src.generation,pc,op,ea,0xd032,r.value));
  assert(a.complete(src.generation,pc,op,ea)); ns_2043_cdef_pio_completed(a);
 }
 assert(s_cdef_pio.matches(0xfc61ea3));
 assert(!s_cdef_pio.matches(0xfc61ea3,s_cdef_pio.token));
 assert(!s_cdef_pio.matches(0xfc61ca3));
 for(unsigned missing=0;missing<3;++missing) {
  ns2043::CdefPio p={};
  for(unsigned i=0;i<3;++i) if(i!=missing) p.add(2,0xfc61ea2+i*2,0xa2+i*2);
  assert(!p.matches(0xfc61ea3));
 }
 s_cdef_pio.add(1,0xfc61ea6,0xa6); assert(!s_cdef_pio.matches(0xfc61ea3));
 ns2043::CdefPio p={}; p.add(2,0xfc61ea2,0xa2); p.add(2,0xfc61ca4,0xa4);
 assert(p.refused && !p.matches(0xfc61ea3));
}
static void window_contract() {
 map_fixture(); s_cdef={}; powerpc_registers cpu={};
 cpu.gpr[4]=0x40400; cpu.gpr[9]=0x60026; cpu.gpr[30]=0x70000;
 ppc_2043_cdef_instruction(&cpu,0x3f8b6778,ns2043::cdef_opcode(0x3f8b6778));
 assert(s_cdef.active && s_cdef.ref==0x60026);
 put32(0x80020,0x90000); put32(0x80024,0x15d); put32(0x8002e,0x683ca3);
 cpu.gpr[3]=0x80000;
 ppc_2043_cdef_instruction(&cpu,0x3f8b6620,ns2043::cdef_opcode(0x3f8b6620));
 assert(s_cdef.io && s_cdef.buffer==0x90000);
 cpu.gpr[16]=0xfc61ea3; cpu.gpr[17]=0x90000;
 ppc_2043_cdef_instruction(&cpu,0x6806ab18,ns2043::cdef_opcode(0x6806ab18));
 assert(s_cdef.stage==1);
 for(unsigned i=0;i<4;++i)
  ppc_2043_cdef_loaded_byte(0x6806ab18,0xfc61ea3+i,i,0,0xd032,1,3,0x7e81ea3+i);
 cpu.gpr[3]=0;
 ppc_2043_cdef_instruction(&cpu,0x6806ab1c,ns2043::cdef_opcode(0x6806ab1c));
 assert(s_cdef.stage==2);
 cpu.gpr[16]+=16;
 ppc_2043_cdef_instruction(&cpu,0x6806ab20,ns2043::cdef_opcode(0x6806ab20));
 assert(s_cdef.stage==3);
 put32(0x90000,0);
 ppc_2043_cdef_instruction(&cpu,0x6806ab24,ns2043::cdef_opcode(0x6806ab24));
 assert(s_cdef.stage==4);
 ppc_2043_cdef_instruction(&cpu,0x3f8b6624,ns2043::cdef_opcode(0x3f8b6624));
 assert(!s_cdef.io && s_cdef.active);
 cpu.gpr[28]=0x40400; cpu.gpr[29]=0x26; cpu.gpr[31]=0x70000;
 cpu.gpr[30]=0x71000; cpu.gpr[4]=0;
 ppc_2043_cdef_instruction(&cpu,0x3f8b6818,ns2043::cdef_opcode(0x3f8b6818));
 assert(s_cdef.length_ready && s_cdef.length==0);
 cpu.gpr[3]=0x4044c;
 ppc_2043_cdef_instruction(&cpu,0x3f8b6828,ns2043::cdef_opcode(0x3f8b6828));
 assert(s_cdef.handle==0x4044c);
 cpu.gpr[26]=0x4044c; cpu.gpr[27]=0x60026;
 ppc_2043_cdef_instruction(&cpu,0x3f8b73d4,ns2043::cdef_opcode(0x3f8b73d4));
 assert(s_cdef.bound_pending);
 put32(0x6002e,0x4044c); put32(0x4044c,0x72000);
 put32(0x71ff4,0xaba00014); put32(0x71ff8,0x20); put32(0x71ffc,0x44c);
 ppc_2043_cdef_instruction(&cpu,0x3f8b73d8,ns2043::cdef_opcode(0x3f8b73d8));
 assert(!s_cdef.active && s_cdef.bindings==1 && !s_cdef.refused);
 // An interrupted actual-byte sequence is a separate negative case.
 s_cdef.active=true; s_cdef.io=true; s_cdef.stage=1; s_cdef.bytes=0;
 ppc_2043_cdef_loaded_byte(0x6806ab18,0xfc61ea3,0,0,0xd032,1,3,0x7e81ea3);
 ppc_2043_cdef_loaded_byte(0x6806ab18,0xfc61ea5,2,1,0xd032,1,3,0x7e81ea5);
 assert(!s_cdef.active && s_cdef.refused); // missing byte1 cannot be reported as zero
 s_cdef={}; cpu.gpr[4]=0x40400; cpu.gpr[9]=0x60026;
 ppc_2043_cdef_instruction(&cpu,0x3f8b6778,0x60000000);
 assert(!s_cdef.active && s_cdef.refused);
}
static powerpc_registers candidate_cpu() {
 powerpc_registers r={};
 r.gpr[0]=0x1234; r.gpr[3]=0x5678; r.gpr[4]=0x40400;
 r.gpr[8]=0x40683ba3; r.gpr[9]=0x60026; r.gpr[30]=0x70000; r.msr=0xd032;
 return r;
}
static void candidate_views(const powerpc_registers &r, bool a, bool f,
 uint32_t av=0x0010ffff, uint32_t fv=0x0010ffff) {
 candidate_override=true; candidate_ea=r.gpr[9];
 candidate_arch_ok=a; candidate_flat_ok=f; candidate_arch=av; candidate_flat=fv;
 candidate_pa=0x0860026; arch_calls=flat_calls=0;
}
static void candidate_call(powerpc_registers &r) {
 const std::map<uint32_t,uint8_t> before=memory;
 const powerpc_registers saved=r;
 ppc_2043_cdef_instruction(&r,0x3f8b6778,0x38a00000);
 assert(memory==before && memcmp(&r,&saved,sizeof(r))==0);
}
static void candidate_enable(const char *value) {
 if (value) assert(setenv("NS_M18_2043_CDEF16_CANDIDATES",value,1)==0);
 else assert(unsetenv("NS_M18_2043_CDEF16_CANDIDATES")==0);
 s_cdef_candidates_enabled=-1;
}
static void candidate_truth_table() {
 // Call the production callback, with explicit expected outcomes rather than
 // a second implementation of its predicate. Failure outputs are deliberately
 // nonzero so validity, not a zero-valued placeholder, must govern admission.
 struct Row { bool a,f; uint32_t av,fv; CdefCandidateReason reason; };
 const Row rows[]={
  {false,false,0x0010ffff,0x0010ffff,CDEF_BOTH_UNAVAILABLE},
  {false,false,0x0010ffff,0x0011ffff,CDEF_BOTH_UNAVAILABLE},
  {false,true,0x0010ffff,0x0010ffff,CDEF_ARCH_UNAVAILABLE},
  {false,true,0x0010ffff,0x0011ffff,CDEF_ARCH_UNAVAILABLE},
  {true,false,0x0010ffff,0x0010ffff,CDEF_FLAT_UNAVAILABLE},
  {true,false,0x0010ffff,0x0011ffff,CDEF_FLAT_UNAVAILABLE},
  {true,true,0x0010ffff,0x0011ffff,CDEF_VALUE_MISMATCH},
  {true,true,0x0010ffff,0x0010ffff,CDEF_ADMITTED},
  {true,true,0x0011ffff,0x0011ffff,CDEF_AGREED_ID_OTHER},
  {true,true,0,0,CDEF_AGREED_ID_OTHER}
 };
 candidate_enable("1");
 for (const Row &row:rows) {
  map_fixture(); s_cdef={}; s_cdef_candidates={};
  powerpc_registers cpu=candidate_cpu();
  candidate_views(cpu,row.a,row.f,row.av,row.fv); candidate_call(cpu);
  assert(s_cdef_candidates.seen==1);
  for (unsigned i=0;i<CDEF_REASON_COUNT;++i)
   assert(s_cdef_candidates.reasons[i].count==unsigned(i==row.reason));
  const CdefCandidateSample &s=s_cdef_candidates.reasons[row.reason].first;
  assert(s.pc==0x3f8b6778 && s.op==0x38a00000 && s.ea==cpu.gpr[9]);
  assert(s.r0==cpu.gpr[0] && s.r3==cpu.gpr[3] && s.r4==cpu.gpr[4]);
  assert(s.r8==cpu.gpr[8] && s.r30==cpu.gpr[30] && s.msr==cpu.msr);
  assert(s.arch_ok==row.a && s.flat_ok==row.f);
  assert(s.arch_value==(row.a?row.av:0) && s.flat_value==(row.f?row.fv:0));
  assert(s.probe_pa==(row.a?candidate_pa:0));
  assert(arch_calls && flat_calls); // also when architectural read failed
  assert(s_cdef.active==(row.reason==CDEF_ADMITTED));
  assert(s_cdef.requests==unsigned(row.reason==CDEF_ADMITTED));
  if (row.reason!=CDEF_ADMITTED) assert(!s_cdef.rows && !s_cdef.capped);
 }
 // ID16 does not bypass the unchanged map identity and exact map/ref binding.
 for (unsigned bad=0;bad<3;++bad) {
  map_fixture(); s_cdef={}; s_cdef_candidates={};
  powerpc_registers cpu=candidate_cpu();
  if (bad==0) put32(0xa54,0);
  if (bad==1) cpu.gpr[4]+=4;
  if (bad==2) cpu.gpr[9]=0x71000;
  candidate_views(cpu,true,true); candidate_call(cpu);
  const auto reason=bad==0?CDEF_ID16_MAP_UNAVAILABLE:CDEF_ID16_WRONG_MAP_OR_REF;
  assert(s_cdef_candidates.reasons[reason].count==1);
  assert(!s_cdef.active && !s_cdef.requests);
 }
}
static void candidate_default_off() {
 const char *values[]={nullptr,"0","true","01","10",""};
 for (const char *value:values) {
  candidate_enable(value); map_fixture(); s_cdef={}; s_cdef_candidates={};
  powerpc_registers cpu=candidate_cpu(); candidate_views(cpu,false,true);
  candidate_call(cpu);
  assert(arch_calls==1 && flat_calls==0); // original short-circuit path
  assert(!s_cdef_candidates.seen && !s_cdef.active && s_cdef.refused==1);
  FILE *f=tmpfile(); assert(f); cdef_candidates_summary(f);
  assert(ftell(f)==0); fclose(f);
 }
 candidate_enable("1"); map_fixture(); s_cdef={}; s_cdef_candidates={};
 powerpc_registers cpu=candidate_cpu(); candidate_views(cpu,true,true);
 ns_2043_cdef_armed=false; candidate_call(cpu); ns_2043_cdef_armed=true;
 assert(!arch_calls && !flat_calls && !s_cdef_candidates.seen);
 ppc_2043_cdef_instruction(&cpu,0x3f8b6778,0x60000000);
 assert(!arch_calls && !flat_calls && !s_cdef_candidates.seen);
}
static void candidate_budgets() {
 candidate_enable("1"); s_cdef_candidates={};
 // Populate every reason through the production control flow, then fill the
 // target sample budget using unrelated resources with only the attr hint.
 for (unsigned why=0;why<CDEF_REASON_COUNT;++why) {
  map_fixture(); s_cdef={}; powerpc_registers cpu=candidate_cpu();
  if (why==CDEF_ID16_MAP_UNAVAILABLE) put32(0xa54,0);
  if (why==CDEF_ID16_WRONG_MAP_OR_REF) cpu.gpr[4]+=4;
  candidate_views(cpu,why!=CDEF_BOTH_UNAVAILABLE && why!=CDEF_ARCH_UNAVAILABLE,
   why!=CDEF_BOTH_UNAVAILABLE && why!=CDEF_FLAT_UNAVAILABLE,
   why==CDEF_AGREED_ID_OTHER?0x0011ffff:0x0010ffff,
   why==CDEF_AGREED_ID_OTHER || why==CDEF_VALUE_MISMATCH?0x0011ffff:0x0010ffff);
  candidate_call(cpu); assert(s_cdef_candidates.reasons[why].count==1);
 }
 assert(s_cdef_candidates.target_kept==8 && s_cdef_candidates.target_seen==8);
 const CdefCandidateSample first=s_cdef_candidates.reasons[CDEF_AGREED_ID_OTHER].first;
 map_fixture(); s_cdef={}; powerpc_registers cpu=candidate_cpu();
 candidate_views(cpu,true,true,0x0011ffff,0x0011ffff);
 for (unsigned i=0;i<1000;++i) { cpu.gpr[0]=i; candidate_call(cpu); }
 assert(!s_cdef.rows && !s_cdef.requests && !s_cdef.capped && !s_cdef.active);
 assert(s_cdef_candidates.target_kept==8 && s_cdef_candidates.target_seen==1008);
 const auto &other=s_cdef_candidates.reasons[CDEF_AGREED_ID_OTHER];
 assert(other.count==1001 && other.first.sequence==first.sequence);
 assert(other.first.r0==first.r0 && other.last.r0==999 && other.last.sequence==1008);
 // No target hint: neither an ID16 view nor the attr word is present.
 cpu.gpr[8]=0; candidate_call(cpu); assert(s_cdef_candidates.target_seen==1008);
 // Target hint works from either independent view even on disagreement.
 candidate_views(cpu,true,true,0x0011ffff,0x0010ffff); candidate_call(cpu);
 candidate_views(cpu,true,true,0x0010ffff,0x0011ffff); candidate_call(cpu);
 assert(s_cdef_candidates.target_seen==1010);
 // Exhausted diagnostic samples must not consume later valid requests.
 map_fixture(); cpu=candidate_cpu(); candidate_views(cpu,true,true); candidate_call(cpu);
 assert(s_cdef.active && s_cdef.requests==1 && s_cdef.rows==1 && !s_cdef.capped);
 assert(s_cdef_candidates.reasons[CDEF_ADMITTED].count==2);
 const CdefWindow before=s_cdef;
 FILE *f=tmpfile(); assert(f); cdef_candidates_summary(f); rewind(f);
 unsigned detail=0,summary=0; char line[1024]; std::string text;
 while (fgets(line,sizeof(line),f)) {
  text+=line;
  if (strstr(line," sample=")) ++detail;
  if (strstr(line," SUMMARY ")) ++summary;
 }
 fclose(f);
 assert(detail==24 && summary==1 && memcmp(&before,&s_cdef,sizeof(before))==0);
 assert(text.find("probe_pa_ok=0 probe_pa=00000000")!=std::string::npos);
 assert(text.find("source=independent-checked-probes")!=std::string::npos);
 assert(text.find("detail_rows=24")!=std::string::npos);
 assert(text.find("target_kept=8 target_suppressed=1003")!=std::string::npos);
 // ADMITTED is identity only: original request-cap refusal still applies.
 s_cdef={}; s_cdef.requests=8; candidate_call(cpu);
 assert(s_cdef.capped && !s_cdef.active && s_cdef.requests==9);
}
static void decision_enable(const char *value) {
 if (value) assert(setenv("NS_M18_2043_CDEF16_DECISION",value,1)==0);
 else assert(unsetenv("NS_M18_2043_CDEF16_DECISION")==0);
 s_cdef_decision_enabled=-1;
}
static powerpc_registers decision_cpu(uint32_t handle,uint32_t resload=1) {
 powerpc_registers r={}; r.gpr[1]=0x80000; r.gpr[9]=handle;
 r.gpr[25]=resload; r.gpr[30]=0x26; r.gpr[31]=0x40400;
 return r;
}
static void decision_call(powerpc_registers &r,uint32_t pc) {
 const std::map<uint32_t,uint8_t> before=memory;
 const powerpc_registers regs=r;
 const CdefWindow producer=s_cdef;
 ppc_2043_cdef_instruction(&r,pc,ns2043::cdef_decision_opcode(pc));
 assert(memory==before && memcmp(&r,&regs,sizeof(r))==0);
 assert(memcmp(&s_cdef,&producer,sizeof(producer))==0);
}
static void decision_fixture(uint32_t handle,uint32_t ptr) {
 map_fixture(); s_cdef={}; s_cdef_decision={};
 put32(0x6002e,handle);
 if (handle) put32(handle,ptr);
 if (ptr) {
  put32(ptr-12,0xaba00014); put32(ptr-8,0x20);
  put32(ptr-4,handle-0x40000);
 }
}
static void decision_finish(powerpc_registers &r,uint32_t handle) {
 decision_call(r,0x3f8b73b8);
 r.gpr[27]=0x60026; r.gpr[26]=handle;
 decision_call(r,0x3f8b73d4);
 put32(0x6002e,handle); // fixture executes the intervening guest stw
 decision_call(r,0x3f8b73d8);
 assert(!s_cdef_decision.active && s_cdef_decision.completed==1);
}
static void decision_paths() {
 decision_enable("1");
 // A legal zero-size REL allocation has a nonnull pointee. The guest's
 // loaded r27 selects the bypass, even though no length-path callback fires.
 decision_fixture(0x4044c,0x72000);
 powerpc_registers r=decision_cpu(0x4044c);
 ns_2043_cdef_armed=false; // standalone decision flag is sufficient
 decision_call(r,0x3f8b72ac);
 r.gpr[27]=0x72000; decision_call(r,0x3f8b72c0);
 assert(s_cdef_decision.pointer_seen && s_cdef_decision.rel_ok);
 assert(s_cdef_decision.logical==0 && !s_cdef.active);
 decision_finish(r,0x4044c);
 assert(s_cdef_decision.admitted==1 && s_cdef_decision.completed==1);
 assert(!s_cdef_decision.reload && !s_cdef_decision.resload_off);

 ns_2043_cdef_armed=true; // co-armed: decision sites cannot spend producer rows
 // A zero master pointer instead enters the reload route. A checked REL
 // header is not available at the decision, so no zero-size bypass verdict.
 decision_fixture(0x4044c,0);
 r=decision_cpu(0x4044c); decision_call(r,0x3f8b72ac);
 r.gpr[27]=0; decision_call(r,0x3f8b72c0);
 decision_call(r,0x3f8b72c8);
 assert(s_cdef_decision.reload && !s_cdef_decision.rel_ok);
 decision_finish(r,0x4044c);
 assert(!s_cdef.requests && !s_cdef.rows && !s_cdef.refused && !s_cdef.capped);

 // ResLoad off branches around both the pointee and length decision. An
 // optional helper return can supply a handle when the working slot was NIL.
 decision_fixture(0,0);
 r=decision_cpu(0,0); decision_call(r,0x3f8b72ac);
 decision_call(r,0x3f8b73a8);
 r.gpr[3]=0x40500; decision_call(r,0x3f8b73b4);
 assert(s_cdef_decision.resload_off && s_cdef_decision.optional_store);
 put32(r.gpr[1]+0x38,0x40500); // fixture executes the optional guest stw
 decision_finish(r,0x40500);
 assert(!s_cdef.requests && !s_cdef.rows && !s_cdef.refused && !s_cdef.capped);
}
static void decision_refusals_and_budgets() {
 decision_enable("1");
 decision_fixture(0x4044c,0x72000);
 powerpc_registers r=decision_cpu(0x4044c);
 ns_2043_cdef_armed=false;
 decision_call(r,0x3f8b72ac);
 r.gpr[1]+=4; r.gpr[27]=0x72000;
 decision_call(r,0x3f8b72c0);
 assert(!s_cdef_decision.active && s_cdef_decision.rejected==1);
 // A real r27 can select the bypass while a mismatched checked pointer
 // withholds the zero-size REL claim. The route and metadata are distinct.
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 decision_call(r,0x3f8b72ac);
 put32(0x4044c,0x73000); r.gpr[27]=0x72000;
 decision_call(r,0x3f8b72c0);
 assert(!s_cdef_decision.rel_ok && s_cdef_decision.loaded_ptr==0x72000);
 put32(0x4044c,0x72000);
 decision_finish(r,0x4044c);
 assert(s_cdef_decision.completed==1 && !s_cdef_decision.rel_ok);
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 decision_call(r,0x3f8b72ac); put32(0x6002e,0x40500);
 r.gpr[27]=0x72000; decision_call(r,0x3f8b72c0);
 assert(!s_cdef_decision.active && s_cdef_decision.rejected==1);
 // Map movement after a fresh token likewise cannot pair with the decision.
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 decision_call(r,0x3f8b72ac); put32(0x6002a,0x40683ba4);
 r.gpr[27]=0x72000; decision_call(r,0x3f8b72c0);
 assert(!s_cdef_decision.active && s_cdef_decision.rejected==1);
 // A different resource is not admitted, even when it has a zero-size REL.
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 r.gpr[30]=0x2e; decision_call(r,0x3f8b72ac);
 assert(!s_cdef_decision.active && s_cdef_decision.admitted==0);
 // The fixed output cap affects printing only. A fresh token still admits
 // and completes after all 64 detail rows have been consumed.
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 s_cdef_decision.rows=64;
 decision_call(r,0x3f8b72ac); r.gpr[27]=0x72000;
 decision_call(r,0x3f8b72c0); decision_finish(r,0x4044c);
 assert(s_cdef_decision.omitted==5 && s_cdef_decision.completed==1);
 assert(s_cdef_decision.admitted==1 && !s_cdef.capped);
 // A pre-store row without its actual successor cannot become a binding.
 decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
 decision_call(r,0x3f8b72ac); r.gpr[27]=0x72000;
 decision_call(r,0x3f8b72c0); decision_call(r,0x3f8b73b8);
 r.gpr[27]=0x60026; r.gpr[26]=0x4044c;
 decision_call(r,0x3f8b73d4);
 assert(s_cdef_decision.active && s_cdef_decision.completed==0);
 decision_call(r,0x3f8b72ac);
 assert(s_cdef_decision.unpaired==1 && s_cdef_decision.completed==0);
 // Eight qualified calls are admitted; the ninth cannot consume a token.
 for (unsigned i=0;i<8;++i) {
  decision_fixture(0x4044c,0x72000); r=decision_cpu(0x4044c);
  s_cdef_decision.admitted=i; s_cdef_decision.next_token=i;
  decision_call(r,0x3f8b72ac);
  assert(s_cdef_decision.active && s_cdef_decision.token==i+1);
 }
 r=decision_cpu(0x4044c); decision_call(r,0x3f8b72ac);
 assert(!s_cdef_decision.active && s_cdef_decision.suppressed==1);
 ns_2043_cdef_armed=true;
}
static void decision_default_off_and_opcodes() {
 const uint32_t pcs[]={0x3f8b72ac,0x3f8b72c0,0x3f8b72c8,0x3f8b73a8,
  0x3f8b73b4,0x3f8b73b8,0x3f8b73d4,0x3f8b73d8};
 for (uint32_t pc:pcs) assert(ns2043::cdef_decision_opcode(pc));
 assert(!ns2043::cdef_decision_opcode(0x3f8b72bc));
 decision_enable(nullptr); decision_fixture(0x4044c,0x72000);
 powerpc_registers r=decision_cpu(0x4044c);
 ns_2043_cdef_armed=false; decision_call(r,0x3f8b72ac);
 assert(!s_cdef_decision.active && !s_cdef_decision.admitted);
 decision_enable("true"); decision_call(r,0x3f8b72ac);
 assert(!s_cdef_decision.active && !s_cdef_decision.admitted);
 decision_enable("1");
 const std::map<uint32_t,uint8_t> before=memory;
 const powerpc_registers saved=r;
 ppc_2043_cdef_instruction(&r,0x3f8b72ac,0x60000000);
 assert(memory==before && memcmp(&r,&saved,sizeof(r))==0);
 assert(!s_cdef_decision.active && !s_cdef_decision.admitted);
 ns_2043_cdef_armed=true;
}
int main() {
 candidate_enable(nullptr);
 map_contract(); pio_contract(); window_contract();
 candidate_truth_table(); candidate_default_off(); candidate_budgets();
 decision_default_off_and_opcodes(); decision_paths();
 decision_refusals_and_budgets();
 puts("test_ns_2043_cdef_observer: PASS (production observer contracts; live UNRUN)");
}
