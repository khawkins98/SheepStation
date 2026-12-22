/* Synthetic CPU/chip, real canonical facade and OS page protection. No ROM or
 * emulator boot: these controls prove route/lifecycle, not native integration. */
#include "core99_native_aperture.h"
#include "core99_native_route.hpp"
#include "guest_data_mmu_live.hpp"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "paged_mmu_live.h"
#include "mmio_bus.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>
#include <signal.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <time.h>
using namespace newsheep::core99;
using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;
static unsigned checks;
#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);abort();}++checks;}while(0)
static GuestDataMmuCpuSnapshot cpu;
static bool cpu_available=true;
static unsigned captures, change_scope_at, replace_owner_at;
static NativeDevice device;
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out){
 if(!cpu_available)return false;
 ++captures;
 if(captures==change_scope_at)++cpu.scope_serial;
 if(captures==replace_owner_at){CHECK(native_aperture().disable());CHECK(native_aperture().enable(device));}
 *out=cpu;return true;
}
} } }
alignas(8) static uint8_t ram[0x100000],rom[0x4000];
struct Chip { uint8_t data[0x10000]; unsigned reads,writes,queries; bool deny,fail,mutate,try_disable; } chip;
static bool supports(void*,uint32_t off,unsigned n,bool){++chip.queries;return !chip.deny && off>=0x4000 && off+n<=0x8000;}
static bool read_chip(void*,uint32_t off,unsigned n,uint64_t *out){
 ++chip.reads;uint64_t v=0;for(unsigned i=0;i<n;++i)v=(v<<8)|chip.data[off+i];*out=v;
 if(chip.mutate)++cpu.scope_serial;
 if(chip.try_disable)CHECK(!native_aperture().disable());
 return !chip.fail;
}
static bool write_chip(void*,uint32_t off,unsigned n,uint64_t v){
 ++chip.writes;for(unsigned i=0;i<n;++i)chip.data[off+n-1-i]=v>>(i*8);
 return !chip.fail;
}
static void msr(uint32_t v){cpu.state.msr=v;pml_live_notify_msr(v);}
static void arch(){pml_live_reset();cpu=GuestDataMmuCpuSnapshot();cpu.owner_cookie=0x1234;cpu.scope_serial=1;cpu_available=true;captures=change_scope_at=replace_owner_at=0;msr(0);}
static void be32(uint32_t a,uint32_t v){for(unsigned i=0;i<4;++i)ram[a+i]=v>>(24-i*8);}
static uint32_t pte(uint32_t ea,uint32_t pa,uint32_t pp=2){
 const uint32_t vsid=0x123,page=(ea>>12)&0xffff;
 const uint32_t group=0x10000|(((vsid^page)&0x3ff)<<6);
 be32(group,0x80000000|(vsid<<7)|(page>>10));be32(group+4,(pa&~0xfffu)|0x28|pp);
 return group+4;
}
static void paged(uint32_t privilege=0){arch();msr(0x10|privilege);cpu.state.sdr1=0x10000;pml_live_notify_sdr1(0x10000);cpu.state.sr[15]=0x123;pml_live_notify_sr(15,0x123);}
static void bat(uint32_t u,uint32_t l){cpu.state.bat[8]=u;cpu.state.bat[9]=l;pml_live_notify_bat(536,u);pml_live_notify_bat(537,l);}
static DataAccessRequest req(uint32_t ea,unsigned width=1,bool wr=false,uint64_t value=0){DataAccessRequest r;r.kind=wr?AccessKind::DataWrite:AccessKind::DataRead;r.source=GuestAddress::claim_effective(ea,wr?AccessIntent::DataWrite:AccessIntent::DataRead);r.width=width;r.byte_order=GuestByteOrder::BigEndian;r.store_value=value;r.fault_pc=0x123000;return r;}
static DataTransactionResult run(uint32_t ea,unsigned width=1,bool wr=false,uint64_t value=0){return execute_native_live(req(ea,width,wr,value));}
static void completed(const DataTransactionResult &r,uint32_t pa){CHECK(r.status==DataTransactionStatus::Completed);CHECK(r.witness.authenticated());CHECK(r.candidate.common.resolved_pa==pa);}
static uint64_t expected(uint32_t off,unsigned n){uint64_t v=0;for(unsigned i=0;i<n;++i)v=(v<<8)|chip.data[off+i];return v;}
static bool traps(uint8_t *p,bool write){pid_t child=fork();CHECK(child>=0);if(!child){struct rlimit lim={0,0};setrlimit(RLIMIT_CORE,&lim);signal(SIGSEGV,SIG_DFL);signal(SIGBUS,SIG_DFL);if(write)*static_cast<volatile uint8_t*>(p)=0x7d;else{volatile uint8_t v=*p;(void)v;}_exit(0);}int status=0;CHECK(waitpid(child,&status,0)==child);return WIFSIGNALED(status)&&(WTERMSIG(status)==SIGSEGV||WTERMSIG(status)==SIGBUS);}
static unsigned pic_reads,pic_writes;
static uint64_t pic_read(void*,uint32_t,unsigned){++pic_reads;return 0x91;}
static void pic_write(void*,uint32_t,unsigned,uint64_t){++pic_writes;}
static unsigned barriers;
static bool barrier(){++barriers;return true;}
static NativeGuard guard(uint32_t ea,unsigned n=1,bool write=false){return classify_native_live(ea,n,write,cpu.pc,cpu.state.msr);}
static void guard_controls(){
 const unsigned effects=chip.reads+chip.writes;
 arch();CHECK(guard(0x200)==NativeGuard::LegacyExcluded);
 CHECK(guard(kNativeBankBase)==NativeGuard::CanonicalRequired);
 CHECK(guard(kNativeBankBase-32,64)==NativeGuard::CanonicalRequired);
 CHECK(guard(0xfffffff0,32)==NativeGuard::Refused);
 CHECK(guard(0,0)==NativeGuard::Refused);
 CHECK(guard(0,1025)==NativeGuard::Refused);
 CHECK(classify_native_live(0x200,1,false,cpu.pc+4,cpu.state.msr)==NativeGuard::Refused);
 CHECK(classify_native_live(0x200,1,false,cpu.pc,cpu.state.msr^0x10)==NativeGuard::Refused);
 cpu_available=false;CHECK(guard(0x200)==NativeGuard::Refused);cpu_available=true;
 captures=0;change_scope_at=2;CHECK(guard(0x200)==NativeGuard::Refused);
 arch();msr(0x10);bat(0x10000002,0xff000002);
 CHECK(guard(0x10004000,4,true)==NativeGuard::CanonicalRequired);
 bat(0x10000002,0x00000002);CHECK(guard(0x10004000,4,true)==NativeGuard::CanonicalRequired);
 bat(0x10000002,0x00000003);CHECK(guard(0x10004000,4,true)==NativeGuard::CanonicalRequired);
 // Changing PTE backing alone does not advance the PML memo generation.
 paged();const uint32_t ea=0xf1004000;const uint32_t word=pte(ea,0x30000);
 const uint64_t gen=pml_live_get_mutation_generation();
 CHECK(guard(ea,4)==NativeGuard::LegacyExcluded);
 be32(word,kNativeBankBase|2);CHECK(pml_live_get_mutation_generation()==gen);
 CHECK(guard(ea,4)==NativeGuard::CanonicalRequired);
 be32(word,0x30000|2);CHECK(guard(ea,4)==NativeGuard::LegacyExcluded);
 pte(kNativeBankBase,0x30000);CHECK(guard(kNativeBankBase)==NativeGuard::CanonicalRequired);
 // Secondary PTE, with the primary group genuinely empty.
 memset(ram+0x10000,0,0x10000);
 const uint32_t page=(ea>>12)&0xffff,hash=(0x123^page)&0x7ffff;
 const uint32_t secondary=0x10000|(((~hash)&0x3ff)<<6);
 be32(secondary,0x80000000|(0x123<<7)|0x40|(page>>10));be32(secondary+4,kNativeBankBase|2);
 CHECK(guard(ea,8)==NativeGuard::CanonicalRequired);
 memset(ram+0x10000,0,0x10000);CHECK(guard(ea)==NativeGuard::CanonicalRequired);
 CHECK(chip.reads+chip.writes==effects); // Classification has no device effects.
 // Bounded software costs, not product performance. All calls consume the
 // real production guard and current synthetic CPU/HTAB; no competing model.
 const unsigned iterations=20000;volatile unsigned sink=0;
 for(unsigned arm=0;arm<4;++arm){
  arch();uint32_t address=0x200;
  if(arm==0){CHECK(native_aperture().disable());}
  if(arm==2){msr(0x10);bat(0x00000002,0x00000002);address=0x4000;}
  if(arm==3){paged();address=ea;pte(ea,0x30000);}
  timespec begin,end;captures=0;clock_gettime(CLOCK_MONOTONIC,&begin);
  for(unsigned i=0;i<iterations;++i)sink+=unsigned(guard(address));
  clock_gettime(CLOCK_MONOTONIC,&end);
  const double ns=(end.tv_sec-begin.tv_sec)*1e9+end.tv_nsec-begin.tv_nsec;
  printf("core99-guard-cost arm=%s iterations=%u ns_per_call=%.2f snapshots_per_call=%.2f synthetic_only=1\n",
   arm==0?"inactive":arm==1?"DR0":arm==2?"BAT":"PTE",iterations,ns/iterations,double(captures)/iterations);
  if(arm==0)CHECK(native_aperture().enable(device));
 }
 CHECK(sink==0);
 // Actual canonical BAT-RAM transaction component (no DSI preflight or JIT
 // dispatch): quantify the added path without calling it product performance.
 arch();msr(0x10);bat(0x10000002,0x00000002);captures=0;
 timespec begin,end;unsigned failures=0;clock_gettime(CLOCK_MONOTONIC,&begin);
 for(unsigned i=0;i<iterations;++i){
  const auto r=run(0x10004000,4);
  if(r.status!=DataTransactionStatus::Completed || !r.witness.authenticated())++failures;
  sink+=unsigned(r.load_value);
 }
 clock_gettime(CLOCK_MONOTONIC,&end);
 const double ns=(end.tv_sec-begin.tv_sec)*1e9+end.tv_nsec-begin.tv_nsec;
 printf("core99-transaction-cost arm=nonidentity-BAT-RAM iterations=%u ns_per_call=%.2f snapshots_per_call=%.2f excludes_DSI_preflight_and_JIT=1 synthetic_only=1\n",iterations,ns/iterations,double(captures)/iterations);
 CHECK(failures==0);arch();
}
int main(){
 NativeEngineOwnership ownership;
 CHECK(ownership.transition_allowed(false));CHECK(!ownership.transition_allowed(true));
 ownership.note_coarse_alias_attempt();CHECK(!ownership.transition_allowed(false));
 ownership.begin_teardown();CHECK(ownership.transition_allowed(true));CHECK(!ownership.transition_allowed(false));
 auto &a=native_aperture();CHECK(!a.active());CHECK(!a.configured());CHECK(run(kNativeBankBase).status==DataTransactionStatus::Rejected);
 const uint32_t page=getpagesize();
 uint8_t *back=static_cast<uint8_t*>(mmap(0,kCompatibilitySize,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0));CHECK(back!=MAP_FAILED);
 for(unsigned i=0;i<kCompatibilitySize;++i)back[i]=static_cast<uint8_t>((i*31u)^(i>>12));
 uint8_t *saved=static_cast<uint8_t*>(malloc(kCompatibilitySize));CHECK(saved);memcpy(saved,back,kCompatibilitySize);
 CHECK(!a.configure_backing(reinterpret_cast<uintptr_t>(back),0xffc00000,kCompatibilitySize,page));
 CHECK(!a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,0x8000));
 CHECK(!a.configure_backing(reinterpret_cast<uintptr_t>(back)+1,kCompatibilityBase,kCompatibilitySize,page));
 CHECK(!a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize-1,page));
 CHECK(a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,page));
 CHECK(!a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,page));
 CHECK(!a.enable(device));
 device.opaque=&chip;device.supports=supports;device.read=read_chip;device.write=write_chip;
 for(unsigned i=0;i<sizeof(chip.data);++i)chip.data[i]=static_cast<uint8_t>((i*17u)^(i>>8)^0xa3);
 CHECK(!a.enable(device)); // Global aperture refuses a missing engine barrier.
 CHECK(a.set_execution_barrier(barrier));
 CHECK(a.enable(device));CHECK(!a.enable(device));CHECK(traps(back+0x4000,false));CHECK(traps(back+0x7fff,true));
 CHECK(back[0x3fff]==saved[0x3fff]);CHECK(back[0x8000]==saved[0x8000]);CHECK(back[0xc10000]==saved[0xc10000]);
 const uintptr_t base=reinterpret_cast<uintptr_t>(back)-kCompatibilityBase;
 CHECK(a.fault_disposition(reinterpret_cast<uintptr_t>(back+0x4000),base)==FaultDisposition::RequiresCpuThreadRoute);
 CHECK(a.fault_disposition(reinterpret_cast<uintptr_t>(back+0x4000),base+0x40000000000ull)==FaultDisposition::RefusedRealm);
 CHECK(a.fault_disposition(reinterpret_cast<uintptr_t>(back+0x4000),0)==FaultDisposition::RefusedRealm);
 CHECK(a.fault_disposition(reinterpret_cast<uintptr_t>(back+0x8000),base)==FaultDisposition::Outside);
 GuestDataMmuPhysicalGeometry g;g.ram_count=1;g.ram[0]=GuestDataMmuPhysicalExtent(0,sizeof(ram),reinterpret_cast<uintptr_t>(ram));g.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof(rom),reinterpret_cast<uintptr_t>(rom));CHECK(guest_data_mmu_live_register_geometry(g));
 MMIODevice pic={"pic-control",0,pic_read,pic_write,0};CHECK(MMIOBusRegister(0xf3040000,0x40000,MMIO_TRAPPED,&pic));
 MMIODevice extra={"registry-generation-control",0,pic_read,pic_write,0};
 const int reserved_extra=MMIOBusReserveSparse(0xf4000000,0x1000,&extra);CHECK(reserved_extra>=0);
 MMIOBusActivate();
 CHECK(!MMIOBusInRange(kNativeBankBase));CHECK(MMIOBusLookup(kNativeBankBase)<0);CHECK(!MMIOBusSpanIntersects(kNativeBankBase,0x4000));
 guard_controls();
 arch();
 // Both ends of all four pages, all admitted scalar widths, in real identity.
 for(uint32_t p=0;p<4;++p)for(unsigned width:{1u,2u,4u,8u})for(uint32_t off:{0u,0x1000u-width}){
  uint32_t ea=kNativeBankBase+p*0x1000+off;auto r=run(ea,width);completed(r,ea);CHECK(r.load_value==expected(ea-kCompatibilityBase,width));
 }
 completed(run(kNativeBankBase,1,true,0x6b),kNativeBankBase);CHECK(chip.data[0x4000]==0x6b);
 auto le=req(kNativeBankBase,4);le.byte_order=GuestByteOrder::LittleEndian;auto lr=execute_native_live(le);completed(lr,kNativeBankBase);CHECK(lr.load_value==__builtin_bswap32(expected(0x4000,4)));
 unsigned effects=chip.reads+chip.writes;
 for(auto r:{req(kNativeBankBase+1,2),req(kNativeBankBase,3),req(kNativeBankBase+0x3fff,2),req(0xffffffff,8)})CHECK(execute_native_live(r).status==DataTransactionStatus::Rejected);
 CHECK(run(kNativeBankBase-1).status!=DataTransactionStatus::Completed);CHECK(run(kNativeBankBase+kNativeBankSize).status!=DataTransactionStatus::Completed);CHECK(chip.reads+chip.writes==effects);
 auto bad=req(kNativeBankBase);bad.kind=AccessKind::Unknown;CHECK(execute_native_live(bad).status==DataTransactionStatus::Rejected);
 bad=req(kNativeBankBase);bad.byte_order=GuestByteOrder::Unknown;CHECK(execute_native_live(bad).status==DataTransactionStatus::Rejected);
 DataCompositeAccessRequest composite;composite.source=GuestAddress::claim_effective(kNativeBankBase,AccessIntent::DataRead);composite.kind=AccessKind::DataRead;composite.width=16;composite.fault_pc=0x123000;
 CHECK(guest_data_mmu_execute_composite_live(composite).status==DataTransactionStatus::Rejected);
 CHECK(chip.reads+chip.writes==effects);
 chip.deny=true;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Rejected);chip.deny=false;CHECK(chip.reads+chip.writes==effects);
 // Native EAs may map to RAM, or another EA may map to the chip. Never pick
 // the endpoint by numerical EA before the authentic canonical walk.
 paged();
 for(unsigned p=0;p<4;++p)pte(kNativeBankBase+p*0x1000,kNativeBankBase+p*0x1000);
 for(unsigned p=0;p<4;++p)completed(run(kNativeBankBase+p*0x1000+0xfff),kNativeBankBase+p*0x1000+0xfff);
 pte(kNativeBankBase,0x30000);ram[0x30000]=0x39;auto rr=run(kNativeBankBase);completed(rr,0x30000);CHECK(rr.load_value==0x39);effects=chip.reads+chip.writes;
 completed(run(kNativeBankBase,1,true,0x4e),0x30000);CHECK(ram[0x30000]==0x4e);CHECK(chip.reads+chip.writes==effects);
 pte(0xf1004000,kNativeBankBase);completed(run(0xf1004000),kNativeBankBase);
 pte(kNativeBankBase,kNativeBankBase,3);effects=chip.reads+chip.writes;auto denied=run(kNativeBankBase,1,true,0x7a);CHECK(denied.status==DataTransactionStatus::ArchitecturalFault);CHECK(denied.fault==DataFaultCause::Protection);CHECK(chip.reads+chip.writes==effects);
 memset(ram+0x10000,0,0x10000);auto miss=run(kNativeBankBase);CHECK(miss.status==DataTransactionStatus::ArchitecturalFault);CHECK(miss.fault==DataFaultCause::TranslationMiss);CHECK(chip.reads+chip.writes==effects);
 // BAT privilege and denial must precede any callback; a denied BAT must not
 // fall through to an otherwise writable PTE for that same address.
 paged();bat(0xff000002,0xff00002b);pte(kNativeBankBase,kNativeBankBase);denied=run(kNativeBankBase,1,true);CHECK(denied.status==DataTransactionStatus::ArchitecturalFault);CHECK(chip.reads+chip.writes==effects);
 msr(0x4010);completed(run(kNativeBankBase,1,true,0x89),kNativeBankBase); // Vp invalid, writable PTE
 cpu.state.sr[15]=0x20000123;pml_live_notify_sr(15,0x20000123);pte(kNativeBankBase,kNativeBankBase,0);effects=chip.reads+chip.writes;CHECK(run(kNativeBankBase).status==DataTransactionStatus::ArchitecturalFault);CHECK(chip.reads+chip.writes==effects);
 // Endpoint and CPU-scope generations invalidate pending transactions before I/O.
 arch();captures=0;change_scope_at=2;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Rejected);CHECK(chip.reads+chip.writes==effects);
 arch();captures=0;replace_owner_at=2;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Rejected);CHECK(chip.reads+chip.writes==effects);
 arch();cpu_available=false;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Rejected);CHECK(chip.reads+chip.writes==effects);cpu_available=true;
 arch();chip.mutate=true;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Fatal);chip.mutate=false;
 arch();chip.fail=true;CHECK(run(kNativeBankBase).status==DataTransactionStatus::Fatal);chip.fail=false;
 arch();chip.try_disable=true;completed(run(kNativeBankBase),kNativeBankBase);chip.try_disable=false;
 // Existing physical RAM, ROM, PIC and fff-address lack of ownership survive.
 effects=chip.reads+chip.writes;ram[0x222]=0x72;rom[0x123]=0xa8;completed(run(0x222),0x222);CHECK(run(0x50000123).load_value==0xa8);completed(run(0xf3060000),0xf3060000);CHECK(pic_reads==1&&pic_writes==0);CHECK(run(0xfff04000).status==DataTransactionStatus::Rejected);CHECK(chip.reads+chip.writes==effects);
 NativeSpan registry_token;CHECK(a.capture(kNativeBankBase,1,false,&registry_token));
 CHECK(MMIOBusSetReservedActive(reserved_extra,true,nullptr));CHECK(!a.current(registry_token));
 NativeSpan token;CHECK(a.capture(kNativeBankBase,1,false,&token));NativeAperture other;CHECK(!other.current(token));CHECK(a.disable());CHECK(!a.current(token));uint64_t v=0;CHECK(!a.read(token,&v));CHECK(!memcmp(back,saved,kCompatibilitySize));CHECK(a.fault_disposition(reinterpret_cast<uintptr_t>(back+0x4000),base)==FaultDisposition::Outside);
 CHECK(a.enable(device));CHECK(!a.current(token));CHECK(a.reset());CHECK(!a.configured());CHECK(!a.active());CHECK(!memcmp(back,saved,kCompatibilitySize));
 CHECK(a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,page));CHECK(a.enable(device));CHECK(!a.current(token));
 // Direct-aperture registration leaves the trapped-MMIO epoch unchanged.
 // A pending physical receipt must still refuse before a chip callback.
 NativeSpan overlap_token;CHECK(a.capture(kNativeBankBase,1,false,&overlap_token));
 MMIOBusReset();
 const uint64_t trapped_epoch=MMIOBusRegistryGeneration();
 MMIODevice overlap={"direct-aperture-epoch-control",0,0,0,0};CHECK(MMIOBusRegister(kNativeBankBase,kNativeBankSize,MMIO_APERTURE,&overlap));CHECK(MMIOBusRegistryGeneration()==trapped_epoch);
 effects=chip.reads+chip.writes;CHECK(!a.read(overlap_token,&v));CHECK(!a.current(overlap_token));CHECK(chip.reads+chip.writes==effects);CHECK(a.reset());
 // A missing platform reservation must fail protection acquisition, not
 // publish a device against a guessed/replaced host map.
 uint8_t *gone=static_cast<uint8_t*>(mmap(0,kCompatibilitySize,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0));CHECK(gone!=MAP_FAILED);
 NativeAperture missing;CHECK(missing.configure_backing(reinterpret_cast<uintptr_t>(gone),kCompatibilityBase,kCompatibilitySize,page));CHECK(munmap(gone,kCompatibilitySize)==0);CHECK(!missing.enable(device));CHECK(!missing.active());CHECK(missing.reset());
 // A later conflicting legacy registration is an ownership refusal; the
 // borrowed high compatibility bytes remain readable and unchanged.
 CHECK(a.configure_backing(reinterpret_cast<uintptr_t>(back),kCompatibilityBase,kCompatibilitySize,page));
 CHECK(MMIOBusRegister(kNativeBankBase,kNativeBankSize,MMIO_TRAPPED_SPARSE,&extra));CHECK(!a.enable(device));CHECK(!a.active());CHECK(!memcmp(back,saved,kCompatibilitySize));CHECK(a.reset());
 guest_data_mmu_live_reset_geometry();CHECK(munmap(back,kCompatibilitySize)==0);free(saved);
 printf("core99-native-route: ALL PASS (%u checks), synthetic CPU/device; no engine enablement\n",checks);
}
