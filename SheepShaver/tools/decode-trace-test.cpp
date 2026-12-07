// Synthetic registers; production observer methods and their decode/ISI call
// sites are inserted by test_decode_trace.py. No guest execution is claimed.
// #2210 retired the research vector route, so its raw-fetch seam (and the
// vector/refused/special modes that drove it) is gone; the receipt keeps the
// vector-fetch-success unit, which no producer emits any more.
#include "decode_trace_receipt.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
using uint32=uint32_t; using uint64=uint64_t; using uint8=uint8_t;
static NsDtraceReceipt s_dtrace_receipt;
static const unsigned DTRACE_NANCHORS=3;
static struct {uint32 stat,reloc;} s_dtrace_anchors[3]={{0x100,0x200},{0x300,0x400},{0x500,0x600}};
static struct dtrace_target {uint32 pc,alt;uint64 hits;int nfields;struct{int is_mem;uint32 addr;uint8 reg;}fields[8];} s_dtrace_targets[16];
static int s_dtrace_ntargets=1;
static bool armed=true;
static unsigned foreign=0,reads=0,translations=0;
static bool ns_dtrace_enabled(){return armed;}
static bool probe_should_log(uint64 n){return n%16==0;}
static int ppc_jit_aarch64_lookup_n_insns(uint32){return 4;}
static void ns_vm_activation_observe_exact(void*,uint32,unsigned){foreign++;}
static const unsigned NS_VM_ACT_HOOK_JIT_ENTRY=1;
enum pml_regime_t{PML_IDENTITY,PML_SOFTMMU};
static void *pml_live(){return nullptr;}
static int pml_translate(void*,uint32,uint32*,pml_regime_t*){translations++;return 0;}
static int pml_live_translate_arch_data(uint32,uint32*){translations++;return 0;}
class powerpc_cpu {
public:
 uint32 current=0x100, opcode=0;
 uint32 pc(){return current;}
 uint32 gpr(unsigned n){return n==4?0x20000000:0x11223344+n;}
 uint32 lr(){return 0x12345678;}
 struct CR{uint32 get(){return 0xffffffff;}};
 CR cr(){return CR();}
 struct Regs{uint32 msr=0x10;} state;
 Regs &regs(){return state;}
 uint32 vm_read_memory_4(uint32){reads++;return 0xfeedbeef;}
 void dtrace_probe_instr(uint32 cur_pc,bool isi_attempt=false){foreign++;
 // INSERT_UNIT_SEAM
 }
 void dtrace_log_target(int,uint32,unsigned,uint32);
 void dtrace_count_anchor(uint32,unsigned);
 void dtrace_exact_observation(uint32,unsigned,uint32);
 void dtrace_block_entry_check(uint32);
};
// INSERT_METHODS
int main(int argc,char **argv){
 const char *mode=argc>1?argv[1]:"decode";
 powerpc_cpu cpu;
 auto &t=s_dtrace_targets[0];t.pc=0x100;t.alt=0x200;t.nfields=8;
 for(unsigned i=0;i<8;i++){t.fields[i].is_mem=1;t.fields[i].addr=0x800+i*4;}
 if(strcmp(mode,"off")==0){
  armed=false;{uint32 ipc=0x100;cpu.// INSERT_OFF_CALL
  }
 }else if(strcmp(mode,"jit-middle")==0){
  cpu.dtrace_block_entry_check(0xfc);
  assert(NsDtraceReceipt::read(s_dtrace_receipt.targets[NS_DT_JIT_CONTAINS][0][0])==1);
  assert(NsDtraceReceipt::read(s_dtrace_receipt.targets[NS_DT_JIT_LEADER][0][0])==0);
 }else if(strcmp(mode,"jit-leader")==0){
  cpu.dtrace_block_entry_check(0x100);
  assert(NsDtraceReceipt::read(s_dtrace_receipt.targets[NS_DT_JIT_LEADER][0][0])==1);
 }else if(strcmp(mode,"decode")==0 || strcmp(mode,"isi")==0){
  if(strcmp(mode,"isi")==0){uint32 fetch_pc=0x100;cpu.// INSERT_ISI_CALL
  }else{uint32 ipc=0x100;cpu.// INSERT_DECODE_CALL
  }
 }else if(strcmp(mode,"fields")==0){
  for(unsigned i=0;i<8;i++)t.fields[i].is_mem=2;
  {uint32 ipc=0x100;cpu.// INSERT_FIELDS_CALL
  }
 }else if(strcmp(mode,"max")==0){
  s_dtrace_ntargets=16;
 }
 uint32 tp[16][2]={},ap[3][2];
 for(int i=0;i<s_dtrace_ntargets;i++){tp[i][0]=s_dtrace_targets[i].pc;tp[i][1]=s_dtrace_targets[i].alt;}
 for(unsigned i=0;i<3;i++){ap[i][0]=s_dtrace_anchors[i].stat;ap[i][1]=s_dtrace_anchors[i].reloc;}
 fprintf(stderr,"STATE_BYTES=%zu\n",sizeof(s_dtrace_receipt));
 s_dtrace_receipt.report(stdout,s_dtrace_ntargets,tp,3,ap);
 return 0;
}
