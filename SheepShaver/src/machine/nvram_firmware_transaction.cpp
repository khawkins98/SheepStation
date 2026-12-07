#include "nvram_firmware_transaction.h"
#include <algorithm>
#include <limits>
#include <utility>

namespace ns_nvram_firmware_txn {
namespace {
uint32_t be32(const Bytes &b, size_t p) {
    return uint32_t(b[p]) << 24 | uint32_t(b[p+1]) << 16 | uint32_t(b[p+2]) << 8 | b[p+3];
}
void put32(Bytes &b, size_t p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) b[p+i] = uint8_t(n >> (24-8*i));
}
uint8_t checksum(const Bytes &b, size_t p) {
    unsigned sum = 0;
    for (size_t i = 0; i < 16; ++i) {
        if (i == 1) continue;
        sum += b[p+i];
        sum = (sum & 255) + (sum >> 8);
    }
    return uint8_t(sum);
}
uint32_t adler(const Bytes &b, size_t p) {
    uint32_t low = 1, high = 0;
    for (size_t i = 20; i < bank_size; ++i) {
        low = (low + b[p+i]) % 65521;
        high = (high + low) % 65521;
    }
    return high << 16 | low;
}
uint32_t generation(const Bytes &b, size_t p) {
    if (b[p] != 0x5a || b[p+1] != checksum(b,p) || be32(b,p+16) != adler(b,p)) return 0;
    return be32(b,p+20);
}
}
Result select(const Bytes &banks, Selection &out) {
    if (banks.size() != banks_size) return Result::size;
    const uint32_t a = generation(banks,0), b = generation(banks,bank_size);
    if (!a && !b) return Result::invalid_bank;
    out = b > a ? Selection{1,b} : Selection{0,a};
    return Result::ok;
}
Result build(const Bytes &banks, uint32_t offset, const Bytes &patch, Candidate &out) {
    Selection current;
    Result result = select(banks,current);
    if (result != Result::ok) return result;
    if (offset > bank_size || patch.size() > bank_size-offset) return Result::range;
    const size_t base = current.bank * bank_size;
    // Metadata may be included unchanged in a whole-bank write, but only the
    // firmware producer owns changes to it. Never silently discard guest bytes.
    for (size_t i = 0; i < patch.size() && offset+i < 32; ++i)
        if (patch[i] != banks[base+offset+i]) return Result::metadata;
    if (std::equal(patch.begin(),patch.end(),banks.begin()+base+offset)) {
        out = Candidate{banks,current,false};
        return Result::ok;
    }
    if (current.generation == std::numeric_limits<uint32_t>::max()) return Result::generation_wrap;
    Candidate candidate{banks,{1-current.bank,current.generation+1},true};
    const size_t next = candidate.selected.bank * bank_size;
    std::copy(banks.begin()+base,banks.begin()+base+bank_size,candidate.banks.begin()+next);
    std::copy(patch.begin(),patch.end(),candidate.banks.begin()+next+offset);
    put32(candidate.banks,next+20,candidate.selected.generation);
    candidate.banks[next+1] = checksum(candidate.banks,next);
    put32(candidate.banks,next+16,adler(candidate.banks,next));
    // Inner partitions may be between two guest-authored header writes. Their
    // completion belongs to the guest, not this outer-bank transaction producer.
    out = std::move(candidate);
    return Result::ok;
}
}
