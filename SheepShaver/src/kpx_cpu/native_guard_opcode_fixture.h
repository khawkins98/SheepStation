#ifndef NS_NATIVE_GUARD_OPCODE_FIXTURE_H
#define NS_NATIVE_GUARD_OPCODE_FIXTURE_H
#include "core99_native_aperture.h"
#include "core99_native_route.hpp"
#include "native_durable_opcode_fixture.h"
extern "C" void ns_m18_bat_arena_notify_bat(uint32,uint32);

// Only included next to the private opcode fixtures in sheepshaver_glue.cpp.
// Deliberately no normal-boot call, ROM admission change or chip implementation.
class NsNativeGuardOpcodeFixture;
static NsNativeGuardOpcodeFixture *ns_native_guard_opcode_fixture;
class NsNativeGuardOpcodeFixture {
 uint8 *back_;
 const NsTestDataMmuFixture &fixture_;
 sheepshaver_cpu *cpu_;
 bool instruction_lease_, data_lease_;
 unsigned reads_, writes_;
 uint64_t code_before_;
 bool warm_entry_;
 uint64_t warm_epoch_;
 uint64_t code_hash() const {
  uint64_t h=14695981039346656037ull;const uint8 *code=Mac2HostAddr(RAMBase+0x4000u);
  for(unsigned i=0;i<64;++i){h^=code[i];h*=1099511628211ull;}return h;
 }
 uint8 bytes_[0x10000];
 std::unique_ptr<NsNativeDurableOpcodeOwner> durable_;
 static bool barrier() {
  if(!newsheep::core99::native_engine_ownership().transition_allowed(
       newsheep::core99::native_aperture().active()))return false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
  ppc_jit_aarch64_flush();
#endif
  return true;
 }
 static bool supports(void*,uint32_t off,unsigned n,bool) {
  return off>=0x4000 && uint64_t(off)+n<=0x8000;
 }
 static bool read(void *owner,uint32_t off,unsigned n,uint64_t *value) {
  auto &f=*static_cast<NsNativeGuardOpcodeFixture*>(owner);++f.reads_;
  uint64_t v=0;for(unsigned i=0;i<n;++i)v=(v<<8)|f.bytes_[off+i];*value=v;
  fprintf(stderr,"[CORE99-NATIVE-FIXTURE] IO read offset=%x width=%u\n",off,n);
  return true;
 }
 static bool write(void *owner,uint32_t off,unsigned n,uint64_t value) {
  auto &f=*static_cast<NsNativeGuardOpcodeFixture*>(owner);++f.writes_;
  for(unsigned i=0;i<n;++i)f.bytes_[off+n-1-i]=value>>(8*i);
  fprintf(stderr,"[CORE99-NATIVE-FIXTURE] IO write offset=%x width=%u\n",off,n);
  return true;
 }
public:
 explicit NsNativeGuardOpcodeFixture(const NsTestDataMmuFixture &fixture, sheepshaver_cpu *cpu)
 : back_(NULL),fixture_(fixture),cpu_(cpu),instruction_lease_(s_opcode_test_v0227_instruction_mmu_scope),
   data_lease_(s_opcode_test_v0227_data_mmu_scope),reads_(0),writes_(0),code_before_(0),warm_entry_(false),warm_epoch_(0),bytes_() {
  const char *mode=getenv("NS_TEST_NATIVE_GUARD");
  if(!mode || !*mode)return;
  if(!fixture.validated || !fixture.scope_entered ||
     fixture.scenario!=NS_TEST_DATA_MMU_GATE_OFF || s_in_batch ||
     (strcmp(mode,"flash") && strcmp(mode,"ram") && strcmp(mode,"denied") && strcmp(mode,"missing") && strcmp(mode,"split") && strcmp(mode,"real") && strcmp(mode,"bat") && strcmp(mode,"literal-ram") && strcmp(mode,"bat-ram") && strcmp(mode,"bat-ro") && strcmp(mode,"bat-lower") && strcmp(mode,"bat-change") && strcmp(mode,"prealias") && strcmp(mode,"warm"))) {
   fprintf(stderr,"[CORE99-NATIVE-FIXTURE] REJECT fixture/mode\n");abort();
  }
  using namespace newsheep::core99;
  code_before_=code_hash();
  back_=static_cast<uint8*>(mmap(NULL,kCompatibilitySize,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
  if(back_==MAP_FAILED){back_=NULL;abort();}
  for(unsigned i=0;i<sizeof(bytes_);++i)bytes_[i]=uint8((i*17u)^(i>>8)^0xa3);
  ns_test_data_mmu_store_be32(bytes_+0x4120,0x11223344);
  auto &a=native_aperture();
  NativeDevice device;device.opaque=this;device.supports=supports;device.read=read;device.write=write;
  const char *owner_mode=getenv("NS_TEST_NATIVE_OWNER");
  if(owner_mode && *owner_mode){
   if(strcmp(owner_mode,"probe")){
    if((strcmp(owner_mode,"durable")&&strcmp(owner_mode,"queue")) || strcmp(mode,"flash"))abort();
   }else if(strcmp(mode,"ram")&&strcmp(mode,"denied")&&strcmp(mode,"literal-ram"))abort();
   durable_.reset(new NsNativeDurableOpcodeOwner);device=durable_->device();
  }
  if(!a.set_execution_barrier(barrier) ||
     !a.configure_backing(reinterpret_cast<uintptr_t>(back_),kCompatibilityBase,kCompatibilitySize,getpagesize()))abort();
  if(!strcmp(mode,"prealias")) {
   // Exercise the real legacy host publisher with an explicitly synthetic
   // disjoint EA window. Its partial/success history must forbid activation.
   ns_m18_bat_arena_notify_bat(537,0);
   ns_m18_bat_arena_notify_bat(536,0x20000002u);
  }
  if(!strcmp(mode,"warm")) {
   cpu->execute(RAMBase+0x4000u); // Old policy, original source, no native owner.
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
   const char *jit=getenv("NS_USE_JIT");
   if(jit && !strcmp(jit,"1")) {
    warm_entry_=ppc_jit_aarch64_lookup_fast(RAMBase+0x4000u)!=NULL;
    warm_epoch_=ppc_jit_aarch64_canonical_shape_epoch();
    if(!warm_entry_)abort();
   }
#endif
  }
  const bool enabled=a.enable(device);
  if(!strcmp(mode,"prealias")) {
   if(enabled || a.active())abort();
   record(true);
   if(!a.reset())abort();munmap(back_,kCompatibilitySize);back_=NULL;
   fprintf(stderr,"[CORE99-NATIVE-FIXTURE] activation-refused prior_alias=1 active=0\n");
   exit(42); // Closed test result, never a guest recovery or normal boot path.
  }
  if(!enabled)abort();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
  if(warm_entry_ && (ppc_jit_aarch64_lookup_fast(RAMBase+0x4000u)!=NULL ||
     ppc_jit_aarch64_canonical_shape_epoch()==warm_epoch_))abort();
#endif
  if(a.disable() || !a.active())abort(); // Production revocation requires teardown.
  ns_native_guard_opcode_fixture=this;
  if(durable_ && durable_->program()) {
   ns_test_data_mmu_store_be32(fixture.low_ram+fixture.pte1_pa,0xff006002u);
  } else if(!strcmp(mode,"split")) {
   // Full-span unsupported operations must stop before the first RAM piece,
   // not after modifying it on the way to a chip-owned second page.
   const uint32 ea=0x10012ff0u,next=0x10013000u,page=(next>>12)&0xffff;
   const uint32 group=ns_test_data_mmu_pteg(NS_TEST_DATA_MMU_VSID,page,NS_TEST_DATA_MMU_SDR1);
   ns_test_data_mmu_store_be32(fixture.low_ram+group,0x80000000u|(NS_TEST_DATA_MMU_VSID<<7)|(page>>10));
   ns_test_data_mmu_store_be32(fixture.low_ram+group+4,kNativeBankBase|2);
   ns_test_data_mmu_store_be32(fixture.low_ram+0x00200ff0u,0x87654321u);
   ns_test_data_mmu_store_be32(Mac2HostAddr(ea),0x87654321u);
   cpu->set_register(powerpc_registers::GPR(3),any_register(ea));
   cpu->set_register(powerpc_registers::GPR(5),any_register(0x55aa5aa5u));
  } else if(!strcmp(mode,"real")) {
   cpu->set_register(powerpc_registers::GPR(3),any_register(kNativeBankBase+0x120u));
   cpu->set_msr_for_test(0);
  } else if(!strncmp(mode,"bat",3)) {
   // The test program executes the two real mtspr instructions itself.
   cpu->set_register(powerpc_registers::GPR(3),any_register(0x10004120u));
   cpu->set_register(powerpc_registers::GPR(8),any_register(0x10000002u));
   const uint32 lower=!strcmp(mode,"bat-ram")?2u:!strcmp(mode,"bat-ro")?3u:0xff000002u;
   cpu->set_register(powerpc_registers::GPR(9),any_register(lower));
   cpu->set_register(powerpc_registers::GPR(10),any_register(2u));
   cpu->set_register(powerpc_registers::GPR(11),any_register(0u));
   const uint32 page=(0x10004120u>>12)&0xffff;
   const uint32 group=ns_test_data_mmu_pteg(NS_TEST_DATA_MMU_VSID,page,NS_TEST_DATA_MMU_SDR1);
   ns_test_data_mmu_store_be32(fixture.low_ram+group,0x80000000u|(NS_TEST_DATA_MMU_VSID<<7)|(page>>10));
   ns_test_data_mmu_store_be32(fixture.low_ram+group+4,0x10004002u); // identity PTE fallback after invalidation.
   ns_test_data_mmu_store_be32(fixture.low_ram+0x4120u,0x66778899u);
   ns_test_data_mmu_store_be32(Mac2HostAddr(0x10004120u),0x99887766u);
  } else if(!strcmp(mode,"literal-ram")) {
   // The program installs SR15 itself; its literal bank EA must then reach
   // ordinary physical RAM, never the protected numerical host alias.
   const uint32 ea=kNativeBankBase+0x120u,page=(ea>>12)&0xffff;
   const uint32 group=ns_test_data_mmu_pteg(NS_TEST_DATA_MMU_VSID,page,NS_TEST_DATA_MMU_SDR1);
   ns_test_data_mmu_store_be32(fixture.low_ram+group,0x80000000u|(NS_TEST_DATA_MMU_VSID<<7)|(page>>10));
   ns_test_data_mmu_store_be32(fixture.low_ram+group+4,0x00200002u);
   cpu->set_register(powerpc_registers::GPR(3),any_register(ea));
   cpu->set_register(powerpc_registers::GPR(8),any_register(NS_TEST_DATA_MMU_VSID));
  } else if(strcmp(mode,"ram"))
   ns_test_data_mmu_store_be32(fixture.low_ram+fixture.pte1_pa,kNativeBankBase|(strcmp(mode,"denied")?2:3));
  // These lexical leases authenticate the pre-existing synthetic fixture only.
  // The production DSI preflight remains intact. "missing" must fail it.
  s_opcode_test_v0227_instruction_mmu_scope=true;
  if(!strcmp(mode,"missing"))s_opcode_test_v0227_data_mmu_scope=false;
  fprintf(stderr,"[CORE99-NATIVE-FIXTURE] begin mode=%s active=1 reads=0 writes=0\n",mode);
 }
 void record(bool refused){
  if(!back_)return;
  using namespace newsheep::core99;
  const char *path=getenv("NS_TEST_DATA_MMU_OUT");
  const std::string out=std::string(path)+".native";
  FILE *file=fopen(out.c_str(),"w");if(!file)abort();
  fprintf(file,"reads=%u writes=%u chip_word=%08x chip_next_word=%08x active=%u refused=%u gpr5=%08x gpr7=%08x first_ram_word=%08x direct_first_word=%08x bat_ram_word=%08x bat_direct_word=%08x code_before=%016llx code_after=%016llx warm_entry=%u\n",reads_,writes_,
   ns_test_data_mmu_load_be32(bytes_+0x4120),ns_test_data_mmu_load_be32(bytes_+0x4124),native_aperture().active(),refused,
   uint32(cpu_->get_register(powerpc_registers::GPR(5)).i),
   uint32(cpu_->get_register(powerpc_registers::GPR(7)).i),
   ns_test_data_mmu_load_be32(fixture_.low_ram+0x00200ff0u),
   ns_test_data_mmu_load_be32(Mac2HostAddr(0x10012ff0u)),
   ns_test_data_mmu_load_be32(fixture_.low_ram+0x4120u),
   ns_test_data_mmu_load_be32(Mac2HostAddr(0x10004120u)),
   (unsigned long long)code_before_,(unsigned long long)code_hash(),warm_entry_);fclose(file);
 }
 ~NsNativeGuardOpcodeFixture(){
  if(!back_)return;
  using namespace newsheep::core99;
  record(false);
  ns_native_guard_opcode_fixture=NULL;
  native_engine_ownership().begin_teardown();
  if(!native_aperture().reset())abort();
  durable_.reset(); // CPU stopped and callbacks detached before worker/Store close.
  munmap(back_,kCompatibilitySize);
  s_opcode_test_v0227_instruction_mmu_scope=instruction_lease_;
  s_opcode_test_v0227_data_mmu_scope=data_lease_;
 }
};
// Pre-abort observation only. No authority or behavior replacement; an ordinary
// boot has no fixture owner and performs no file or register access here.
extern "C" void ns_test_native_guard_refused() {
 if(ns_native_guard_opcode_fixture)ns_native_guard_opcode_fixture->record(true);
}
#endif
