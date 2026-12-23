#ifndef NEWSHEEP_NATIVE_DURABLE_OPCODE_FIXTURE_H
#define NEWSHEEP_NATIVE_DURABLE_OPCODE_FIXTURE_H
#include "nvram_native_bridge.h"
#include "nvram_ofci_bridge.h"
#include "ofci_guest_memory_live.hpp"
#include "core99_native_execution_live.hpp"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
/* Synthetic process-isolated CPU fixture only. The Store, single worker, byte
 * device, seal and dispatcher pump are production implementations. No ROM map,
 * factory provenance or product launcher admission is asserted by this seed. */
class NsNativeDurableOpcodeOwner {
 std::string directory_;
 ns_nvram::DurableFlash flash_;
 newsheep::nkdr::OfciGuestMemoryLive memory_;
 ns_nvram::OfNvramBridge of_bridge_;
 of_ci_context *ctx_;
 std::unique_ptr<ns_nvram::NativeFlashBridge> native_;
 unsigned seals_,pumps_;
 bool program_;
 static ns_nvram::Bytes seed() {
  ns_nvram::Bytes b(ns_nvram::parameter_bytes,0xff);std::fill(b.begin(),b.begin()+8192,0);
  b[0]=0x5a;b[3]=2;b[23]=1;
  unsigned sum=0;for(unsigned i=0;i<16;++i)if(i!=1){sum+=b[i];sum=(sum&255)+(sum>>8);}b[1]=uint8_t(sum);
  uint32_t lo=1,hi=0;for(unsigned i=20;i<8192;++i){lo=(lo+b[i])%65521;hi=(hi+lo)%65521;}
  uint32_t adler=hi<<16|lo;for(unsigned i=0;i<4;++i)b[16+i]=uint8_t(adler>>(24-8*i));return b;
 }
 static void firmware_executor(void*,void(*)(void*),void*) {abort();} // no firmware write in this test
 static bool can(void *p) {
  auto &s=*static_cast<NsNativeDurableOpcodeOwner*>(p);
  return s.memory_.can_seal() && of_ci_nvram_can_seal(s.ctx_);
 }
 static bool seal(void *p) {
  auto &s=*static_cast<NsNativeDurableOpcodeOwner*>(p);
  if(s.flash_.seal_firmware()!=ns_nvram::Error::ok || !s.memory_.retire_firmware())return false;
  ++s.seals_;return true;
 }
 static bool pump(void *p) {
  auto &s=*static_cast<NsNativeDurableOpcodeOwner*>(p);++s.pumps_;
  return s.native_->pump()!=ns_nvram::NativeFlashBridge::Pump::fatal;
 }
public:
 NsNativeDurableOpcodeOwner():directory_(std::string(getenv("NS_TEST_DATA_MMU_OUT"))+".store"),
  of_bridge_(flash_),ctx_(NULL),seals_(0),pumps_(0),program_(strcmp(getenv("NS_TEST_NATIVE_OWNER"),"probe")!=0) {
  if(mkdir(directory_.c_str(),0700))abort();
  ns_nvram::Bytes context(ns_nvram::MicronFlash::capacity,0xff);
  if(flash_.open_firmware_owned(directory_,"synthetic-cpu",context)!=ns_nvram::Error::missing ||
     flash_.initialize(seed())!=ns_nvram::Error::ok)abort();
  auto backend=of_bridge_.callbacks(this,firmware_executor);
  ctx_=of_ci_create_core99_nvram(&backend);if(!ctx_)abort();
  native_.reset(new ns_nvram::NativeFlashBridge(flash_));
  newsheep::core99::internal::NativeExecutionBinding b={this,can,seal,pump,nullptr};
  if(!newsheep::core99::internal::bind_native_execution_owner(b))abort();
 }
 newsheep::core99::NativeDevice device(){return native_->device();}
 bool program()const{return program_;}
 ~NsNativeDurableOpcodeOwner() {
  if(!newsheep::core99::internal::unbind_native_execution_owner())abort();
  auto before=native_->counts();const bool firmware=flash_.phase()==ns_nvram::DurableFlash::Phase::firmware;
  if(!native_->shutdown())abort();auto counts=native_->counts();native_.reset();of_ci_destroy(ctx_);flash_.close();
  std::ifstream file(directory_+"/state.v1",std::ios::binary);
  ns_nvram::Bytes bytes(std::istreambuf_iterator<char>(file),{});ns_nvram::Snapshot disk;
  if(ns_nvram::decode_for_layout(bytes,"synthetic-cpu",ns_nvram::Layout::core99_parameter_banks,disk)!=ns_nvram::Error::ok)abort();
  ns_nvram::Bytes context(ns_nvram::MicronFlash::capacity,0xff);
  if(flash_.open_owned(directory_,"synthetic-cpu",context)!=ns_nvram::Error::ok)abort();
  uint8_t value=0;if(flash_.read(0x6120,value)!=ns_nvram::MicronFlash::Result::ok)abort();
  const bool ok=program_?(seals_==1 && before.submitted==1 && pumps_>=4 && counts.submitted==1 && counts.durable==1 &&
   counts.failed==0 && disk.generation==2 && value==0x44):
   (firmware && !seals_ && !counts.reads && !counts.writes && !counts.submitted && !counts.durable && !counts.failed && disk.generation==1 && value==0xff);
  FILE *out=fopen((std::string(getenv("NS_TEST_DATA_MMU_OUT"))+".durable").c_str(),"w");if(!out)abort();
  fprintf(out,"ok=%u seals=%u pumps=%u submitted=%llu durable=%llu failed=%llu generation=%llu reopened=%02x queued_before_stop=%llu firmware=%u reads=%llu writes=%llu\n",
   ok,seals_,pumps_,(unsigned long long)counts.submitted,(unsigned long long)counts.durable,
   (unsigned long long)counts.failed,(unsigned long long)disk.generation,value,(unsigned long long)before.submitted,firmware,(unsigned long long)counts.reads,(unsigned long long)counts.writes);fclose(out);
  flash_.close();if(!ok)abort();
 }
};
#endif
