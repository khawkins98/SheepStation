#include "nvram_durable_flash.h"
#include "nvram_firmware_transaction.h"
#include <limits>
#include <algorithm>
#include <utility>
#include "rom_identity_digest.hpp"

namespace ns_nvram {
static bool erased_banks(const Bytes &banks) {
    return banks.size()==parameter_bytes &&
        std::all_of(banks.begin(),banks.end(),[](uint8_t b){return b==0xff;});
}
Bytes DurableFlash::bind_context(const Bytes &banks) const {
    Bytes payload(context_digest_.begin(), context_digest_.end());
    payload.insert(payload.end(), banks.begin(), banks.end());
    return payload;
}

void DurableFlash::attach(const Bytes &banks) {
    MicronFlash::Image image = context_;
    std::copy(banks.begin(), banks.end(), image.begin() + bank_start);
    chip_.reset(new MicronFlash(std::move(image)));
}
void DurableFlash::close() {
    // Executor fencing is the owner's obligation: there is no hidden thread,
    // destructor save, reset repair or lock-file replacement here.
    phase_ = Phase::closed;
    firmware_active_.reset();
    firmware_replacement_.reset();
    firmware_persisted_ = false;
    active_.reset();
    chip_.reset();
    context_.clear();
    context_digest_.clear();
    store_.close();
    owned_ = persisted_ = false;
    erased_diagnostic_ = false;
}
Error DurableFlash::open_owned(const std::string &directory, const std::string &identity,
                               const MicronFlash::Image &context, Fault fault, void *arg) {
    close();
    if (epoch_ == std::numeric_limits<uint64_t>::max()) return Error::invalid;
    ++epoch_;
    if (context.size() != MicronFlash::capacity)
        return Error::invalid;
    Error error = store_.open_owned_layout(directory, identity, Layout::core99_parameter_banks,
                                           fault, arg);
    if (error != Error::ok)
        return error;
    owned_ = true;
    phase_ = Phase::native;
    context_ = context;
    MicronFlash::Image unexposed = context;
    std::fill(unexposed.begin() + bank_start,
              unexposed.begin() + bank_start + parameter_bytes, 0);
    char digest[65];
    rom_identity_sha256_hex(unexposed.data(), unexposed.size(), digest);
    context_digest_.assign(digest, context_digest_bytes);
    auto snapshot = store_.snapshot();
    if (!snapshot->generation)
        return Error::missing;
    if (!std::equal(context_digest_.begin(), context_digest_.end(), snapshot->payload.begin())) {
        close();
        return Error::identity;
    }
    attach(Bytes(snapshot->payload.begin() + context_digest_bytes, snapshot->payload.end()));
    return Error::ok;
}
Error DurableFlash::initialize(const Bytes &banks) {
    if (!owned_)
        return Error::invalid;
    // This guard must precede Store access: its snapshot changes on the executor.
    if (chip_ || active_ || firmware_active_)
        return Error::conflict;
    if (phase_ == Phase::faulted) return Error::indeterminate;
    auto snapshot = store_.snapshot();
    if (!snapshot)
        return Error::indeterminate;
    if (snapshot->generation)
        return Error::conflict;
    // A caller must supply actual initial bytes. No bank validity/default check
    // is imposed: guest-invalid and intentional-zero settings remain raw bytes.
    if (banks.size() != parameter_bytes)
        return Error::invalid;
    if (phase_ == Phase::firmware) {
        ns_nvram_firmware_txn::Selection selected;
        if (ns_nvram_firmware_txn::select(banks, selected) != ns_nvram_firmware_txn::Result::ok &&
            !(erased_diagnostic_ && erased_banks(banks))) {
            phase_ = Phase::faulted;
            return Error::invalid;
        }
    }
    Error error = store_.commit(0, bind_context(banks));
    if (error == Error::ok)
        attach(banks);
    else if (phase_ == Phase::firmware)
        phase_ = Phase::faulted;
    return error;
}
MicronFlash::Result DurableFlash::read(uint32_t offset, uint8_t &out) const {
    if (offset < bank_start || offset - bank_start >= parameter_bytes)
        return MicronFlash::Result::range;
    if (phase_ != Phase::native) {
        if (phase_ != Phase::closed) phase_ = Phase::faulted;
        return MicronFlash::Result::recovery_required;
    }
    return chip_ ? chip_->read(offset, out) : MicronFlash::Result::recovery_required;
}
MicronFlash::Result DurableFlash::write(uint32_t offset, uint8_t data) {
    if (offset < bank_start || offset - bank_start >= parameter_bytes)
        return MicronFlash::Result::range;
    if (phase_ != Phase::native) {
        if (phase_ != Phase::closed) phase_ = Phase::faulted;
        return MicronFlash::Result::recovery_required;
    }
    return chip_ ? chip_->write(offset, data) : MicronFlash::Result::recovery_required;
}
Error DurableFlash::prepare(Ticket &out) {
    if (!chip_)
        return Error::invalid;
    if (phase_ != Phase::native) return Error::conflict;
    if (chip_->recovery_required())
        return Error::indeterminate;
    if (active_)
        return Error::busy;
    MicronFlash::Operation operation;
    if (!chip_->pending(operation))
        return Error::missing;
    // No accepted bus address can request an operation outside the two banks.
    // Check the entire extent again before admitting a persistent candidate.
    if (operation.start < bank_start || operation.size > parameter_bytes ||
        operation.start - bank_start > parameter_bytes - operation.size)
        return Error::invalid;
    auto snapshot = store_.snapshot();
    if (!snapshot)
        return Error::indeterminate;
    MicronFlash::Image candidate;
    auto result = chip_->prepare(operation.token, candidate);
    if (result != MicronFlash::Result::ok)
        return result == MicronFlash::Result::suspended ? Error::busy : Error::invalid;
    // The admitted window may not truncate a change to unpersisted chip bytes.
    if (!std::equal(candidate.begin(), candidate.begin() + bank_start, context_.begin()) ||
        !std::equal(candidate.begin() + bank_start + parameter_bytes, candidate.end(),
                    context_.begin() + bank_start + parameter_bytes)) {
        chip_->complete(operation.token, MicronFlash::Completion::indeterminate);
        return Error::indeterminate;
    }
    Bytes banks(candidate.begin() + bank_start, candidate.begin() + bank_start + parameter_bytes);
    active_ = Ticket(new Work(operation.token, snapshot->generation, std::move(banks)));
    persisted_ = false;
    out = active_;
    return Error::ok;
}
DurableFlash::Receipt DurableFlash::persist(const Ticket &ticket) {
    // active_ stays immutable until the owner receives this executor's result.
    // Device reads/commands may continue (busy) but close/reset cannot race it.
    if (!ticket || ticket != active_ || persisted_)
        return Receipt(ticket, Error::conflict, false);
    persisted_ = true;
    return Receipt(ticket, store_.commit(ticket->generation, bind_context(ticket->banks)), true);
}
Error DurableFlash::finish(const Receipt &receipt) {
    if (!chip_ || !active_ || receipt.ticket_ != active_ || !receipt.authoritative_ || !persisted_)
        return Error::conflict;
    auto completion = MicronFlash::Completion::indeterminate;
    if (receipt.error_ == Error::ok)
        completion = MicronFlash::Completion::durable;
    else if (receipt.error_ == Error::io)
        completion = MicronFlash::Completion::failed;
    // Conflict/corruption or post-rename uncertainty cannot be called a known
    // rollback. Quarantine until a fenced close/reopen validates authority.
    auto result = chip_->complete(active_->token, completion);
    active_.reset();
    persisted_ = false;
    if (result != MicronFlash::Result::ok)
        return Error::indeterminate;
    return receipt.error_;
}

Error DurableFlash::open_firmware_owned(const std::string &directory, const std::string &identity,
                                      const MicronFlash::Image &context, Fault fault, void *arg, bool erased_diagnostic) {
    Error error = open_owned(directory, identity, context, fault, arg);
    if (error != Error::ok && error != Error::missing) return error;
    erased_diagnostic_ = erased_diagnostic;
    phase_ = Phase::firmware;
    if (error == Error::ok) {
        Bytes logical;
        error = firmware_snapshot(logical);
        if (error != Error::ok) phase_ = Phase::faulted;
    }
    return error;
}
Error DurableFlash::firmware_snapshot(Bytes &logical) const {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::firmware) return Error::busy;
    if (!chip_) return Error::missing;
    auto snapshot = store_.snapshot();
    if (!snapshot) return Error::indeterminate;
    Bytes banks(snapshot->payload.begin()+context_digest_bytes, snapshot->payload.end());
    ns_nvram_firmware_txn::Selection selected;
    if (ns_nvram_firmware_txn::select(banks, selected) != ns_nvram_firmware_txn::Result::ok) {
        // Core99 copies bank A when both banks are invalid. Expose only exact
        // erased genesis here; malformed backing never earns synthesized bytes.
        if(!erased_diagnostic_ || !erased_banks(banks)) return Error::invalid;
        selected.bank=0;
    }
    const size_t base = selected.bank * ns_nvram_firmware_txn::bank_size;
    Bytes copy(banks.begin()+base, banks.begin()+base+ns_nvram_firmware_txn::bank_size);
    logical.swap(copy);
    return Error::ok;
}
Error DurableFlash::prepare_firmware_write(uint32_t offset, const Bytes &patch, FirmwareTicket &out) {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::firmware) return Error::busy;
    if (!chip_) return Error::missing;
    auto snapshot = store_.snapshot();
    if (!snapshot) { phase_ = Phase::faulted; return Error::indeterminate; }
    Bytes banks(snapshot->payload.begin()+context_digest_bytes, snapshot->payload.end());
    ns_nvram_firmware_txn::Candidate candidate;
    const auto result = ns_nvram_firmware_txn::build(banks, offset, patch, candidate);
    if (result != ns_nvram_firmware_txn::Result::ok) {
        phase_ = Phase::faulted;
        return Error::invalid;
    }
    if (!candidate.changed) { out.reset(); return Error::ok; }
    // All allocations precede publication. A successful receipt swaps this
    // prepared model without allocating or inventing native command completion.
    MicronFlash::Image image = context_;
    std::copy(candidate.banks.begin(),candidate.banks.end(),image.begin()+bank_start);
    std::unique_ptr<MicronFlash> replacement(new MicronFlash(std::move(image)));
    Bytes payload = bind_context(candidate.banks);
    FirmwareTicket ticket(new FirmwareWork(epoch_, snapshot->generation,
                                           std::move(candidate.banks), std::move(payload)));
    firmware_replacement_ = std::move(replacement);
    firmware_active_ = ticket;
    firmware_persisted_ = false;
    phase_ = Phase::firmware_pending;
    out = ticket;
    return Error::ok;
}
DurableFlash::FirmwareReceipt DurableFlash::persist_firmware(const FirmwareTicket &ticket) {
    // Do not read phase_: the owner may latch an early native access while
    // this executor is blocked. Ticket/payload stay immutable until return.
    if (!ticket || ticket != firmware_active_ || firmware_persisted_)
        return FirmwareReceipt(ticket, Error::conflict, false);
    firmware_persisted_ = true;
    return FirmwareReceipt(ticket,store_.commit(ticket->generation,ticket->payload),true);
}
Error DurableFlash::finish_firmware(const FirmwareReceipt &receipt) {
    if (!firmware_active_ || receipt.ticket_ != firmware_active_ || !receipt.authoritative_ ||
        !firmware_persisted_ || !firmware_replacement_)
        return Error::conflict;
    if (receipt.error_ == Error::ok) chip_.swap(firmware_replacement_);
    firmware_replacement_.reset();
    if (receipt.error_ != Error::ok || phase_ == Phase::faulted) {
        phase_ = Phase::faulted;
        firmware_active_.reset();
        return receipt.error_ == Error::ok ? Error::indeterminate : receipt.error_;
    }
    phase_ = Phase::firmware_committed;
    return Error::ok;
}
Error DurableFlash::acknowledge_firmware(const FirmwareTicket &ticket, bool delivered) {
    if (phase_ != Phase::firmware_committed || !ticket || ticket != firmware_active_)
        return Error::conflict;
    firmware_active_.reset();
    firmware_persisted_ = false;
    phase_ = delivered ? Phase::firmware : Phase::faulted;
    return delivered ? Error::ok : Error::indeterminate;
}
Error DurableFlash::seal_firmware() {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::firmware || !chip_ || firmware_active_ || active_)
        return Error::busy;
    phase_ = Phase::native;
    return Error::ok;
}
Error DurableFlash::verify_launch_snapshot(std::shared_ptr<const Snapshot> &out) {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::firmware || active_ || firmware_active_) return Error::busy;
    if (!owned_) return Error::invalid;
    if (!chip_) return Error::missing;
    std::shared_ptr<const Snapshot> actual;
    Error error = store_.verify_current(actual);
    if (error != Error::ok) {
        phase_ = Phase::faulted;
        return error;
    }
    if (actual->payload.size() != parameter_payload_bytes ||
        !std::equal(context_digest_.begin(), context_digest_.end(), actual->payload.begin())) {
        phase_ = Phase::faulted;
        return Error::identity;
    }
    out = std::move(actual);
    return Error::ok;
}
}

