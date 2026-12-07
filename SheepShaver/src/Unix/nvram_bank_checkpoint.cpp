#include "nvram_bank_checkpoint.h"
#include "core99_native_aperture.h"
#include <condition_variable>
#include <mutex>
#include <thread>
#include <sys/mman.h>
#include <unistd.h>
#include <limits>
#include <cstdlib>
#include <cstdio>
namespace ns_nvram {
static BankCheckpoint *bound_checkpoint=nullptr;
struct BankCheckpoint::Impl {
    DurableFlash &owner;
    mutable std::mutex lock;
    std::condition_variable wake;
    std::thread worker;
    uint64_t dirty=0, requested=0, durable=0, settled=0;
    struct First {uint32_t off;unsigned width;uint64_t value;bool pending;};
    First first[2][2]={};uint64_t reported[2]={}; // Callback POD only; CPU/exit code does stdio.
    uint64_t reads[2][4]={}, writes[2]={}; // Widths 1/2/4/8, per bank.
    bool started=false, frozen=false, stop=false, bad=false, persistence_failed=false;
    uint8_t *backing=nullptr;
    MMIODevice device={};
    explicit Impl(DurableFlash &o):owner(o) {}
    bool supports(uint32_t off,unsigned n,bool wr) const {
        return (n==1 || (!wr && (n==2 || n==4 || n==8))) && !(off&(n-1)) &&
            off>=0x4000 && uint64_t(off)+n<=0x8000;
    }
    void run() noexcept {
        try {
            Bytes banks(parameter_bytes); // Only this safe executor allocates/does I/O.
            for(;;) {
                uint64_t generation;
                {
                    std::unique_lock<std::mutex> g(lock);
                    wake.wait(g,[this]{return stop || bad || persistence_failed || requested>settled;});
                    if(bad || persistence_failed || (stop && requested<=settled)) break;
                    generation=dirty;
                    if(!owner.checkpoint_copy(banks.data())) {bad=true;wake.notify_all();break;}
                }
                const Error result=owner.persist_checkpoint(banks); // No MMIO/device lock held.
                {
                    std::lock_guard<std::mutex> g(lock);
                    // Keep serving the genuine RAM chip after an I/O/checkpoint failure,
                    // but never submit another Store transaction or claim clean exit.
                    // Erased diagnostics may reach an invalid intermediate image.
                    // Settle that request without claiming durability or poisoning
                    // a later valid save. All other failures retain quarantine.
                    if(result==Error::ok) durable=generation;
                    else if(result!=Error::busy || !owner.erased_diagnostic()) persistence_failed=true;
                    settled=generation;
                    wake.notify_all();
                }
            }
        } catch(...) {std::lock_guard<std::mutex> g(lock);persistence_failed=true;wake.notify_all();}
    }
    static uint64_t bus_read(void *p,uint32_t ea,unsigned n) {
        uint64_t value;
        if(!static_cast<BankCheckpoint *>(p)->read(ea-0xff000000u,n,value)) {
            std::fputs("[NVRAM-CHECKPOINT] fatal refused bus read; no guest success\n",stderr);std::abort();
        }
        return value;
    }
    static void bus_write(void *p,uint32_t ea,unsigned n,uint64_t value) {
        if(!static_cast<BankCheckpoint *>(p)->write(ea-0xff000000u,n,value)) {
            std::fputs("[NVRAM-CHECKPOINT] fatal refused bus write; no guest success\n",stderr);std::abort();
        }
    }
};
BankCheckpoint::BankCheckpoint(DurableFlash &o):p_(new Impl(o)) {}
BankCheckpoint::~BankCheckpoint() {
    // A mapped callback must never retain a destroyed owner. Failed persistence
    // is reportable via close(), but failed mapping teardown is a fatal misuse.
    if(p_->backing) std::abort();
    close();
}
bool BankCheckpoint::start() {
    std::lock_guard<std::mutex> g(p_->lock);
    if(p_->started || p_->bad || p_->owner.begin_checkpoints()!=Error::ok) return false;
    p_->started=true;
    try {p_->worker=std::thread([this]{p_->run();});}
    catch(...) {p_->bad=true;p_->frozen=true;return false;}
    return true;
}
bool BankCheckpoint::read(uint32_t off,unsigned n,uint64_t &out) {
    std::lock_guard<std::mutex> g(p_->lock);
    if(!p_->started || p_->bad || p_->frozen || !p_->supports(off,n,false)) return false;
    uint64_t value=0;
    for(unsigned i=0;i<n;++i) {uint8_t b;
        if(p_->owner.checkpoint_read(off+i,b)!=MicronFlash::Result::ok) {p_->bad=true;p_->wake.notify_all();return false;}
        value=(value<<8)|b;
    }
    const unsigned b=(off-0x4000)/0x2000;if(!(p_->reads[b][0]|p_->reads[b][1]|p_->reads[b][2]|p_->reads[b][3]))p_->first[b][0]={off,n,value,true};
    ++p_->reads[(off-0x4000)/0x2000][n==8?3:n==4?2:n==2?1:0];out=value;return true;
}
bool BankCheckpoint::write(uint32_t off,unsigned n,uint64_t value) {
    std::lock_guard<std::mutex> g(p_->lock);
    if(!p_->started || p_->bad || p_->frozen || !p_->supports(off,n,true)) return false;
    bool changed=false;
    if(p_->owner.checkpoint_write(off,uint8_t(value),changed)!=MicronFlash::Result::ok ||
       (changed && p_->dirty==std::numeric_limits<uint64_t>::max())) {
        p_->bad=true;p_->wake.notify_all();return false;
    }
    const unsigned b=(off-0x4000)/0x2000;if(!p_->writes[b])p_->first[b][1]={off,n,uint8_t(value),true};
    ++p_->writes[(off-0x4000)/0x2000];
    if(changed) ++p_->dirty;
    // v02.28 +58c/+684/+6bc sends FF after erase/program AND failures. This is
    // a dirty-array checkpoint request, NOT a successful guest-flush marker.
    // Worker validates at least one bank before replacing the prior valid image.
    if(!p_->persistence_failed && uint8_t(value)==0xff && p_->owner.checkpoint_array() && p_->dirty>p_->requested) {
        p_->requested=p_->dirty;p_->wake.notify_one();
    }
    return true;
}
bool BankCheckpoint::flush() {
    std::unique_lock<std::mutex> g(p_->lock);
    p_->frozen=true; // No new device effects after the drain target is captured.
    if(!p_->started || p_->bad || p_->persistence_failed) return false;
    p_->requested=p_->dirty;p_->wake.notify_one();
    p_->wake.wait(g,[this]{return p_->bad || p_->persistence_failed || p_->settled>=p_->requested;});
    return !p_->bad && !p_->persistence_failed && p_->durable>=p_->requested;
}
bool BankCheckpoint::close() {
    bool ok;
    {std::lock_guard<std::mutex> g(p_->lock);if(!p_->started) return !p_->bad;}
    ok=flush();
    {std::lock_guard<std::mutex> g(p_->lock);p_->stop=true;p_->wake.notify_all();}
    if(p_->worker.joinable()) p_->worker.join();
    return ok;
}
bool BankCheckpoint::failed() const {std::lock_guard<std::mutex> g(p_->lock);return p_->bad || p_->persistence_failed;}
void BankCheckpoint::report_live(FILE *out,const char *phase) {
    std::unique_lock<std::mutex> g(p_->lock,std::try_to_lock);if(!g.owns_lock())return;
    for(unsigned b=0;b<2;++b) {
        for(unsigned w=0;w<2;++w) {auto &f=p_->first[b][w];if(f.pending) {std::fprintf(out,"[NVRAM-ACCESS] FIRST bank=%u op=%s offset=%04x width=%u value=%016llx when=%s\n",b,w?"write":"read",f.off,f.width,(unsigned long long)f.value,phase);f.pending=false;}}
        const auto &r=p_->reads[b];const uint64_t reads=r[0]+r[1]+r[2]+r[3],total=reads+p_->writes[b];
        if(total/4096>p_->reported[b]) {std::fprintf(out,"[NVRAM-ACCESS] PROGRESS bank=%u reads=%llu writes=%llu threshold=4096 when=%s\n",b,(unsigned long long)reads,(unsigned long long)p_->writes[b],phase);p_->reported[b]=total/4096;}
    }
}
void BankCheckpoint::report_reads(FILE *out) const {
    std::unique_lock<std::mutex> g(p_->lock,std::try_to_lock);
    if(!g.owns_lock()) {std::fprintf(out,"[NVRAM-NATIVE-WIRE] DEVICE unavailable reason=lock-busy\n");return;}
    for(unsigned b=0;b<2;++b) std::fprintf(out,
        "[NVRAM-NATIVE-WIRE] DEVICE bank=%u byte_reads=%llu half_reads=%llu word_reads=%llu double_reads=%llu byte_writes=%llu\n",b,
        (unsigned long long)p_->reads[b][0],(unsigned long long)p_->reads[b][1],
        (unsigned long long)p_->reads[b][2],(unsigned long long)p_->reads[b][3],(unsigned long long)p_->writes[b]);
    if(p_->owner.erased_diagnostic()) std::fprintf(out,
        "[NVRAM-CHECKPOINT] erased-diagnostic settled=%llu durable=%llu volatile=%llu\n",
        (unsigned long long)p_->settled,(unsigned long long)p_->durable,
        (unsigned long long)(p_->settled-p_->durable));
}
bool BankCheckpoint::bind_wave1(void *host,uint32_t size,unsigned page) {
    using namespace newsheep::core99;
    std::lock_guard<std::mutex> g(p_->lock);
    const uintptr_t h=reinterpret_cast<uintptr_t>(host);
    if(!p_->started || p_->frozen || p_->bad || p_->persistence_failed || p_->backing || bound_checkpoint || !h || size!=0x1000000 ||
       page!=unsigned(sysconf(_SC_PAGESIZE)) || !page || (page&(page-1)) || page>0x4000 ||
       h%page || h>UINTPTR_MAX-size || native_aperture().active() ||
       MMIOBusSpanIntersects(0xff004000,0x4000) || MMIOApertureSpanInRange(0xff004000,0x4000)) return false;
    p_->device.name="nvram-bank-checkpoint";p_->device.opaque=this;
    p_->device.read=Impl::bus_read;p_->device.write=Impl::bus_write;
    auto bytes=static_cast<uint8_t *>(host);
    if(mprotect(bytes+0x4000,0x4000,PROT_NONE)) return false;
    if(!MMIOBusRegister(0xff004000,0x4000,MMIO_TRAPPED_SPARSE,&p_->device)) {
        if(mprotect(bytes+0x4000,0x4000,PROT_READ|PROT_WRITE)) std::abort();
        return false;
    }
    p_->backing=bytes;bound_checkpoint=this;MMIOBusActivate();return true;
}
bool BankCheckpoint::unbind_wave1() {
    std::lock_guard<std::mutex> g(p_->lock);
    if(!p_->backing) return true;
    if(!MMIOBusUnregisterLast(&p_->device) ||
       mprotect(p_->backing+0x4000,0x4000,PROT_READ|PROT_WRITE)) return false;
    p_->backing=nullptr;bound_checkpoint=nullptr;return true;
}
}

namespace ns_nvram {
bool bank_checkpoint_drain_for_exit() {
    if(!bound_checkpoint || bound_checkpoint->close()) return true;
    std::fprintf(stderr,"[NVRAM-CHECKPOINT] persistence failed; clean exit/Restart refused\n");
    return false;
}
bool bank_checkpoint_teardown() {
    return !bound_checkpoint || bound_checkpoint->unbind_wave1();
}
}

namespace ns_nvram { bool bank_checkpoint_bound() { return bound_checkpoint!=nullptr; } }
