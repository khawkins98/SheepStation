// HOST-ONLY: synthetic CPU/PB/namespace views call the actual production body.
// No guest, allocation authority, PPC execution or live reachability is supplied.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <map>
#include <string>
#include <vector>
static bool admission_trace_on=false;
static std::vector<std::string> admission_trace;
static void admission_trace_add(const std::string &event) {
 if (admission_trace_on) admission_trace.push_back(event);
}
struct TestGprs {
 uint32_t values[32];
 uint32_t &operator[](size_t i) {
  admission_trace_add("g"+std::to_string(i));return values[i];
 }
};
struct powerpc_registers { TestGprs gpr; };
static std::map<uint32_t,uint8_t> code,data;
static bool family=true,context=true;
static uintptr_t owner=17;
static uint64_t scope=23,generation=1;
static unsigned depth=1,reads=0;
static FILE *test_output;
static bool ns_loader_read_family() { admission_trace_add("family");return family; }
static bool ns_loader_read_context(powerpc_registers *,uintptr_t *o,uint64_t *s,unsigned *d) {
 admission_trace_add("context");*o=owner; *s=scope; *d=depth; return context;
}
static uint64_t ns_loader_read_generation() { return generation; }
static bool ns_loader_read_data16(uint32_t ea,uint16_t *out) {
 admission_trace_add("data"+std::to_string(ea));++reads;
 if(!data.count(ea)||!data.count(ea+1)) return false;
 *out=(uint16_t(data[ea])<<8)|data[ea+1]; return true;
}
static bool ns_loader_read_ifetch32(uint32_t ea,uint32_t *out) {
 admission_trace_add("ifetch"+std::to_string(ea));++reads; *out=0;
 for(unsigned i=0;i<4;++i) { if(!code.count(ea+i)) return false; *out=(*out<<8)|code[ea+i]; }
 return true;
}
#undef stderr
#define stderr test_output
#include "../../kpx_cpu/src/cpu/ppc/ppc-loader-read-observer.inc"
#undef stderr
static void bytes(std::map<uint32_t,uint8_t> &m,uint32_t ea,const char *hex) {
 while(*hex) { unsigned v=0; assert(sscanf(hex,"%2x",&v)==1);m[ea++]=v;hex+=2; }
}
static void put16(uint32_t ea,uint16_t v) { data[ea]=v>>8;data[ea+1]=v; }
static void put32(uint32_t ea,uint32_t v) { put16(ea,v>>16);put16(ea+2,v); }
static powerpc_registers fixture() {
 code.clear();data.clear();s_loader_read={};family=context=true;
 owner=17;scope=23;generation=1;depth=1;reads=0;ns_loader_read_on=1;
 // Independently transcribed retained decoded-ROM bytes; external ROM test
 // checks these locations against the authenticated file, not the observer.
 bytes(code,0x680d0010,"807f07204bf9964c807f07204bf99644");
 bytes(code,0x680b0040,"af7800084bfb7e7c");
 bytes(code,0x68069660,"80bc002857a7fdba7f83284080df07b47f04c378409e40fc7f06382e80bf0724573906acab78000094a1ffe092010004531da2d6922100089121000c53a9ec3e537d1b787fa803a6af780002");
 bytes(code,0x68067ec4,"537d1b787fa803a6af780002");
 bytes(data,0x50066770,"41eeffe430c65c4820c120c0584830fc000120c241eeffcc4e75");
 bytes(data,0x500667a2,"611c61caa00260087400611261c0a00331c00a60");
 powerpc_registers r={};r.gpr[1]=0x1000;r.gpr[22]=0x2034;r.gpr[16]=0x2000;
 r.gpr[8]=16;r.gpr[9]=0x3000;r.gpr[10]=0x100;r.gpr[14]=7;
 r.gpr[24]=0x500667a8;r.gpr[27]=0x6008;r.gpr[29]=0x680d0010;
 for(unsigned i=0;i<24;++i) data[0x1000+i]=i;
 put16(0x2010,0x1234);put16(0x2018,7);put32(0x2020,0x3000);
 put32(0x2024,16);put32(0x2028,0xdeadbeef);put16(0x202c,1);put32(0x202e,0x100);
 put16(0xa60,0x4321);return r;
}
static void issue(powerpc_registers &r,unsigned lane=0) {
 ns_loader_read_instruction(&r,0x680d0010,0x807f0720,lane);
}
static void complete(powerpc_registers &r,uint32_t actual=16,uint16_t result=0) {
 r.gpr[24]=0x500667aa;r.gpr[27]=0x7400;r.gpr[29]=0x680b0040;r.gpr[8]=result;
 put32(0x2028,actual);put16(0x2010,result);put32(0x202e,0x100+actual);
 const auto saved=r;const auto bytes_before=data;
 ns_loader_read_instruction(&r,0x680b0040,0xaf780008,2);
 assert(!memcmp(&r,&saved,sizeof(r)) && data==bytes_before);
}
static void conserved() {
 assert(s_loader_read.issued==s_loader_read.completed+s_loader_read.refused_after+unsigned(s_loader_read.pending));
 assert(s_loader_read.rows==s_loader_read.printed+s_loader_read.lost);
 for(unsigned w=0;w<2;++w) for(unsigned lane=0;lane<3;++lane) {
  const auto &l=s_loader_read.lanes[w][lane];
  assert(l.issued==l.completed+l.refused_after+unsigned(s_loader_read.pending&&s_loader_read.bucket==w&&s_loader_read.lane==lane));
  assert(l.rows==l.printed+l.lost);
 }
}
static void positive_and_status() {
 for(unsigned lane=0;lane<3;++lane) for(unsigned mode=0;mode<5;++mode) {
  auto r=fixture();const auto original=data;const auto before=r;
  if(mode==4){r.gpr[8]=0;put32(0x2024,0);}
  issue(r,lane);assert(s_loader_read.pending && s_loader_read.issued==1);
  // The observer reads original fields and never changes CPU or guest bytes.
  if(mode!=4) { assert(!memcmp(&r,&before,sizeof(r)));assert(data==original); }
  complete(r,mode==0?16:mode==1?7:0,mode==3?0xffd9:0);
  assert(s_loader_read.completed==1&&!s_loader_read.pending);conserved();
 }
}
static void negatives() {
 for(unsigned kind=0;kind<30;++kind) {
  auto r=fixture();
  if(kind==0) { ns_loader_read_on=0;issue(r);assert(reads==0&&s_loader_read.slots==0);continue; }
  if(kind==1) { complete(r);assert(s_loader_read.unpaired==1);continue; }
  if(kind==2) { r.gpr[24]=0x500667b2;r.gpr[27]=0x31c0;r.gpr[29]=0x680d0018;ns_loader_read_instruction(&r,0x680d0018,0x807f0720,0);assert(!s_loader_read.issued&&s_loader_read.writes==1);continue; }
  if(kind==3) { family=false;issue(r);assert(s_loader_read.unsupported==1);continue; }
  if(kind==4) { code[0x680d0014]^=1;issue(r);assert(s_loader_read.unsupported==1);continue; }
  if(kind==5) { r.gpr[27]^=1;issue(r);assert(s_loader_read.unsupported==1);continue; }
  if(kind==6) { r.gpr[29]^=8;issue(r);assert(s_loader_read.unsupported==1);continue; }
  if(kind==7) { r.gpr[9]=0xfffffff8;put32(0x2020,r.gpr[9]);issue(r);assert(s_loader_read.refused_issue==1);continue; }
  if(kind==8) { r.gpr[8]=0x80000000;put32(0x2024,r.gpr[8]);issue(r);assert(s_loader_read.refused_issue==1);continue; }
  if(kind==9) { s_loader_read.next=UINT64_MAX;issue(r);assert(s_loader_read.refused_issue==1);continue; }
  if(kind==10) { s_loader_read.issued=64;s_loader_read.completed=64;s_loader_read.bucket_issued[0]=64;s_loader_read.lanes[0][0].issued=s_loader_read.lanes[0][0].completed=64;issue(r);assert(s_loader_read.refused_issue==1);continue; }
  if(kind==27) { r.gpr[10]=0x7fffffffu;put32(0x202e,r.gpr[10]);issue(r);assert(s_loader_read.refused_issue==1);continue; }
  if(kind==28) { ns_loader_read_instruction(&r,0x680d0010,0x60000000,0);assert(s_loader_read.unsupported==1);continue; }
  if(kind==29) { ns_loader_read_instruction(&r,0x680d0010,0x807f0720,9);assert(s_loader_read.unsupported==1);continue; }
  issue(r);assert(s_loader_read.pending);
  if(kind==11) { issue(r);assert(s_loader_read.refused_after==1); }
  if(kind==12) { r.gpr[24]=0x1234;issue(r);assert(s_loader_read.refused_after==1); } // nested non-target
  if(kind==13) { ns_loader_read_instruction(&r,0x680d0018,0x807f0720,0);assert(s_loader_read.refused_after==1); }
  if(kind==14) { ++scope;complete(r);assert(s_loader_read.refused_after==1); } // nested execute return/ABA
  if(kind==15) { ++generation;complete(r);assert(s_loader_read.refused_after==1); }
  if(kind==16) { put32(0x2020,0x4000);complete(r);assert(s_loader_read.refused_after==1); } // PB reuse
  if(kind==17) { data[0x1000]^=1;complete(r);assert(s_loader_read.refused_after==1); }
  if(kind==18) { complete(r,17);assert(s_loader_read.refused_after==1&&!s_loader_read.completed); }
  if(kind==19) { ns_loader_read_instruction(&r,0x6806d7ac,0x7f202120,0);assert(s_loader_read.refused_after==1); }
  if(kind==20) { ns_loader_read_invalidate("execute-scope-exit",0);assert(s_loader_read.refused_after==1); }
  if(kind==21) { ++owner;complete(r);assert(s_loader_read.refused_after==1); }
  if(kind==22) { ++depth;complete(r);assert(s_loader_read.refused_after==1); }
  if(kind==23) { context=false;complete(r);assert(s_loader_read.refused_after==1); }
  if(kind==24) {
   r.gpr[24]=0x500667aa;r.gpr[27]=0x7400;r.gpr[29]=0x680b0040;
   data.erase(0x2028);ns_loader_read_instruction(&r,0x680b0040,0xaf780008,2);
   assert(s_loader_read.refused_after==1);
  }
  if(kind==25) { complete(r,0xffffffffu);assert(s_loader_read.refused_after==1); }
  if(kind==26) { complete(r,0xdeadbeef);assert(s_loader_read.refused_after==1); } // stale issue actual is not success
  conserved();
 }
}
static void output_controls() {
 auto r=fixture();s_loader_read.rows=s_loader_read.printed=128;s_loader_read.bucket_rows[0]=s_loader_read.bucket_printed[0]=128;s_loader_read.lanes[0][0].rows=s_loader_read.lanes[0][0].printed=128;
 issue(r);complete(r);assert(s_loader_read.incomplete&&s_loader_read.lost==2);conserved();
 r=fixture();FILE *saved=test_output;test_output=fopen("/dev/null","r");assert(test_output);
 issue(r);assert(s_loader_read.output_failed&&s_loader_read.lost==1);conserved();
 fclose(test_output);test_output=saved;
}
static void reserved_bucket() {
 auto r=fixture();
 for(unsigned i=0;i<65;++i) {
  r.gpr[24]=0x500667a8;r.gpr[27]=0x6008;r.gpr[29]=0x680d0010;
  r.gpr[8]=16;r.gpr[10]=0x100;put32(0x202e,0x100);
  issue(r);complete(r);
 }
 assert(s_loader_read.bucket_issued[0]==64 && s_loader_read.bucket_incomplete[0]);
 r.gpr[24]=0x500667a8;r.gpr[27]=0x6008;r.gpr[29]=0x680d0010;
 r.gpr[8]=58192;r.gpr[10]=0x100;put32(0x2024,58192);put32(0x202e,0x100);
 issue(r);assert(s_loader_read.pending && s_loader_read.bucket==1);
 complete(r,58192);assert(s_loader_read.bucket_completed[1]==1 && !s_loader_read.bucket_incomplete[1]);
 conserved();
}
// Coherent HOST-ONLY synthetic run using untouched production init/printers.
// Used by offline log consumers; no row or ARMED header is assembled here.
static int receipt_run() {
 test_output=stdout;auto r=fixture();unsetenv("NS_JIT_VERIFY");
 setenv("NS_LOADER_READ_OBSERVE","1",1);ns_loader_read_init();
 auto prepare=[&]() {
  r.gpr[24]=0x500667a8;r.gpr[27]=0x6008;r.gpr[29]=0x680d0010;
  r.gpr[8]=58192;r.gpr[10]=0x100;put32(0x2024,58192);put32(0x202e,0x100);
 };
 prepare();issue(r);complete(r,58192);
 prepare();issue(r);complete(r,7);
 prepare();issue(r);complete(r,0,0xffd9);
 prepare();issue(r);complete(r,0);
 prepare();issue(r);issue(r);complete(r,58192); // retained refusal/unpaired
 prepare();family=false;issue(r);family=true;complete(r,58192);
 conserved();return 0; // atexit emits the real matching SUMMARY/BUCKET/LANE rows
}

