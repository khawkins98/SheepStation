#include "nvram_micron_flash.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

// Tier 2 independent implementation of Micron Q10.fm Rev.E 6/04 EN,
// 09005aef81136a91, SHA256 78b5a52b5ab9a18a9515f6a21b17fe0a34acc3a2bb783e4c6cb0850a657fffb0.
// Figure 3 and Tables 3-7 specify geometry/IDs/commands. The explicit completion
// and quarantine policy is virtual, not an assertion about analog power failure.
// See docs/newworld-boot/NVRAM-MICRON-FLASH.md for source and integration limits.
namespace ns_nvram {
MicronFlash::MicronFlash(Image image) : image_(std::move(image)) {
    if (image_.size() != capacity)
        throw std::invalid_argument("Micron flash requires a supplied 1 MiB image");
}

bool MicronFlash::block_at(uint32_t address, Block &out) {
    if (address >= capacity)
        return false;
    if (address < 0x4000)
        out = {0, 0x4000};
    else if (address < 0x6000)
        out = {0x4000, 0x2000};
    else if (address < 0x8000)
        out = {0x6000, 0x2000};
    else if (address < 0x20000)
        out = {0x8000, 0x18000};
    else
        out = {address & ~uint32_t(0x1ffff), 0x20000};
    return true;
}

MicronFlash::Result MicronFlash::read(uint32_t address, uint8_t &out) const {
    if (address >= capacity)
        return Result::range;
    if (recovery_)
        return Result::recovery_required;
    if (active_ && !suspended_) {
        out = status_;
    } else if (mode_ == Mode::array) {
        // Datasheet permits only other blocks during erase suspension. Refuse
        // the target rather than synthesize unspecified partially erased data.
        if (suspended_ && address >= operation_.start &&
            address - operation_.start < operation_.size)
            return Result::suspended;
        out = image_[address];
    } else if (mode_ == Mode::identify) {
        out = (address & 1) ? 0x99 : 0x89;
    } else if (mode_ == Mode::status) {
        out = status_;
    } else {
        // A read between the two setup cycles has no admitted adapter contract.
        return Result::unsupported;
    }
    return Result::ok;
}

uint8_t MicronFlash::operation_error() const {
    return operation_.kind == Kind::program ? 0x10 : 0x20;
}

MicronFlash::Result MicronFlash::start(Kind kind, uint32_t address, uint8_t data) {
    mode_ = Mode::status;
    uint8_t error = kind == Kind::program ? 0x10 : 0x20;
    // VPP status latches and inhibits new operations until explicit clear/reset.
    if (status_ & 0x08)
        return Result::ok;
    if (!vpp_ || (address < 0x4000 && !boot_unlocked_)) {
        status_ |= error;
        if (!vpp_)
            status_ |= 0x08;
        return Result::ok;
    }
    if (next_token_ == std::numeric_limits<uint64_t>::max()) {
        recovery_ = true; // Never recycle operation identities after wrap.
        return Result::recovery_required;
    }
    Block block;
    block_at(address, block);
    operation_ = {next_token_++, kind, kind == Kind::program ? address : block.start,
                  kind == Kind::program ? 1u : block.size, data};
    active_ = true;
    suspended_ = false;
    executing_ = false;
    status_ &= ~uint8_t(0xc0);
    return Result::ok;
}

MicronFlash::Result MicronFlash::write(uint32_t address, uint8_t data) {
    if (address >= capacity)
        return Result::range;
    if (recovery_)
        return Result::recovery_required;
    if (active_) {
        if (!suspended_) {
            if (operation_.kind == Kind::erase && data == 0xb0) {
                // prepare claims the executor publication boundary. After it,
                // completion wins this suspend race: remain busy, then report
                // the completed operation. Never claim suspension while a
                // prepared replacement can already be published externally.
                if (executing_)
                    return Result::ok;
                // Virtual scheduler suspends at this API boundary, with no
                // intermediate byte mutation. No silicon suspend latency claim.
                suspended_ = true;
                status_ |= 0xc0;
                mode_ = Mode::status;
                return Result::ok;
            }
            // WRITE ignores commands; ERASE accepts only suspend while busy.
            // In particular FF cannot cancel an in-flight operation.
            return Result::busy;
        }
        if (data == 0xd0) {
            suspended_ = false;
            status_ &= ~uint8_t(0xc0);
            mode_ = Mode::status;
        } else if (data == 0xff) {
            mode_ = Mode::array;
        } else if (data == 0x70) {
            mode_ = Mode::status;
        } else {
            return Result::unsupported;
        }
        return Result::ok;
    }
    if (mode_ == Mode::program_setup) {
        if (data == 0xff) { // Datasheet null WRITE, not a reset command.
            mode_ = Mode::status;
            return Result::ok;
        }
        return start(Kind::program, address, data);
    }
    if (mode_ == Mode::erase_setup) {
        if (data != 0xd0) {
            status_ |= 0x30;
            mode_ = Mode::status;
            return Result::ok;
        }
        return start(Kind::erase, address, data);
    }
    switch (data) {
    case 0xff:
        mode_ = Mode::array;
        break;
    case 0x90:
        mode_ = Mode::identify;
        break;
    case 0x70:
        mode_ = Mode::status;
        break;
    case 0x50:
        status_ &= ~uint8_t(0x38);
        mode_ = Mode::status;
        break;
    case 0x40:
    case 0x10:
        mode_ = Mode::program_setup;
        break;
    case 0x20:
        mode_ = Mode::erase_setup;
        break;
    default:
        // Reserved/unlisted commands are not specified. An explicit refusal
        // prevents a future bus adapter from inventing a successful operation.
        return Result::unsupported;
    }
    return Result::ok;
}

bool MicronFlash::pending(Operation &out) const {
    if (!active_ || recovery_)
        return false;
    out = operation_;
    return true;
}

MicronFlash::Result MicronFlash::prepare(uint64_t token, Image &replacement) {
    if (recovery_)
        return Result::recovery_required;
    if (!active_ || token != operation_.token)
        return Result::stale;
    if (suspended_)
        return Result::suspended;
    if (executing_)
        return Result::busy;
    Image next = image_;
    if (operation_.kind == Kind::program)
        next[operation_.start] &= operation_.data;
    else
        std::fill(next.begin() + operation_.start,
                  next.begin() + operation_.start + operation_.size, 0xff);
    replacement.swap(next);
    executing_ = true;
    return Result::ok;
}

MicronFlash::Result MicronFlash::complete_volatile(uint64_t token) {
    if (recovery_ || !active_ || operation_.token != token || suspended_ || executing_)
        return Result::unsupported;
    executing_ = true;
    return complete(token, Completion::volatile_memory);
}

MicronFlash::Result MicronFlash::complete(uint64_t token, Completion result) {
    if (recovery_)
        return Result::recovery_required;
    if (!active_ || token != operation_.token)
        return Result::stale;
    if (suspended_)
        return Result::suspended;
    if (!executing_)
        return Result::unsupported;
    if (result == Completion::indeterminate) {
        recovery_ = true;
        active_ = false;
        return Result::recovery_required;
    }
    if (result == Completion::durable || result == Completion::volatile_memory) {
        // Only 1->0 is possible. A request for 0->1 keeps the AND result and
        // reports verify failure; this deterministic failure policy is virtual.
        if (operation_.kind == Kind::program) {
            image_[operation_.start] &= operation_.data;
            if (image_[operation_.start] != operation_.data)
                status_ |= 0x10;
        } else {
            std::fill(image_.begin() + operation_.start,
                      image_.begin() + operation_.start + operation_.size, 0xff);
        }
    } else {
        // Known non-publication failure: retain the last completed image and
        // expose an operation error, never ready-without-error persistence.
        status_ |= operation_error();
    }
    active_ = false;
    executing_ = false;
    status_ |= 0x80;
    mode_ = Mode::status;
    return Result::ok;
}

void MicronFlash::set_pins(bool vpp_present, bool boot_unlocked) {
    vpp_ = vpp_present;
    boot_unlocked_ = boot_unlocked;
}

void MicronFlash::reset_pin() {
    if (active_)
        recovery_ = true;
    active_ = false;
    suspended_ = false;
    executing_ = false;
    status_ = 0x80;
    mode_ = Mode::array;
}

MicronFlash::Result MicronFlash::recover(Image authoritative_image) {
    if (authoritative_image.size() != capacity)
        return Result::range;
    if (active_)
        return Result::busy;
    if (!recovery_)
        return Result::unsupported;
    image_.swap(authoritative_image);
    recovery_ = false;
    reset_pin();
    return Result::ok;
}
} // namespace ns_nvram
