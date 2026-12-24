/* Real closed RAM provider, synthetic CPU authority. The inherited source is
 * only the existing CPU/geometry fixture, not an OF or memory-provider model. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
#define main native_route_fixture_unused_main
#include "test_core99_native_route.cpp"
#undef main
#pragma clang diagnostic pop
#include "../../kpx_cpu/ofci_guest_memory_live.hpp"
#include "../../kpx_cpu/core99_native_execution_live.hpp"

struct Invocation {
 OfciGuestMemoryLive owner;
 const NsOfGuestMemoryProvider &v;
 NsOfGuestInvocation *i;
 NsOfGuestWritePlan *p;
 Invocation():v(owner.provider()),i(nullptr),p(nullptr){CHECK(v.begin(v.opaque,&i)==NS_OF_GUEST_MEMORY_OK);}
 ~Invocation(){if(p)v.release_plan(v.opaque,p);v.end(v.opaque,i);}
 NsOfGuestMemoryStatus read(uint32_t ea,uint32_t n,void *dst){return v.read_copy(v.opaque,i,ea,n,dst);}
 NsOfGuestMemoryStatus plan(const NsOfGuestSpan *spans,uint32_t n){return v.plan_write(v.opaque,i,spans,n,&p);}
 NsOfGuestMemoryStatus validate(){return v.revalidate(v.opaque,p);}
 NsOfGuestMemoryStatus commit(const NsOfGuestOutput *out,uint32_t n){return v.commit(v.opaque,p,out,n);}
};
static void geometry(){GuestDataMmuPhysicalGeometry g;g.ram_count=1;g.ram[0]=GuestDataMmuPhysicalExtent(0,sizeof(ram),reinterpret_cast<uintptr_t>(ram));g.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof(rom),reinterpret_cast<uintptr_t>(rom));CHECK(guest_data_mmu_live_register_geometry(g));}
static uint32_t word(uint32_t a){return (uint32_t(ram[a])<<24)|(uint32_t(ram[a+1])<<16)|(uint32_t(ram[a+2])<<8)|ram[a+3];}
struct ExecutionOwner {
 unsigned seals=0,pumps=0;bool ready=true,seal_ok=true,pump_ok=true;
 static bool can(void *p){return static_cast<ExecutionOwner*>(p)->ready;}
 static bool seal(void *p){auto &o=*static_cast<ExecutionOwner*>(p);++o.seals;return o.seal_ok;}
 static bool pump(void *p){auto &o=*static_cast<ExecutionOwner*>(p);++o.pumps;return o.pump_ok;}
};
alignas(8) static uint8_t cap_ram[0x400000];
static void cap_controls(){
 arch();guest_data_mmu_live_reset_geometry();
 GuestDataMmuPhysicalGeometry g;g.ram_count=2;
 g.ram[0]=GuestDataMmuPhysicalExtent(0,sizeof(ram),reinterpret_cast<uintptr_t>(ram));
 g.ram[1]=GuestDataMmuPhysicalExtent(0x200000,sizeof(cap_ram),reinterpret_cast<uintptr_t>(cap_ram));
 g.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof(rom),reinterpret_cast<uintptr_t>(rom));CHECK(guest_data_mmu_live_register_geometry(g));
 {Invocation x;uint8_t d;for(unsigned k=0;k<512;++k)CHECK(x.read(0x200000+k*0x1000,1,&d)==NS_OF_GUEST_MEMORY_OK);
  CHECK(x.read(0x400000,1,&d)==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;NsOfGuestSpan nine[9]={};CHECK(x.plan(nine,9)==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;NsOfGuestSpan large[]={{0x200000,NS_OFCI_MAX_BUFFER_BYTES+1}};CHECK(x.plan(large,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;uint8_t d[4];CHECK(x.read(sizeof(ram)-2,4,d)==NS_OF_GUEST_MEMORY_REFUSED);}
 guest_data_mmu_live_reset_geometry();geometry();
}
static void execution_controls(){
 using namespace newsheep::core99::internal;
 auto &a=native_aperture();
 uint8_t *back=static_cast<uint8_t*>(mmap(nullptr,kCompatibilitySize,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0));CHECK(back!=MAP_FAILED);
 CHECK(a.set_execution_barrier(barrier));CHECK(a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,getpagesize()));
 device.opaque=&chip;device.supports=supports;device.read=read_chip;device.write=write_chip;CHECK(a.enable(device));
 for(unsigned mode: {0u,1u,2u,4u}){
  arch();ExecutionOwner o;o.ready=mode!=1;o.seal_ok=mode!=2;o.pump_ok=mode!=3;
  NativeExecutionBinding binding={&o,ExecutionOwner::can,ExecutionOwner::seal,ExecutionOwner::pump,nullptr};
  CHECK(!bind_native_execution_owner(binding));cpu_available=false;CHECK(bind_native_execution_owner(binding));cpu_available=true;
  // RAM and a missing/denied translation are never seals.
  auto r=req(0x30000);r.fault_pc=cpu.pc;CHECK(native_execution_before_live(r));CHECK(o.seals==0);
  paged();r=req(kNativeBankBase);r.fault_pc=cpu.pc;
  memset(ram+0x10000,0,0x10000);CHECK(native_execution_before_live(r));CHECK(o.seals==0);
  pte(kNativeBankBase,0x30000);CHECK(native_execution_before_live(r));CHECK(o.seals==0);
  pte(kNativeBankBase,kNativeBankBase,3);r=req(kNativeBankBase,1,true);r.fault_pc=cpu.pc;
  CHECK(native_execution_before_live(r));CHECK(o.seals==0);
  pte(kNativeBankBase,kNativeBankBase);r=req(kNativeBankBase);r.fault_pc=cpu.pc;
  chip.deny=true;CHECK(native_execution_before_live(r));CHECK(o.seals==0);chip.deny=false;
  if(mode==4)r.source=GuestAddress::claim_machine_physical(kNativeBankBase,AccessIntent::DataRead);
  CHECK(native_execution_before_live(r)==(mode==0||mode==4));
  CHECK(o.seals==(mode==0||mode==2?1u:0u));
  if(mode==0){CHECK(native_execution_before_live(r));CHECK(o.seals==1);CHECK(native_execution_after_live());}
  if(mode==1||mode==2)CHECK(!native_execution_after_live());
  cpu_available=false;CHECK(unbind_native_execution_owner());cpu_available=true;
 }
 CHECK(a.reset());CHECK(munmap(back,kCompatibilitySize)==0);
}
int main(){
 arch();geometry(); memset(ram,0xa5,sizeof(ram));
 {OfciGuestMemoryLive m;const auto &v=m.provider();NsOfGuestInvocation *i=nullptr;
  cpu_available=false;CHECK(v.begin(v.opaque,&i)==NS_OF_GUEST_MEMORY_REFUSED);CHECK(!i);cpu_available=true;
  CHECK(m.can_seal());CHECK(m.retire_firmware());CHECK(!m.retire_firmware());CHECK(v.begin(v.opaque,&i)==NS_OF_GUEST_MEMORY_OK);v.end(v.opaque,i);}
 // Read crosses a page; return slots immediately adjacent to input cells are
 // valid, and short/zero publication never reads or overwrites output tails.
 {Invocation x;uint8_t data[17];ram[0xff8]=0x37;CHECK(x.read(0xff8,17,data)==NS_OF_GUEST_MEMORY_OK);CHECK(data[0]==0x37);
  CHECK(!x.owner.can_seal());CHECK(!x.owner.retire_firmware());
  NsOfGuestSpan spans[]={{0x1009,20},{0x3000,12},{0xffffffff,0}};
  CHECK(x.plan(spans,3)==NS_OF_GUEST_MEMORY_OK);CHECK(x.validate()==NS_OF_GUEST_MEMORY_OK);
  uint8_t bytes[]={1,2,3};NsOfGuestOutput out[]={{bytes,3},{nullptr,0},{nullptr,0}};
  CHECK(x.commit(out,3)==NS_OF_GUEST_MEMORY_OK);CHECK(ram[0x1009]==1&&ram[0x100b]==3&&ram[0x100c]==0xa5&&ram[0x3000]==0xa5);
  CHECK(x.commit(out,3)==NS_OF_GUEST_MEMORY_REFUSED);}
 for(unsigned kind=0;kind<5;++kind){Invocation x;uint8_t data[8];CHECK(x.read(0x4000,8,data)==NS_OF_GUEST_MEMORY_OK);
  NsOfGuestSpan spans[]={{kind==0?0x4004u:0x5000u,8},{kind==1?0x5004u:kind==2?0xfffffffcu:kind==3?0u:0xffffffffu,8}};
  CHECK(x.plan(spans,2)==NS_OF_GUEST_MEMORY_REFUSED);CHECK(!x.p);}
 {Invocation x;NsOfGuestSpan spans[]={{0x6000,4},{uint32_t(sizeof(ram)-2),4}};CHECK(x.plan(spans,2)==NS_OF_GUEST_MEMORY_REFUSED);CHECK(ram[0x6000]==0xa5);}
 {Invocation x;NsOfGuestSpan spans[]={{0x50000100,1}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;uint8_t d;CHECK(x.read(0,1,&d)==NS_OF_GUEST_MEMORY_REFUSED);CHECK(x.read(0xffffffff,0,nullptr)==NS_OF_GUEST_MEMORY_OK);}
 // Fresh PTE authority is independent of the legacy PML memo. Input R is set;
 // output C remains clear through planning and only actual prefixes change C.
 paged();memset(ram+0x10000,0,0x10000);
 const uint32_t a=0xf1004000,b=0xf1005000,c=0xf1006000;
 uint32_t pa=pte(a,0x30000),pb=pte(b,0x31000),pc=pte(c,0x32000);
 ram[0x30ffc]=0x6e;
 {Invocation x;uint8_t d[8];CHECK(x.read(a+0xffc,8,d)==NS_OF_GUEST_MEMORY_OK);CHECK(d[0]==0x6e);CHECK(word(pa)&0x100);CHECK(word(pb)&0x100);
  NsOfGuestSpan spans[]={{c,32}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);CHECK(!(word(pc)&0x80));
  uint8_t bytes[]={9,8};NsOfGuestOutput out[]={{bytes,2}};CHECK(x.commit(out,1)==NS_OF_GUEST_MEMORY_OK);
  CHECK((word(pc)&0x180)==0x180);CHECK(ram[0x32000]==9&&ram[0x32001]==8&&ram[0x32002]==0xa5);}
 // Changing target or permissions without memo mutation invalidates whole plan.
 for(unsigned kind=0;kind<5;++kind){pte(b,0x31000);pte(c,0x32000);
  Invocation x;NsOfGuestSpan spans[]={{b,8},{c,8}};CHECK(x.plan(spans,2)==NS_OF_GUEST_MEMORY_OK);
  const uint64_t generation=pml_live_get_mutation_generation();
  if(kind==0)be32(pc,0x33000|2);if(kind==1)be32(pc,0x32000|3);
  if(kind==2)++cpu.scope_serial;if(kind==3)cpu.state.sr[15]^=1;if(kind==4)++cpu.pc;
  CHECK(pml_live_get_mutation_generation()==generation);CHECK(x.validate()==NS_OF_GUEST_MEMORY_REFUSED);
  uint8_t bytes[]={0x99};NsOfGuestOutput out[]={{bytes,1},{bytes,1}};
  CHECK(x.commit(out,2)==NS_OF_GUEST_MEMORY_REFUSED);CHECK(ram[0x31000]==0xa5);
  if(kind==3)cpu.state.sr[15]^=1;
 }
 // Distinct EAs with the same physical bytes conflict; disjoint bytes in that
 // same physical page remain legal. Earlier PTE matches are freshly selected.
 pte(a,0x30000);pte(b,0x30000);pte(c,0x32000);
 {Invocation x;uint8_t d[4];CHECK(x.read(a,4,d)==NS_OF_GUEST_MEMORY_OK);NsOfGuestSpan spans[]={{b+2,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;uint8_t d[4];CHECK(x.read(a,4,d)==NS_OF_GUEST_MEMORY_OK);NsOfGuestSpan spans[]={{b+4,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);}
 {Invocation x;NsOfGuestSpan spans[]={{a,4},{b+2,4}};CHECK(x.plan(spans,2)==NS_OF_GUEST_MEMORY_REFUSED);}
 // Writable-only PP2 in key1 is legal without any destination read. PP3 denies.
 cpu.state.sr[15]|=0x40000000;pte(c,0x32000,2);
 {Invocation x;NsOfGuestSpan spans[]={{c,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);}
 pte(c,0x32000,3);{Invocation x;NsOfGuestSpan spans[]={{c,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 cpu.state.sr[15]&=~0x40000000;
 // Selected HTAB metadata cannot also be guest data (named conservative limit).
 pte(a,pa&~0xfffu);{Invocation x;NsOfGuestSpan spans[]={{a+(pa&0xfffu),4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 // A legal selected slot1 cannot publish over rejected slot0: making that
 // earlier word valid could change subsequent translations during publication.
 memset(ram+0x10000,0,0x10000);pa=pte(a,0x30000);
 const uint32_t slot0=pa-4;
 be32(slot0+8,word(slot0));be32(slot0+12,word(slot0+4));be32(slot0,0);
 // A second mapping sends output into the first rejected candidate word.
 pte(b,slot0&~0xfffu);
 {Invocation x;uint8_t d;CHECK(x.read(a,1,&d)==NS_OF_GUEST_MEMORY_OK);
  NsOfGuestSpan spans[]={{b+(slot0&0xfffu),4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 // Secondary PTE selection, plus BAT privilege/protection and mapped RAM.
 memset(ram+0x10000,0,0x10000);
 uint32_t page=(c>>12)&0xffff,hash=(0x123^page)&0x7ffff,sec=0x10000|(((~hash)&0x3ff)<<6);
 be32(sec,0x80000000|(0x123<<7)|0x40|(page>>10));be32(sec+4,0x32000|2);
 {Invocation x;NsOfGuestSpan spans[]={{c,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);}
 arch();cpu.state.msr=0x10;cpu.state.bat[8]=0x10000002;cpu.state.bat[9]=2;
 {Invocation x;NsOfGuestSpan spans[]={{0x10004000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);}
 cpu.state.bat[9]=3;{Invocation x;NsOfGuestSpan spans[]={{0x10004000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 cpu.state.msr|=0x4000;{Invocation x;NsOfGuestSpan spans[]={{0x10004000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_REFUSED);}
 cap_controls();
 execution_controls();
 // Geometry reset, direct aperture (no registry epoch bump), trapped owner.
 arch();{Invocation x;NsOfGuestSpan spans[]={{0x6000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);
  guest_data_mmu_live_reset_geometry();geometry();CHECK(x.validate()==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;NsOfGuestSpan spans[]={{0x6000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);
  uint64_t epoch=MMIOBusRegistryGeneration();MMIODevice d={"of-direct-overlap",nullptr,nullptr,nullptr,nullptr};
  CHECK(MMIOBusRegister(0x6000,0x1000,MMIO_APERTURE,&d));CHECK(epoch==MMIOBusRegistryGeneration());CHECK(x.validate()==NS_OF_GUEST_MEMORY_REFUSED);}
 {Invocation x;NsOfGuestSpan spans[]={{0x7000,4}};CHECK(x.plan(spans,1)==NS_OF_GUEST_MEMORY_OK);
  MMIODevice d={"of-trapped-overlap",nullptr,pic_read,pic_write,nullptr};CHECK(MMIOBusRegister(0x7000,0x1000,MMIO_TRAPPED,&d));CHECK(x.validate()==NS_OF_GUEST_MEMORY_REFUSED);}
 guest_data_mmu_live_reset_geometry();
 printf("ofci-cpu-memory: ALL PASS (%u checks), real provider/synthetic CPU; no guest entry/binding claim\n",checks);
}
