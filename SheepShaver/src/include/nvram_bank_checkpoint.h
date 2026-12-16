#ifndef NS_NVRAM_BANK_CHECKPOINT_H
#define NS_NVRAM_BANK_CHECKPOINT_H
#include "nvram_durable_flash.h"
#include "mmio_bus.h"
#include <memory>
#include <cstdio>
namespace ns_nvram {
// Explicit default-off component. Borrowed DurableFlash must already be native,
// initialized, exclusively owned, and outlive this object and its joined worker.
// No guest memory, Store I/O, or allocation occurs in read/write callbacks.
class BankCheckpoint {
public:
    explicit BankCheckpoint(DurableFlash &);
    ~BankCheckpoint();
    BankCheckpoint(const BankCheckpoint &)=delete;
    BankCheckpoint &operator=(const BankCheckpoint &)=delete;
    bool start(); // safe lifecycle thread only; no implicit formatting
    bool read(uint32_t chip_offset,unsigned width,uint64_t &out);
    bool write(uint32_t chip_offset,unsigned width,uint64_t value);
    // Borrow the actual WAVE1 allocation [ff000000,2^32), CPU stopped.
    // Only the aligned bank page is protected. No historical-board/CPU-map proof.
    bool bind_wave1(void *host,uint32_t size,unsigned host_page_size);
    // Disarms the reserved sparse MMIO slot and restores RW protection.
    bool unbind_wave1();
    // Stop new callbacks, drain latest completed image, report actual Store result.
    // A future orderly quit/Restart caller MUST require true before exit 0/75
    // or in-process reset. The explicit native-wire experiment supplies a caller.
    bool flush();
    bool close(); // flush, join; also joins on failure. Unbind before destruction.
    bool failed() const;
    void report_live(FILE *,const char *phase); // CPU/exit only; pending callbacks never do I/O.
    void report_reads(FILE *) const; // Safe stopped lifecycle; positive read liveness only.
private:
    struct Impl; std::unique_ptr<Impl> p_;
};
// Pre-reserve the static sparse MMIO slot [0xff004000, 0xff008000) at cold
// startup before MMIOBusActivate().
bool bank_checkpoint_reserve_mmio();
// Lifecycle consumer only (CPU unwound/stopped); inert unless explicitly bound.
// false forbids successful Restart/exit75. Reset hook restores borrowed protection.
bool bank_checkpoint_drain_for_exit();
bool bank_checkpoint_teardown();
bool bank_checkpoint_bound();
}
#endif
