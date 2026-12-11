#ifndef NS_NVRAM_DURABLE_FLASH_H
#define NS_NVRAM_DURABLE_FLASH_H
#include "nvram_store.h"
#include "nvram_micron_flash.h"
#include <utility>

namespace ns_nvram {
// Owns only the admitted two parameter banks. No CPU map, OF formatter or defaults.
// Device methods run on one serialized owner lane; persist runs on ONE safe
// executor outside device/MMIO locks. Queue handoff and return must synchronize
// these lanes. Fence that executor before close, reopen or destruction.
class DurableFlash {
public:
    enum class Phase { closed, native, firmware, firmware_pending, firmware_committed, checkpoint, faulted };
    Phase phase() const { return phase_; } // Owner lane only.
    struct FirmwareWork {
        const uint64_t epoch, generation;
        const Bytes banks;
    private:
        friend class DurableFlash;
        const Bytes payload;
        FirmwareWork(uint64_t e, uint64_t g, Bytes b, Bytes p)
            : epoch(e), generation(g), banks(std::move(b)), payload(std::move(p)) {}
    };
    using FirmwareTicket = std::shared_ptr<const FirmwareWork>;
    class FirmwareReceipt {
    public:
        Error error() const { return error_; }
    private:
        friend class DurableFlash;
        FirmwareReceipt(FirmwareTicket t, Error e, bool a)
            : ticket_(std::move(t)), error_(e), authoritative_(a) {}
        FirmwareTicket ticket_;
        Error error_;
        bool authoritative_;
    };
    // Explicit pre-native mode; never formats or infers creation provenance.
    Error open_firmware_owned(const std::string &directory, const std::string &identity,
                              const MicronFlash::Image &context, Fault fault = nullptr, void *arg = nullptr,
                              bool erased_diagnostic = false);
    bool erased_diagnostic() const { return erased_diagnostic_; }
    Error firmware_snapshot(Bytes &logical) const;
    // Owner lane, no I/O. ok + empty ticket means an authoritative no-op.
    Error prepare_firmware_write(uint32_t offset, const Bytes &patch, FirmwareTicket &out);
    // ONE executor, externally synchronized/fenced exactly as native persist.
    FirmwareReceipt persist_firmware(const FirmwareTicket &ticket);
    // Owner lane after executor return. Success publishes model but does not yet
    // authorize handoff: the caller must publish the OF result before ack below.
    Error finish_firmware(const FirmwareReceipt &receipt);
    Error acknowledge_firmware(const FirmwareTicket &ticket, bool result_delivered);
    Error seal_firmware(); // One-way, no I/O; refuses pending/unreported/failed work.
    // Launch-owner lifecycle I/O only, after initialization/open and before OF
    // entry. Re-reads the Store without dropping either owner lock or chip.
    // Refuses native/pending/unreported phases before touching executor state.
    Error verify_launch_snapshot(std::shared_ptr<const Snapshot> &out);
    static constexpr uint32_t bank_start = 0x4000;
    struct Work {
        const uint64_t token, generation;
        const Bytes banks;
    private:
        friend class DurableFlash;
        Work(uint64_t t, uint64_t g, Bytes b) : token(t), generation(g), banks(std::move(b)) {}
    };
    using Ticket = std::shared_ptr<const Work>;
    class Receipt {
    public:
        Error error() const { return error_; }
    private:
        friend class DurableFlash;
        Receipt(Ticket t, Error e, bool a) : ticket_(std::move(t)), error_(e), authoritative_(a) {}
        Ticket ticket_;
        Error error_;
        bool authoritative_;
    };
    // Context supplies unexposed bytes, never synthesized by this adapter. Existing
    // banks override its parameter span. missing means locked but uninitialized;
    // only explicit initialize may publish the first image. Invalid state refuses.
    Error open_owned(const std::string &directory, const std::string &identity,
                     const MicronFlash::Image &context, Fault fault = nullptr, void *arg = nullptr);
    // Synchronous lifecycle I/O, never a device/MMIO operation. Missing files
    // alone do not prove factory-new provenance; this only stores supplied bytes.
    Error initialize(const Bytes &authoritative_banks);
    MicronFlash::Result read(uint32_t chip_offset, uint8_t &out) const;
    MicronFlash::Result write(uint32_t chip_offset, uint8_t data);
    // Owner lane. Captures exactly one prepared candidate; no file I/O.
    Error prepare(Ticket &out);
    // Executor lane. A private receipt binds actual store outcome to this ticket;
    // callers cannot manufacture a successful acknowledgment from a status flag.
    Receipt persist(const Ticket &ticket);
    // Owner lane, after executor return. Stale/duplicate receipts cannot mutate.
    Error finish(const Receipt &receipt);
    // Exclusive bank-checkpoint policy. No firmware/per-byte transactions may
    // share this owner while active. Fence the executor before close or reopen.
    Error begin_checkpoints();
    // Same-PID Restart transition back to firmware phase (#3360). Caller must
    // have already durably drained and joined the checkpoint executor
    // (BankCheckpoint::close() == true) and detached MMIO access. Re-verifies
    // the on-disk Store and bank selection without dropping owner locks; any
    // mismatch or corruption transitions to Phase::faulted instead of guessing.
    Error reopen_firmware_from_checkpoint();
    Error restore_banks_for_snapshot(const Bytes &banks);
    MicronFlash::Result checkpoint_read(uint32_t, uint8_t &) const;
    MicronFlash::Result checkpoint_write(uint32_t, uint8_t, bool &changed);
    bool checkpoint_array() const;
    bool checkpoint_copy(uint8_t *banks) const; // caller supplies exactly 16 KiB
    Error persist_checkpoint(const Bytes &banks); // safe executor only
    void close();
    ~DurableFlash() { close(); }
private:
    mutable Phase phase_ = Phase::closed;
    uint64_t epoch_ = 0;
    FirmwareTicket firmware_active_;
    std::unique_ptr<MicronFlash> firmware_replacement_;
    bool firmware_persisted_ = false;
    Store store_;
    MicronFlash::Image context_;
    std::string context_digest_;
    Bytes bind_context(const Bytes &banks) const;
    std::unique_ptr<MicronFlash> chip_;
    Ticket active_;
    bool owned_ = false, persisted_ = false;
    bool erased_diagnostic_ = false; // Immutable while the checkpoint executor is live.
    void attach(const Bytes &banks);
};
}
#endif