namespace ns_nvram {
Error DurableFlash::begin_checkpoints() {
    if (phase_ != Phase::native || !chip_ || active_ || firmware_active_ || chip_->recovery_required())
        return Error::conflict;
    Bytes banks(chip_->completed_image().begin()+bank_start,
                chip_->completed_image().begin()+bank_start+parameter_bytes);
    ns_nvram_firmware_txn::Selection selected;
    if (ns_nvram_firmware_txn::select(banks,selected)!=ns_nvram_firmware_txn::Result::ok &&
        !(erased_diagnostic_ && erased_banks(banks)))
        return Error::invalid;
    phase_ = Phase::checkpoint; return Error::ok;
}
Error DurableFlash::reopen_firmware_from_checkpoint() {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::checkpoint || !owned_ || !chip_ || active_ || firmware_active_ ||
        chip_->recovery_required())
        return Error::conflict;
    // Same-PID Restart (#3360): BankCheckpoint::close() has already joined its
    // executor thread and flushed dirty banks, and MMIO access is unbound.
    // Re-verify the durable Store and bank selection before re-entering
    // firmware phase so an unsynced or corrupted Store never earns a silent
    // warm boot. Owner locks remain continuously held across this transition.
    std::shared_ptr<const Snapshot> actual;
    Error error = store_.verify_current(actual);
    if (error != Error::ok) {
        phase_ = Phase::faulted;
        return error;
    }
    if (actual->payload.size() != parameter_payload_bytes ||
        !std::equal(context_digest_.begin(), context_digest_.end(), actual->payload.begin())) {
        phase_ = Phase::faulted;
        return Error::identity;
    }
    Bytes banks(actual->payload.begin() + context_digest_bytes, actual->payload.end());
    ns_nvram_firmware_txn::Selection selected;
    if (ns_nvram_firmware_txn::select(banks, selected) != ns_nvram_firmware_txn::Result::ok &&
        !(erased_diagnostic_ && erased_banks(banks))) {
        phase_ = Phase::faulted;
        return Error::invalid;
    }
    attach(banks);
    phase_ = Phase::firmware;
    return Error::ok;
}
Error DurableFlash::restore_banks_for_snapshot(const Bytes &banks) {
    if (phase_ == Phase::faulted) return Error::indeterminate;
    if (phase_ != Phase::firmware || !owned_ || active_ || firmware_active_)
        return Error::conflict;
    if (banks.size() != parameter_bytes)
        return Error::invalid;
    ns_nvram_firmware_txn::Selection selected;
    if (ns_nvram_firmware_txn::select(banks, selected) != ns_nvram_firmware_txn::Result::ok &&
        !(erased_diagnostic_ && erased_banks(banks))) {
        phase_ = Phase::faulted;
        return Error::invalid;
    }
    auto snapshot = store_.snapshot();
    if (!snapshot) {
        phase_ = Phase::faulted;
        return Error::indeterminate;
    }
    Error error = store_.commit(snapshot->generation, bind_context(banks));
    if (error != Error::ok) {
        phase_ = Phase::faulted;
        return error;
    }
    attach(banks);
    return Error::ok;
}
MicronFlash::Result DurableFlash::checkpoint_read(uint32_t off, uint8_t &out) const {
    if (phase_ != Phase::checkpoint || off < bank_start || off-bank_start >= parameter_bytes)
        return MicronFlash::Result::range;
    return chip_->read(off,out);
}
MicronFlash::Result DurableFlash::checkpoint_write(uint32_t off, uint8_t value, bool &changed) {
    changed=false;
    if (phase_ != Phase::checkpoint || off < bank_start || off-bank_start >= parameter_bytes)
        return MicronFlash::Result::range;
    auto r=chip_->write(off,value); MicronFlash::Operation op;
    if (r==MicronFlash::Result::ok && chip_->pending(op)) {
        r=chip_->complete_volatile(op.token); changed=r==MicronFlash::Result::ok;
    }
    return r;
}
bool DurableFlash::checkpoint_array() const { return phase_==Phase::checkpoint && chip_->array_mode(); }
bool DurableFlash::checkpoint_copy(uint8_t *out) const {
    if (phase_!=Phase::checkpoint || !out || chip_->recovery_required()) return false;
    std::copy(chip_->completed_image().begin()+bank_start,
              chip_->completed_image().begin()+bank_start+parameter_bytes,out); return true;
}
Error DurableFlash::persist_checkpoint(const Bytes &banks) {
    // Executor owns Store; phase/context are immutable until it has been joined.
    if (phase_!=Phase::checkpoint) return Error::conflict;
    ns_nvram_firmware_txn::Selection selected;
    if (ns_nvram_firmware_txn::select(banks,selected)!=ns_nvram_firmware_txn::Result::ok)
        // busy means settled but volatile in this explicit diagnostic. Never
        // replace durable bytes with two invalid banks, even after a valid save.
        return erased_diagnostic_ ? Error::busy : Error::invalid;
    auto snapshot=store_.snapshot();
    return snapshot ? store_.commit(snapshot->generation,bind_context(banks)) : Error::indeterminate;
}
}
