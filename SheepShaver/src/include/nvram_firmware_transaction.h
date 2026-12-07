#ifndef NS_NVRAM_FIRMWARE_TRANSACTION_H
#define NS_NVRAM_FIRMWARE_TRANSACTION_H
#include <cstdint>
#include <cstddef>
#include <vector>

namespace ns_nvram_firmware_txn {
using Bytes = std::vector<uint8_t>;
constexpr uint32_t policy_version = 1; // NewSheep virtual bank-update policy.
constexpr size_t bank_size = 8192;
constexpr size_t banks_size = 2 * bank_size;
enum class Result { ok, size, invalid_bank, range, metadata, generation_wrap };
struct Selection { unsigned bank; uint32_t generation; };
struct Candidate {
    Bytes banks;
    Selection selected;
    bool changed;
};
// Exact classic-v02.28 outer validity and unsigned A-on-tie selection, requiring
// a nonzero selected generation. No partition-chain validation or invalid repair.
Result select(const Bytes &banks, Selection &out);
// NewSheep virtual firmware transaction policy, not historical Apple firmware.
// Each call overlays one logical OF write, maintains metadata, and replaces only
// the inactive bank. No default construction, native commands or persistence.
// Refusals preserve out; identical/empty patches do not advance generation.
Result build(const Bytes &banks, uint32_t offset, const Bytes &patch, Candidate &out);
}
#endif
