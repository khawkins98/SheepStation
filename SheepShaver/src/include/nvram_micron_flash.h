#ifndef NS_NVRAM_MICRON_FLASH_H
#define NS_NVRAM_MICRON_FLASH_H
#include <cstdint>
#include <vector>

namespace ns_nvram {
// Selected virtual MT28F008B3 bottom-boot x8, not a historical-board BOM claim.
// No CPU addresses, guest defaults, persistence calls or wall clock in this API.
class MicronFlash {
  public:
    using Image = std::vector<uint8_t>;
    static constexpr uint32_t capacity = 0x100000;
    enum class Result { ok, range, unsupported, busy, suspended, stale, recovery_required };
    enum class Kind { program, erase };
    enum class Completion { durable, failed, indeterminate, volatile_memory };
    struct Block {
        uint32_t start, size;
    };
    struct Operation {
        uint64_t token;
        Kind kind;
        uint32_t start, size;
        uint8_t data;
    };
    // Throws invalid_argument for anything other than a complete supplied image.
    explicit MicronFlash(Image image);
    MicronFlash(const MicronFlash &) = delete;
    MicronFlash &operator=(const MicronFlash &) = delete;
    static bool block_at(uint32_t address, Block &out);
    Result read(uint32_t address, uint8_t &out) const;
    Result write(uint32_t address, uint8_t data);
    bool pending(Operation &out) const;
    // Safe-executor boundary: produce the exact immutable replacement and claim
    // execution once. Suspend before prepare pauses; after prepare completion
    // wins the race. The caller serializes prepare with ALL chip methods.
    Result prepare(uint64_t token, Image &replacement);
    // durable asserts that this exact replacement was durably acknowledged by
    // the executor. The model itself cannot establish host persistence.
    Result complete(uint64_t token, Completion result);
    // Explicit bank-checkpoint policy only: ready means RAM completion, not durability.
    // No allocation or executor claim; callers must serialize and checkpoint separately.
    Result complete_volatile(uint64_t token);
    bool array_mode() const { return mode_ == Mode::array && !active_; }
    // Virtual pins: sampled when an operation is accepted, not during it.
    void set_pins(bool vpp_present, bool boot_unlocked);
    // Owner must fence outstanding executor work before reset/recovery. A reset
    // while active invalidates the token and quarantines the chip: no invented
    // exact interrupted bytes are exposed as real silicon behavior.
    void reset_pin();
    Result recover(Image authoritative_image);
    bool recovery_required() const { return recovery_; }
    const Image &completed_image() const { return image_; }

  private:
    enum class Mode { array, identify, status, program_setup, erase_setup };
    Image image_;
    Mode mode_ = Mode::array;
    uint8_t status_ = 0x80;
    bool vpp_ = true, boot_unlocked_ = false;
    bool active_ = false, suspended_ = false, recovery_ = false, executing_ = false;
    uint64_t next_token_ = 1;
    Operation operation_{};
    Result start(Kind kind, uint32_t address, uint8_t data);
    uint8_t operation_error() const;
};
} // namespace ns_nvram
#endif
