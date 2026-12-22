// Actual Store/device/MMIO and scalar vm.hpp adapters, synthetic owned RAM/CPU
// state. No guest, ROM execution, shipping context or native-call lifetime claim.
#include "nvram_bank_checkpoint.h"
#include "nvram_firmware_format.h"
#include "nvram_firmware_transaction.h"
#include "core99_rom_client_test.h"
#include <atomic>
#include <thread>
#include <chrono>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include <mach/mach.h>
#include <mach/thread_status.h>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uint64=uint64_t;using uintptr=uintptr_t;
#define DIRECT_ADDRESSING 1
#define REAL_ADDRESSING 0
#define NATMEM_OFFSET 0ULL
#include "cpu/vm.hpp"
using namespace ns_nvram;
namespace ct=ns_core99_rom_test;
static std::atomic<unsigned> checks{0};
#define CHECK(x) do{++checks;if(!(x)){fprintf(stderr,"checkpoint line %d: %s\n",__LINE__,#x);abort();}}while(0)
struct FaultState {const char *stage="";bool crash=false;unsigned skip=0,hits=0;std::atomic<bool> armed{false};std::thread::id caller;};
static int fault(const char *stage,void *arg){auto&s=*static_cast<FaultState*>(arg);if(!s.armed || strcmp(stage,s.stage))return 0;CHECK(std::this_thread::get_id()!=s.caller);if(s.skip){--s.skip;return 0;}++s.hits;if(s.crash)_exit(77);s.armed=false;return EIO;}
static Bytes context(MicronFlash::capacity,0xff);
static Bytes initial(){Bytes b;CHECK(ns_nvram_firmware::format_new_device(ns_nvram_firmware::CreationContext::new_device,1,Bytes(16384,0xff),b)==ns_nvram_firmware::FormatResult::ok);return b;}
static std::string directory(){char p[]="/tmp/ns-checkpoint-XXXXXX";CHECK(mkdtemp(p));return p;}
static void cleanup(const std::string&p){DIR*d=opendir(p.c_str());CHECK(d);while(auto e=readdir(d))if(e->d_name[0]!='.')unlink((p+"/"+e->d_name).c_str());closedir(d);rmdir(p.c_str());}
static void seed(const std::string&p){DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::missing);CHECK(d.initialize(initial())==Error::ok);}
static Bytes reopen(const std::string&p){DurableFlash d;CHECK(d.open_firmware_owned(p,"vm",context)==Error::ok);Bytes logical;CHECK(d.firmware_snapshot(logical)==Error::ok);d.close();Store s;CHECK(s.open_owned_layout(p,"vm",Layout::core99_parameter_banks)==Error::ok);auto b=s.snapshot()->payload;return Bytes(b.begin()+64,b.end());}
static void command(BankCheckpoint&c,uint32_t a,uint8_t v){CHECK(c.write(a,1,v));}
static uint64_t read(BankCheckpoint&c,uint32_t a,unsigned n=1){uint64_t v=0;CHECK(c.read(a,n,v));return v;}
static void erase(BankCheckpoint&c){command(c,0x6000,0x20);command(c,0x6000,0xd0);CHECK(read(c,0x4000)&0x80);command(c,0x4000,0xff);}
static void program(BankCheckpoint&c,uint32_t a,uint8_t v){command(c,a,0x40);command(c,a,v);CHECK(read(c,0x4000)&0x80);}
static void full_bank(BankCheckpoint&c){auto b=initial();ct::Bank bank;std::copy(b.begin(),b.begin()+8192,bank.begin());bank[0x180]=0x42;ct::put32(bank,0x14,2);ct::put32(bank,0x10,ct::adler(bank));erase(c);for(unsigned i=0;i<8192;++i)program(c,0x6000+i,bank[i]);command(c,0x4000,0xff);}
static void component(){auto p=directory();seed(p);DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::ok);BankCheckpoint c(d);CHECK(c.start());uint64_t sentinel=123;
    CHECK(!c.write(0x6000,4,0));CHECK(read(c,0x6000)==0xff);CHECK(read(c,0x7fff)==0xff);CHECK(read(c,0x7ff8,8)==UINT64_MAX);CHECK(!c.read(0x7fff,2,sentinel)&&sentinel==123);CHECK(!c.read(0x8000,1,sentinel));auto orig=initial();uint32_t word=uint32_t(orig[0])<<24|uint32_t(orig[1])<<16|uint32_t(orig[2])<<8|orig[3];CHECK(read(c,0x4000,4)==word);
    full_bank(c);CHECK(c.flush());CHECK(!c.write(0x6000,1,0));CHECK(c.close());d.close();auto b=reopen(p);CHECK(b[0x2180]==0x42);ns_nvram_firmware_txn::Selection selected;CHECK(ns_nvram_firmware_txn::select(b,selected)==ns_nvram_firmware_txn::Result::ok&&selected.bank==1&&selected.generation==2);CHECK(std::equal(b.begin(),b.begin()+8192,initial().begin()));cleanup(p);
}
static void fail_closed_bind(){MMIOBusReset();auto p=directory();seed(p);DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::ok);
    static const MMIODevice active_other={"active-other",nullptr,[](void*,uint32_t,unsigned)->uint64_t{return 0;},[](void*,uint32_t,unsigned,uint64_t){},nullptr};
    CHECK(MMIOBusRegister(0xf3000000,0x1000,MMIO_TRAPPED,&active_other));
    MMIOBusActivate();
    auto mem=static_cast<uint8_t*>(mmap(nullptr,0x1000000,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0));CHECK(mem!=MAP_FAILED);
    BankCheckpoint c(d);CHECK(c.start());
    CHECK(!c.bind_wave1(mem,0x1000000,getpagesize()));
    CHECK(!bank_checkpoint_bound()&&!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));
    CHECK(c.close());
    CHECK(!munmap(mem,0x1000000));d.close();cleanup(p);
}
static void mapped(){MMIOBusReset();auto p=directory();seed(p);DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::ok);BankCheckpoint c(d);CHECK(c.start());
    auto mem=static_cast<uint8_t*>(mmap(nullptr,0x1000000,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0));CHECK(mem!=MAP_FAILED);
    CHECK(!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));
    CHECK(c.bind_wave1(mem,0x1000000,getpagesize()));
    CHECK(MMIOBusInRange(0xff004000)&&MMIOBusInRange(0xff007fff)&&MMIOBusSpanIntersects(0xff004000,0x4000));
    CHECK(!MMIOBusInRange(0xff003fff)&&!MMIOBusInRange(0xff008000));
    CHECK(!MMIOBusInRange(0xf3060000)&&!MMIOBusInRange(0x50000000)&&!MMIOBusInRange(0x1000));
    CHECK(mem[0x3fff]==0&&mem[0x8000]==0&&mem[0xffffff]==0);mem[0x3fff]=0x12;mem[0x8000]=0x34;
    CHECK(vm_read_memory_1(0xff004000)==0x5a);CHECK(vm_read_memory_4(0xff004000)==read(c,0x4000,4));
    vm_write_memory_1(0xff006100,0x40);vm_write_memory_1(0xff006100,0x21);vm_write_memory_1(0xff004000,0xff);CHECK(vm_read_memory_1(0xff006100)==0x21);
    static uint32_t insn=0xB8604800u|(19u<<5)|(1u);arm_thread_state64_t ts={};arm_thread_state64_set_pc_fptr(ts,&insn);CHECK(MMIOMachFaultDispatch(0xff004000,&ts));CHECK(ts.__x[1]==__builtin_bswap32(uint32_t(read(c,0x4000,4))));
    static uint32_t byte=0x38604800u|(19u<<5)|1u;memset(&ts,0,sizeof ts);arm_thread_state64_set_pc_fptr(ts,&byte);CHECK(MMIOMachFaultDispatch(0xff006100,&ts));CHECK(ts.__x[1]==0x21);
    static uint32_t store=0x38204800u|(19u<<5)|1u;memset(&ts,0,sizeof ts);arm_thread_state64_set_pc_fptr(ts,&store);ts.__x[1]=0xff;CHECK(MMIOMachFaultDispatch(0xff004000,&ts));
    static uint32_t wordstore=0xB8204800u|(19u<<5)|1u;
    pid_t denied=fork();CHECK(denied>=0);if(!denied){arm_thread_state64_t t={};arm_thread_state64_set_pc_fptr(t,&wordstore);t.__x[1]=0;MMIOMachFaultDispatch(0xff006100,&t);_exit(0);}int denied_status;waitpid(denied,&denied_status,0);CHECK(WIFSIGNALED(denied_status)&&WTERMSIG(denied_status)==SIGABRT);CHECK(read(c,0x6100)==0x21);
    // Raw-pointer bypass must fault; it cannot read the WAVE1 zero page.
    pid_t child=fork();CHECK(child>=0);if(!child){volatile uint8_t v=mem[0x4000];(void)v;_exit(0);}int status;waitpid(child,&status,0);CHECK(WIFSIGNALED(status));
    CHECK(bank_checkpoint_drain_for_exit());CHECK(bank_checkpoint_teardown());CHECK(!bank_checkpoint_bound());CHECK(mem[0x4000]==0&&mem[0x3fff]==0x12&&mem[0x8000]==0x34);CHECK(!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));munmap(mem,0x1000000);d.close();cleanup(p);
}
static void failed(){auto p=directory();seed(p);FaultState f;f.caller=std::this_thread::get_id();f.stage="write";DurableFlash d;CHECK(d.open_owned(p,"vm",context,fault,&f)==Error::ok);BankCheckpoint c(d);CHECK(c.start());auto mem=static_cast<uint8_t*>(mmap(nullptr,0x1000000,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0));CHECK(mem!=MAP_FAILED);CHECK(c.bind_wave1(mem,0x1000000,getpagesize()));program(c,0x6100,0x22);f.armed=true;command(c,0x4000,0xff);auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(!c.failed() && std::chrono::steady_clock::now()<until)std::this_thread::yield();CHECK(c.failed());CHECK(MMIOBusRead(0xff006100,1)==0x22);program(c,0x6101,0x24);command(c,0x4000,0xff);CHECK(MMIOBusRead(0xff006101,1)==0x24);CHECK(!bank_checkpoint_drain_for_exit());CHECK(c.failed());uint64_t v=123;CHECK(!c.read(0x4000,1,v)&&v==123);CHECK(!c.close());CHECK(f.hits==1);CHECK(bank_checkpoint_teardown());munmap(mem,0x1000000);d.close();CHECK(reopen(p)==initial());cleanup(p);}
static void crashes(){for(unsigned skip:{0u,1u})for(const char *stage:{"write","file-sync","rename","directory-sync"}){auto p=directory();seed(p);pid_t child=fork();CHECK(child>=0);if(!child){FaultState f;f.caller=std::this_thread::get_id();f.stage=stage;f.skip=skip;f.crash=true;DurableFlash d;if(d.open_owned(p,"vm",context,fault,&f)!=Error::ok)_exit(80);BankCheckpoint c(d);if(!c.start())_exit(81);program(c,0x6100,0x23);f.armed=true;command(c,0x4000,0xff);c.flush();_exit(82);}int status;waitpid(child,&status,0);CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==77);auto b=reopen(p);CHECK(std::equal(b.begin(),b.begin()+8192,initial().begin()));ns_nvram_firmware_txn::Selection selected;CHECK(ns_nvram_firmware_txn::select(b,selected)==ns_nvram_firmware_txn::Result::ok);cleanup(p);}}
static void invalid_checkpoint(){auto p=directory();seed(p);DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::ok);BankCheckpoint c(d);CHECK(c.start());command(c,0x4000,0x20);command(c,0x4000,0xd0);command(c,0x4000,0xff);CHECK(!c.flush());CHECK(c.failed());CHECK(!c.close());d.close();CHECK(reopen(p)==initial());cleanup(p);}
static void erased_checkpoint() {
    for(bool later_valid:{false,true}) {
        auto p=directory();DurableFlash d;
        CHECK(d.open_firmware_owned(p,"vm",context,nullptr,nullptr,true)==Error::missing);
        CHECK(d.initialize(Bytes(parameter_bytes,0xff))==Error::ok);
        CHECK(d.seal_firmware()==Error::ok);BankCheckpoint c(d);CHECK(c.start());
        CHECK(read(c,0x4000,8)==UINT64_MAX&&read(c,0x6000,8)==UINT64_MAX);
        program(c,0x6000,0x7f);command(c,0x4000,0xff);
        // Observe the executor's public receipt before submitting a valid image.
        // This proves an invalid candidate was processed, not merely coalesced away.
        bool settled=false;
        auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!settled&&std::chrono::steady_clock::now()<until) {
            FILE*f=tmpfile();CHECK(f);c.report_reads(f);rewind(f);char text[2048]={};
            CHECK(fread(text,1,sizeof(text)-1,f)>0);fclose(f);
            settled=strstr(text,"settled=1 durable=0 volatile=1")!=nullptr;
            if(!settled)std::this_thread::yield();
        }
        CHECK(settled&&!c.failed()&&read(c,0x6000)==0x7f);
        if(later_valid) {
            auto bank=initial();
            for(unsigned i=0;i<8192;++i)if(bank[i]!=0xff)program(c,0x4000+i,bank[i]);
            command(c,0x4000,0xff);
            CHECK(c.flush()&&c.close());d.close();
            auto actual=reopen(p);CHECK(std::equal(actual.begin(),actual.begin()+8192,bank.begin()));
            CHECK(actual[8192]==0x7f);
        } else {
            CHECK(!c.flush()&&!c.failed()&&!c.close());d.close();
            // No invalid bytes were checkpointed; exact erased genesis survives.
            CHECK(d.open_firmware_owned(p,"vm",context,nullptr,nullptr,true)==Error::ok);
            Bytes logical;CHECK(d.firmware_snapshot(logical)==Error::ok&&logical==Bytes(8192,0xff));
            d.close();CHECK(d.open_firmware_owned(p,"vm",context)==Error::invalid);d.close();
        }
        cleanup(p);
    }
}
static void receipts(){auto p=directory();seed(p);DurableFlash d;CHECK(d.open_owned(p,"vm",context)==Error::ok);BankCheckpoint c(d);CHECK(c.start());
    FILE *f=tmpfile();CHECK(f);int saved=dup(2);CHECK(saved>=0&&dup2(fileno(f),2)>=0);
    const auto first=read(c,0x4000,4);CHECK(read(c,0x6000)==0xff);
    command(c,0x4000,0xff);CHECK(c.write(0x6000,1,0x1ff));
    for(unsigned i=0;i<4100;++i)CHECK(read(c,0x4000)==0x5a);
    fflush(stderr);CHECK(ftell(f)==0);CHECK(dup2(saved,2)>=0);close(saved); // Callbacks did no stdio.
    c.report_live(f,"cpu-poll");fflush(f);const auto at=ftell(f);CHECK(at>0);
    c.report_live(f,"cpu-poll");fflush(f);CHECK(ftell(f)==at); // No repeated first-access receipts.
    rewind(f);char buf[2048]={};CHECK(fread(buf,1,sizeof(buf)-1,f)>0);
    char value[48];snprintf(value,sizeof value,"value=%016llx",(unsigned long long)first);
    CHECK(strstr(buf,"FIRST bank=0 op=read offset=4000 width=4")&&strstr(buf,value));
    CHECK(strstr(buf,"FIRST bank=1 op=read offset=6000 width=1 value=00000000000000ff"));
    CHECK(strstr(buf,"FIRST bank=0 op=write")&&strstr(buf,"FIRST bank=1 op=write offset=6000 width=1 value=00000000000000ff"));
    CHECK(strstr(buf,"PROGRESS bank=0 reads=4101 writes=1 threshold=4096 when=cpu-poll"));
    fclose(f);CHECK(c.close());d.close();cleanup(p);
}
static void reopen_from_checkpoint() {
    auto p=directory();
    DurableFlash d;
    CHECK(d.open_firmware_owned(p,"vm",context)==Error::missing);
    CHECK(d.initialize(initial())==Error::ok);
    // Wrong-phase refusals before entering checkpoint mode.
    CHECK(d.reopen_firmware_from_checkpoint()==Error::conflict);
    CHECK(d.seal_firmware()==Error::ok);
    CHECK(d.reopen_firmware_from_checkpoint()==Error::conflict);
    auto mem=static_cast<uint8_t*>(mmap(nullptr,0x1000000,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0));
    CHECK(mem!=MAP_FAILED);
    MMIOBusReset();
    static const MMIODevice active_other={"active-other",nullptr,[](void*,uint32_t,unsigned)->uint64_t{return 0;},[](void*,uint32_t,unsigned,uint64_t){},nullptr};
    CHECK(MMIOBusRegister(0xf3000000,0x1000,MMIO_TRAPPED,&active_other));
    CHECK(bank_checkpoint_reserve_mmio());
    MMIOBusActivate();
    CHECK(!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));
    const int sparse_before=mmio_sparse_count;
    // Generation 0: checkpoint write -> drain/close -> unbind -> reopen firmware.
    {
        BankCheckpoint c(d);
        CHECK(c.start());
        CHECK(c.bind_wave1(mem,0x1000000,getpagesize()));
        CHECK(MMIOBusInRange(0xff004000)&&MMIOBusSpanIntersects(0xff004000,0x4000));
        CHECK(mmio_sparse_count==sparse_before);
        full_bank(c);
        CHECK(c.close());
        CHECK(c.unbind_wave1());
        CHECK(!bank_checkpoint_bound()&&!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));
        CHECK(mmio_sparse_count==sparse_before);
    }
    CHECK(d.reopen_firmware_from_checkpoint()==Error::ok);
    CHECK(d.phase()==DurableFlash::Phase::firmware);
    Bytes logical;
    CHECK(d.firmware_snapshot(logical)==Error::ok&&logical[0x180]==0x42);
    // Generation 1: re-seal -> new BankCheckpoint -> bind_wave1 -> verify byte-for-byte persistence.
    CHECK(d.seal_firmware()==Error::ok);
    {
        BankCheckpoint c2(d);
        CHECK(c2.start());
        CHECK(c2.bind_wave1(mem,0x1000000,getpagesize()));
        CHECK(MMIOBusInRange(0xff004000)&&MMIOBusSpanIntersects(0xff004000,0x4000));
        CHECK(MMIOBusRead(0xff006180,1)==0x42);
        CHECK(c2.close());
        CHECK(c2.unbind_wave1());
        CHECK(!bank_checkpoint_bound()&&!MMIOBusInRange(0xff004000)&&!MMIOBusSpanIntersects(0xff004000,0x4000));
        CHECK(mmio_sparse_count==sparse_before);
    }
    // Fail-closed on on-disk Store corruption during reopen_firmware_from_checkpoint.
    {
        FILE *corrupt=fopen((p+"/state.v1").c_str(),"wb");
        CHECK(corrupt&&fwrite("broken",1,6,corrupt)==6&&fclose(corrupt)==0);
    }
    CHECK(d.reopen_firmware_from_checkpoint()!=Error::ok);
    CHECK(d.phase()==DurableFlash::Phase::faulted);
    CHECK(d.reopen_firmware_from_checkpoint()==Error::indeterminate);
    CHECK(!munmap(mem,0x1000000));
    d.close();
    cleanup(p);
}
int main(){erased_checkpoint();receipts();component();fail_closed_bind();mapped();reopen_from_checkpoint();failed();invalid_checkpoint();crashes();printf("Bank checkpoint: %u checks PASS; actual Store/MMIO, vm.hpp + synthetic Mach state; no guest\n",checks.load());}
