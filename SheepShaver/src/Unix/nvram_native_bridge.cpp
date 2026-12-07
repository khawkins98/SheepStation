#include "nvram_native_bridge.h"
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
namespace ns_nvram {
struct NativeFlashBridge::Impl {
    struct Job {
        DurableFlash::Ticket ticket;
        typename std::aligned_storage<sizeof(DurableFlash::Receipt),alignof(DurableFlash::Receipt)>::type slot;
        bool constructed=false;
        DurableFlash::Receipt *receipt() { return reinterpret_cast<DurableFlash::Receipt *>(&slot); }
        ~Job() { if(constructed) receipt()->~Receipt(); }
    };
    DurableFlash &owner;
    Counts tally;
    bool callback=false, scan=false, bad=false, closed=false, shutdown_ok=false;
    std::unique_ptr<Job> active; // Owner only; worker borrows until ready/join.
    std::mutex mutex;
    std::condition_variable wake;
    Job *queued=nullptr;
    bool stopping=false, ready=false; // Protected by mutex.
    std::thread worker;
    explicit Impl(DurableFlash &o):owner(o),worker([this]{ run(); }) {}
    void run() noexcept {
        for(;;) {
            Job *job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock,[this]{return stopping || queued;});
                if(!queued) return;
                job=queued;queued=nullptr;
            }
            // All job/receipt storage exists before publication. The Store is
            // touched only by this single executor, without a queue/device lock.
            try {
                new (&job->slot) DurableFlash::Receipt(owner.persist(job->ticket));
                job->constructed=true;
            } catch(...) {
                // The rename may already have happened. No fabricated receipt,
                // ordinary retry or successful chip acknowledgment is possible.
                std::abort();
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                ready=true;
            }
        }
    }
    bool supports(uint32_t offset,unsigned width,bool write) const {
        // Pure preflight must be possible before the functional firmware seal;
        // actual I/O below separately requires native ownership. Capability is
        // neither permission to seal nor proof of a created/initialized device.
        const auto phase=owner.phase();
        return !closed && !bad && !callback &&
            (phase==DurableFlash::Phase::native || phase==DurableFlash::Phase::firmware) &&
            (width==1 || (!write && (width==2 || width==4 || width==8))) &&
            !(offset & (width-1)) && offset>=DurableFlash::bank_start &&
            uint64_t(offset)+width<=DurableFlash::bank_start+parameter_bytes;
    }
    static bool can(void *p,uint32_t off,unsigned w,bool wr) {
        return static_cast<Impl *>(p)->supports(off,w,wr);
    }
    static bool read(void *p,uint32_t off,unsigned w,uint64_t *out) noexcept {
        auto &s=*static_cast<Impl *>(p);
        if(!out || !s.supports(off,w,false)) return false;
        if(s.owner.phase()!=DurableFlash::Phase::native) {s.bad=true;return false;}
        s.callback=true;
        uint64_t value=0;
        for(unsigned i=0;i<w;++i) {
            uint8_t b;
            if(s.owner.read(off+i,b)!=MicronFlash::Result::ok) {
                s.bad=true;s.callback=false;return false;
            }
            value=(value<<8)|b;
        }
        s.callback=false;++s.tally.reads;*out=value;return true;
    }
    static bool write(void *p,uint32_t off,unsigned w,uint64_t value) noexcept {
        auto &s=*static_cast<Impl *>(p);
        if(!s.supports(off,w,true)) return false;
        if(s.owner.phase()!=DurableFlash::Phase::native) {s.bad=true;return false;}
        s.callback=true;
        const auto result=s.owner.write(off,uint8_t(value));
        s.callback=false;
        // Micron WRITE ignores commands while busy; ERASE accepts only suspend.
        // An ignored bus cycle succeeds without completing the active operation.
        if(result!=MicronFlash::Result::ok && result!=MicronFlash::Result::busy) {
            s.bad=true;return false;
        }
        ++s.tally.writes;
        if(result==MicronFlash::Result::busy) ++s.tally.ignored_busy;
        s.scan=true;return true;
    }
    Pump complete() {
        if(!active->constructed) {
            // A queue/worker failure cannot supply a private receipt. Preserve
            // the failure rather than interpreting uninitialized receipt bytes.
            active.reset();bad=true;return Pump::fatal;
        }
        const Error result=owner.finish(*active->receipt());
        active.reset();
        if(result==Error::ok) { ++tally.durable;return Pump::completed; }
        ++tally.failed;
        if(result==Error::io) return Pump::device_error;
        bad=true;return Pump::fatal;
    }
    Pump pump() {
        if(closed || bad || callback) {
            bad=true;return Pump::fatal;
        }
        if(owner.phase()==DurableFlash::Phase::firmware && !scan && !active) return Pump::idle;
        if(owner.phase()!=DurableFlash::Phase::native) {bad=true;return Pump::fatal;}
        if(active) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if(!ready) return Pump::pending;
                ready=false;
            }
            return complete();
        }
        if(!scan) return Pump::idle;
        try {
            std::unique_ptr<Job> job(new Job); // Before prepare or any durability.
            const Error result=owner.prepare(job->ticket);
            if(result==Error::missing) {scan=false;return Pump::idle;}
            if(result==Error::busy) return Pump::pending; // Suspended, no executor.
            if(result!=Error::ok) {bad=true;return Pump::fatal;}
            active=std::move(job);scan=false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                queued=active.get();ready=false;
            }
            ++tally.submitted;wake.notify_one();return Pump::pending;
        } catch(...) {bad=true;return Pump::fatal;}
    }
    bool shutdown() {
        if(closed) return shutdown_ok;
        if(callback) return false;
        if(scan && !active && !bad) {
            const Pump result=pump();
            if(result==Pump::pending && !active) return false; // Explicit suspend.
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping=true;
        }
        wake.notify_one();worker.join();
        // Joining authenticates that no executor can still access owner/Job.
        // A failed commit stays a failed session outcome even when the pump
        // already delivered its error status to the model. Joining cannot erase
        // that evidence merely because no work remains in the queue now.
        bool success=!bad && tally.failed==0;
        if(active) {
            const Pump result=complete();
            success=success && result==Pump::completed;
        }
        closed=true;shutdown_ok=success;return success;
    }
};
NativeFlashBridge::NativeFlashBridge(DurableFlash &owner):impl_(new Impl(owner)) {}
NativeFlashBridge::~NativeFlashBridge() {
    if(!impl_->closed && !impl_->shutdown()) std::abort();
}
newsheep::core99::NativeDevice NativeFlashBridge::device() {
    newsheep::core99::NativeDevice d;
    d.opaque=impl_.get();d.supports=Impl::can;d.read=Impl::read;d.write=Impl::write;return d;
}
NativeFlashBridge::Pump NativeFlashBridge::pump() { return impl_->pump(); }
NativeFlashBridge::Counts NativeFlashBridge::counts() const { return impl_->tally; }
bool NativeFlashBridge::shutdown() { return impl_->shutdown(); }
}