static std::string output_text(FILE *f) {
 fflush(f);rewind(f);std::string text;char b[2048];while(fgets(b,sizeof(b),f))text+=b;return text;
}
static std::string original_output(const std::string &text) {
 std::string out;size_t start=0;
 while(start<text.size()) {
  const size_t end=text.find('\n',start),next=end==std::string::npos?text.size():end+1;
  const std::string line=text.substr(start,next-start);
  if(line.find("[LOADER-READ-ADMISSION]")!=0)out+=line;
  start=next;
 }
 return out;
}
static void admission_controls() {
 FILE *saved=test_output;
 const std::vector<std::vector<std::string>> prefixes={
  {"g24","family"},{"g24","family"},{"g24","family","g29"},
  {"g24","family","g29","g27"},{"g24","family","g29","g27","context"},
  {"g24","family","g29","g27","context","ifetch1745682448"}};
 const char *reasons[]={"family","opcode","r29","r27","context","code"};
 for(unsigned kind=0;kind<7;++kind) {
  std::vector<std::string> off_trace;std::string off_text;NsLoaderReadState off_state={};
  for(unsigned enabled=0;enabled<2;++enabled) {
   test_output=tmpfile();assert(test_output);auto r=fixture();
   s_loader_read_admission={};s_loader_read_admission.on=enabled;
   uint32_t op=0x807f0720;
   if(kind==0)family=false;
   if(kind==1)op^=1;
   if(kind==2)r.gpr[29]^=1;
   if(kind==3)r.gpr[27]^=1;
   if(kind==4)context=false;
   if(kind==5)code.erase(0x680d0010);
   const auto before=r;const auto bytes_before=data;const auto code_before=code;
   admission_trace.clear();admission_trace_on=true;
   ns_loader_read_instruction(&r,0x680d0010,op,0);
   admission_trace_on=false;
   assert(!memcmp(&before,&r,sizeof(r))&&data==bytes_before&&code==code_before);
   if(kind<6)assert(admission_trace==prefixes[kind]);
   else assert(s_loader_read.issued==1 && s_loader_read_admission.attempts==0);
   const std::string rows=output_text(test_output);
   if(!enabled) {off_trace=admission_trace;off_text=rows;off_state=s_loader_read;assert(rows.find("LOADER-READ-ADMISSION")==std::string::npos);}
   else {
    assert(admission_trace==off_trace&&original_output(rows)==off_text);
    assert(!memcmp(&off_state,&s_loader_read,sizeof(off_state)));
    if(kind<6)assert(rows.find(std::string("first_failed=")+reasons[kind]+" later_predicates=UNMEASURED")!=std::string::npos && s_loader_read_admission.printed==1);
   }
   fclose(test_output);
  }
 }
 test_output=tmpfile();assert(test_output);auto r=fixture();family=false;
 s_loader_read_admission={};s_loader_read_admission.on=true;
 for(unsigned i=0;i<20;++i)issue(r);
 assert(s_loader_read.unsupported==20 && s_loader_read.refused_issue==20);
 assert(s_loader_read_admission.attempts==20 && s_loader_read_admission.printed==16 && s_loader_read_admission.lost==4 && s_loader_read_admission.capped);
 assert(s_loader_read.rows==20 && s_loader_read.printed==20 && s_loader_read.lost==0);
 fclose(test_output);test_output=tmpfile();assert(test_output);r=fixture();family=false;
 s_loader_read.bucket_rows[0]=128;s_loader_read_admission={};s_loader_read_admission.on=true;
 issue(r);assert(s_loader_read.bucket_rows[0]==129 && s_loader_read.lost==1);
 assert(s_loader_read_admission.printed==0 && s_loader_read_admission.lost==1 && s_loader_read_admission.original_cap_refused==1);
 assert(output_text(test_output).empty());fclose(test_output);
 // A pending return may consume two original rows: invalidation128 then
 // unsupported129. The supplemental stream cannot use the earlier row's room.
 test_output=tmpfile();assert(test_output);r=fixture();issue(r);assert(s_loader_read.pending);
 s_loader_read.bucket_rows[0]=127;s_loader_read_admission={};s_loader_read_admission.on=true;
 context=false;complete(r);
 assert(s_loader_read.bucket_rows[0]==129 && s_loader_read.refused_after==1);
 assert(s_loader_read_admission.printed==0 && s_loader_read_admission.original_cap_refused==1 && s_loader_read_admission.lost==1);
 assert(output_text(test_output).find("LOADER-READ-ADMISSION")==std::string::npos);fclose(test_output);
 // Exercise the real supplemental writer against a non-writable stream,
 // independently of the original row writer; no original state may change.
 test_output=fopen("/dev/null","r");assert(test_output);r=fixture();s_loader_read_admission={};s_loader_read_admission.on=true;
 const auto before=s_loader_read;
 ns_loader_read_admission_reason(NsLoaderReadAdmissionReason::Context,0x680d0010,0);
 assert(s_loader_read_admission.output_failed && s_loader_read_admission.printed==0 && s_loader_read_admission.lost==1);
 ns_loader_read_admission_reason(NsLoaderReadAdmissionReason::Code,0x680d0010,0);
 assert(s_loader_read_admission.attempts==2 && s_loader_read_admission.lost==2 && !memcmp(&before,&s_loader_read,sizeof(before)));
 fclose(test_output);test_output=saved;s_loader_read_admission={};
 puts("HOST-ONLY admission reasons: six first-failure traces, enabled/off parity, all-pass silence, cap/original-cap/output-failure PASS");
}
int main(int argc,char **argv) {
 if(argc==2 && !strcmp(argv[1],"--init-only")) {
  test_output=stdout;ns_loader_read_init();
  printf("INIT observer=%u diagnostic=%u\n",unsigned(ns_loader_read_on),unsigned(s_loader_read_admission.on));
  return 0;
 }
 if(argc==2 && !strcmp(argv[1],"--receipt")) return receipt_run();
 test_output=tmpfile();assert(test_output);
 unsetenv("NS_LOADER_READ_OBSERVE");unsetenv("NS_JIT_VERIFY");ns_loader_read_init();positive_and_status();negatives();output_controls();reserved_bucket();
 ns_loader_read_summary();
 admission_controls();
 rewind(test_output);std::string text;char b[1024];while(fgets(b,sizeof(b),test_output))text+=b;
 for(const char *literal:{"reason=COMPLETE","reason=SHORT","reason=ERROR","READ-RAW","actual=UNKNOWN","lifetime=UNKNOWN","WRITE-EXCLUDED","UNSUPPORTED-LANE"}) assert(text.find(literal)!=std::string::npos);
 fclose(test_output);puts("HOST-ONLY production loader observer: 15 status/lane cases +30 negatives +cap/output/reserved-bucket controls PASS");
}
