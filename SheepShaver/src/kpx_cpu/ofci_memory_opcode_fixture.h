#ifndef NEWSHEEP_OFCI_MEMORY_OPCODE_FIXTURE_H
#define NEWSHEEP_OFCI_MEMORY_OPCODE_FIXTURE_H
#include "ofci_guest_memory_live.hpp"
#include "trampoline_ofci_shim.h"
#include <string>
/* Only the process-isolated, validated opcode fixture can bind this owner.
 * The guest executes the real OF SHEEP entry and strict marshaller; no callsite
 * interception, injected CPU snapshot or flat pointer provider is used. The
 * backend is deliberately unavailable: getprop needs no NVRAM data/persistence. */
static bool ns_ofci_memory_fixture_active;
extern "C" void ns_ofci_memory_fixture_note(const char *phase,uint32 value) {
 if(ns_ofci_memory_fixture_active)fprintf(stderr,"[OFCI-CPU-FIXTURE] actual_entry phase=%s value=%08x\n",phase,value);
}
class NsOfciMemoryOpcodeFixture {
 const NsTestDataMmuFixture &fixture_;
 sheepshaver_cpu *cpu_;
 newsheep::nkdr::OfciGuestMemoryLive memory_;
 of_ci_context *ctx_;
 unsigned no_tls_;
 bool instruction_lease_,exit_,warm_,chain_,cycle_;
 unsigned effects_,warm_witness_;
 uint8 expected_[32];
 static int unavailable_snapshot(void*,uint8_t*) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static int unavailable_prepare(void*,uint32_t,const uint8_t*,size_t,void**) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static void *unavailable_persist(void*,void*) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static int unavailable_finish(void*,void*) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static int unavailable_ack(void*,void*,bool) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static void unavailable_dispose(void*,void *ticket,void *receipt) {if(ticket||receipt)abort();}
 static void unavailable_execute(void*,void(*)(void*),void*) {fprintf(stderr,"[OFCI-CPU-FIXTURE] unexpected NVRAM backend callback\n");abort();}
 static bool effect_available(void*,of_ci_effect_kind kind){return kind==OF_EFFECT_EXIT;}
 static int effect_prepare(void*,of_ci_effect_kind kind,uint32_t,uint32_t,uint32_t,uint32_t *result,uint64_t *ticket){
  if(kind!=OF_EFFECT_EXIT)return 1;*result=0;*ticket=1;return 0;
 }
 static void effect_finish(void *p,uint64_t ticket,bool delivered){
  if(ticket!=1)abort();if(delivered)++static_cast<NsOfciMemoryOpcodeFixture*>(p)->effects_;
 }
 static bool unused_can(void*){return false;}
 static bool unused_seal(void*){return false;}
 static bool idle_pump(void*){return true;}
 static bool pending_exit(void *p){
  auto &s=*static_cast<NsOfciMemoryOpcodeFixture*>(p);
  if(!s.memory_.healthy_and_drained())abort();return of_ci_nvram_exit_pending(s.ctx_);
 }
public:
 NsOfciMemoryOpcodeFixture(const NsTestDataMmuFixture &fixture,sheepshaver_cpu *cpu)
 :fixture_(fixture),cpu_(cpu),ctx_(NULL),no_tls_(0),instruction_lease_(s_opcode_test_v0227_instruction_mmu_scope),exit_(false),warm_(false),chain_(false),cycle_(false),effects_(0),warm_witness_(0),expected_() {
  const char *mode=getenv("NS_TEST_OFCI_CPU");if(!mode||!*mode)return;
  cycle_=!strcmp(mode,"exit-cycle");
  exit_=!strncmp(mode,"exit",4);warm_=cycle_||!strcmp(mode,"exit-warm")||!strcmp(mode,"exit-warm-chain");chain_=cycle_||!strcmp(mode,"exit-warm-chain");
  if((strcmp(mode,"getprop")&&strcmp(mode,"exit")&&strcmp(mode,"exit-warm")&&strcmp(mode,"exit-warm-chain")&&strcmp(mode,"exit-cycle")) || !fixture.validated || !fixture.scope_entered ||
     fixture.scenario!=NS_TEST_DATA_MMU_GATE_OFF || s_in_batch || getenv("NS_TEST_NATIVE_GUARD"))abort();
  const auto &v=memory_.provider();NsOfGuestInvocation *inv=NULL;
  if(v.begin(v.opaque,&inv)!=NS_OF_GUEST_MEMORY_REFUSED || inv)abort();++no_tls_;
  of_nvram_backend backend={this,unavailable_snapshot,unavailable_prepare,unavailable_persist,
   unavailable_finish,unavailable_ack,unavailable_dispose,this,unavailable_execute};
  ctx_=of_ci_create_core99_nvram(&backend);if(!ctx_)abort();
  const uint32 ph=of_dt_finddevice(ctx_,"/nvram");if(!ph)abort();
  if(of_dt_getproplen(ctx_,ph,"compatible")!=12)abort();
  memcpy(expected_,"nvram,flash",12);
  uint8 *low=fixture.low_ram;
  memset(low+0x2400,0x5c,64);memset(low+0x2ffc,0xa7,32);
  memcpy(low+0x2800,"getprop",8);memcpy(low+0x2820,"compatible",11);
  uint32 cells[]={0x2800,4,1,ph,0x2820,0x2ffc,32,0x5c5c5c5c};
  for(unsigned k=0;k<8;++k)ns_test_data_mmu_store_be32(low+0x2400+k*4,cells[k]);
  s_opcode_test_v0227_instruction_mmu_scope=true;
  cpu->set_msr_for_test(0);
  pml_live_notify_msr(0);
  cpu->set_register(powerpc_registers::GPR(3),any_register(0x2400u));
  ns_ofci_shim_bind_strict(ctx_,&v);
  ns_ofci_memory_fixture_active=true;
  if(exit_){
   of_ci_effect_authority effect={this,effect_available,effect_prepare,effect_finish};
   if(!of_ci_nvram_bind_effects(ctx_,NULL,&effect))abort();
   newsheep::core99::internal::NativeExecutionBinding binding={this,unused_can,unused_seal,idle_pump,pending_exit};
   if(!newsheep::core99::internal::bind_native_execution_owner(binding))abort();
   // Warm the SAME entry and its LR continuation before delivering exit. This
   // positive control proves the poison instruction can execute in this lane.
   ns_test_data_mmu_store_be32(Mac2HostAddr(RAMBase+0x6000),0x38e70001u); // addi r7,r7,1
   ns_test_data_mmu_store_be32(Mac2HostAddr(RAMBase+0x6004),0x18000001u); // EXEC_RETURN
   ns_test_data_mmu_store_be32(Mac2HostAddr(RAMBase+0x5000),ns_ofci_shim_opcode());
   cpu->set_register(powerpc_registers::LR,any_register(RAMBase+0x6000));
   cpu->set_register(powerpc_registers::GPR(7),any_register(0x76543210u));
   if(warm_&&!cycle_){
    cpu->execute(RAMBase+0x4000);
    if(uint32(cpu->get_register(powerpc_registers::GPR(7)).i)!=0x76543211u || !memory_.can_seal() ||
       !of_ci_nvram_can_seal(ctx_) || effects_)abort();
    ++warm_witness_;
   }
   // Data changes only: compiled entry/continuation bytes and policy survive.
   if(cycle_){
    // First real getprop returns here, changes its OWN CHRP request in guest
    // instructions, and revisits the same warmed branch/shim in one CPU scope.
    const uint32 continuation[]={0x38e70001u,0x39290001u,0x2c090002u,0x418200f4u,
     0x38800000u,0x90802404u,0x90802408u,0x3c806578u,0x60846974u,
     0x90802800u,0x98002804u,0x38602400u,0x4bffdfd0u};
    for(unsigned k=0;k<sizeof(continuation)/sizeof(continuation[0]);++k)
     ns_test_data_mmu_store_be32(Mac2HostAddr(RAMBase+0x6000+k*4),continuation[k]);
    ns_test_data_mmu_store_be32(Mac2HostAddr(RAMBase+0x6100),0x18000001u);
    }else{
    memcpy(low+0x2800,"exit",5);
    ns_test_data_mmu_store_be32(low+0x2404,0);ns_test_data_mmu_store_be32(low+0x2408,0);
   }
   cpu->set_register(powerpc_registers::GPR(3),any_register(0x2400u));
   cpu->set_register(powerpc_registers::GPR(7),any_register(0x12345678u));
  }
  fprintf(stderr,"[OFCI-CPU-FIXTURE] bound real_provider=1 no_tls_refused=1 expected_bytes=12\n");
 }
 ~NsOfciMemoryOpcodeFixture() {
  if(!ctx_)return;
  const uint8 *low=fixture_.low_ram;
  const uint32 poison=uint32(cpu_->get_register(powerpc_registers::GPR(7)).i);
  if(cycle_)warm_witness_=poison==0x12345679u?1:0;
  const bool pending=exit_ && of_ci_nvram_exit_pending(ctx_);
  // Constructor's nested warm execute ended. This destructor runs only AFTER
  // the judged outer execute returns, so consuming exit cannot resume guest.
  const bool consumed=pending && of_ci_nvram_consume_exit(ctx_);
  const bool normal=uint32(cpu_->get_register(powerpc_registers::GPR(3)).i)==0 &&
   ns_test_data_mmu_load_be32(low+0x241c)==12 && !memcmp(low+0x2ffc,expected_,12) &&
   ns_test_data_mmu_load_be32(low+0x3008)==0xa7a7a7a7 &&
   ns_test_data_mmu_load_be32(low+0x2400)==0x2800 && memory_.can_seal() && of_ci_nvram_can_seal(ctx_);
  const bool ok=exit_?(pending&&consumed&&effects_==1&&poison==(cycle_?0x12345679u:0x12345678u)&&
   warm_witness_==unsigned(warm_)&&memory_.can_seal()&&(!chain_||uint32(cpu_->get_register(powerpc_registers::GPR(8)).i)==2)):normal;
  const std::string path=std::string(getenv("NS_TEST_DATA_MMU_OUT"))+".ofci";
  FILE *out=fopen(path.c_str(),"w");if(!out)abort();
  fprintf(out,"delivered=%u no_tls_refused=%u bytes=%u tail=%08x drained=%u\n",ok,no_tls_,
   ns_test_data_mmu_load_be32(low+0x241c),ns_test_data_mmu_load_be32(low+0x3008),memory_.can_seal());
  fprintf(out,"exit=%u consumed=%u effects=%u warm=%u poison=%08x branch=%u\n",exit_,consumed,effects_,warm_witness_,poison,uint32(cpu_->get_register(powerpc_registers::GPR(8)).i));fclose(out);
  if(exit_&&!newsheep::core99::internal::unbind_native_execution_owner())abort();
  s_opcode_test_v0227_instruction_mmu_scope=instruction_lease_;
  ns_ofci_memory_fixture_active=false;
  ns_ofci_shim_bind_strict(NULL,NULL);of_ci_destroy(ctx_);
  if(!ok)abort();
  fprintf(stderr,"[OFCI-CPU-FIXTURE] delivered real_strict_entry=1 bytes=12 tail_preserved=1 drained=1\n");
 }
};
#endif
