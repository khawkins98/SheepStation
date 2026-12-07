// Executes the exact production bytes. Traps deliberately destroy all scratch
// registers and CCR; only OS-preserved D3-D7/A2-A6 survive. This tests the frame,
// branch encodings, ownership refusal and allocation/disposal protocol, not the
// real File Manager's asynchronous I/O or interrupt delivery.
#include "volume_mount_stub_bytes.hpp"
#include "emul_op_catalog.h"
#include <array>
#include <cstdio>
#include <stdexcept>
#include <map>
static const uint32_t base = 0x50000000, home = base + kVolumeMountStubOffset;
static const uint16_t op = M68K_EMUL_OPCODE_BASE + M68K_EMUL_SELECTOR_VOLUME_MOUNT;
struct Model {
 std::vector<uint8_t> code;
 std::array<uint32_t,16> regs, saved;
 uint32_t pc, phase, generation;
 uint16_t ccr, initial_ccr;
 std::map<uint32_t,uint16_t> stack;
 bool alloc, fill, active, finished, mounted, disposed, complete, abandoned;
 int calls, result;
 Model(bool a=true, bool f=true): code(VolumeMountStubBytes(op)), pc(home), phase(0),
 generation(7), ccr(0x15), initial_ccr(ccr), alloc(a),fill(f),active(true),
 finished(false),mounted(false),disposed(false),complete(false),abandoned(false),calls(0),result(-999) {
  for(unsigned i=0;i<16;++i) regs[i]=0x12340000+i;
  regs[15]=0x10000; saved=regs;
  regs[3]=0x1234;regs[4]=0x5678;regs[5]=generation;
 }
 void require(bool b) { if(!b)throw std::runtime_error("model invariant"); }
 uint16_t word(uint32_t p) {require(p>=home && p+1<home+code.size());unsigned n=p-home;return (code[n]<<8)|code[n+1];}
 void scratch(){regs[0]=0xdead;regs[1]=0xbeef;regs[2]=0xbad;regs[8]=0xaa;regs[9]=0xbb;ccr=0;}
 bool owns(uint32_t step){return VolumeMountOwnsStep(active,phase,step,regs[2],
  0x123400005678ULL,((uint64_t)regs[3]<<32)|regs[4],generation,regs[5],base,
  pc,saved[15],regs[15]);}
 void run(){
  for(unsigned steps=0;steps<100 && !finished;++steps){
   uint16_t w=word(pc);pc+=2;
   switch(w){
    case 0x42e7:regs[15]-=2;stack[regs[15]]=ccr;break;
    case 0x707a:regs[0]=122;ccr=0;break;
    case 0xa71e:require(regs[0]==122);++calls;scratch();regs[8]=alloc?0x20000:0;break;
    case 0x2448:regs[10]=regs[8];break;
    case 0x7200:case 0x7201:case 0x7202:regs[1]=w&0xff;ccr=regs[1]?0:4;break;
    case 0x243c:regs[2]=((uint32_t)word(pc)<<16)|word(pc+2);pc+=4;ccr=0;break;
    case op:{
     unsigned step=regs[1];require(owns(step));
     if(step==kVolumeMountFill){bool ok=alloc&&fill;regs[0]=ok;result=ok?0:alloc?-50:-108;phase=ok?1:2;}
     else if(step==kVolumeMountDone){result=(int16_t)regs[0];phase=2;}
     else {require(ccr==initial_ccr);require(regs[15]==saved[15]);regs=saved;pc=0x50012346;active=false;complete=!abandoned;finished=true;}
     break;
    }
    case 0x4a80:ccr=regs[0]?0:4;break;
    case 0x670e:case 0x6702:if(ccr&4)pc+=(int8_t)(w&0xff);break;
    case 0x204a:regs[8]=regs[10];break;
    case 0xa00f:require(alloc&&fill&&regs[8]==0x20000);require(!mounted);mounted=true;++calls;scratch();regs[0]=(uint32_t)-35;break;
    case 0x2008:regs[0]=regs[8];ccr=regs[0]?0:4;break;
    case 0xa01f:require(alloc&&regs[8]==0x20000);require(!disposed);disposed=true;++calls;scratch();break;
    case 0x44df:ccr=stack[regs[15]];regs[15]+=2;break;
    default:throw std::runtime_error("unexpected instruction");
   }
  }
  require(finished && regs==saved && pc==0x50012346 && !active);
  require(mounted==(alloc&&fill));require(disposed==alloc);
  require(calls==(alloc?(fill?3:2):1));require(result==(alloc?(fill?-35:-50):-108));
 }
};
static bool works(std::vector<uint8_t> code){try{for(int a=0;a<2;++a)for(int f=0;f<2;++f){Model m(a,f);m.code=code;m.run();}return true;}catch(...){return false;}}
int main(){
 try{
  if(!works(VolumeMountStubBytes(op)))return 1;
  // Every owner predicate refuses independently; a prior-generation callback
  // cannot touch a new continuation, even with identical request/stack/PC.
  Model m;m.pc=home+kVolumeMountStepPc[0];m.regs[15]-=2;m.regs[2]=kVolumeMountMagic;
  m.require(m.owns(0));
  m.active=false;m.require(!m.owns(0));m.active=true;
  ++m.generation;m.require(!m.owns(0));--m.generation;
  ++m.regs[4];m.require(!m.owns(0));--m.regs[4];
  ++m.regs[2];m.require(!m.owns(0));--m.regs[2];
  ++m.pc;m.require(!m.owns(0));--m.pc;
  ++m.regs[15];m.require(!m.owns(0));--m.regs[15];
  m.require(!m.owns(1));m.require(!m.owns(0xffffffff));
  Model late;late.abandoned=true;late.run();late.require(!late.active&&!late.complete);
  // No work means no redirect and no guest trap: the saved idle frame remains.
  Model idle;idle.active=false;idle.require(!idle.owns(0));idle.require(idle.calls==0);
  const unsigned mutations[]={1,3,5,7,9,15,17,19,21,23,25,27,33,35,37,39,41,43,45,51,53,55};
  for(unsigned n:mutations){auto c=VolumeMountStubBytes(op);c[n]^=1;if(works(c)){std::fprintf(stderr,"survived mutation %u\n",n);return 1;}}
  std::puts("volume mount stub: PASS (four paths, ownership, abandonment, mutations)");return 0;
 }catch(...){return 1;}
}
