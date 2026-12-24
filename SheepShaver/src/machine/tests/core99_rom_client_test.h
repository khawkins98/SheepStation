// Test-only reusable exact-v02.28 client specification; never production-linked.
// Original derivation/pins: CORE99-ROM-ALGORITHM.md, executable SHA256
// eabb98707a7492002493b498052e492ccbc231428e2adf9a536841669a807e7a.
// This is a client algorithm, not ROM execution, factory data or native ABI.
#ifndef NS_CORE99_ROM_CLIENT_TEST_H
#define NS_CORE99_ROM_CLIENT_TEST_H
#include <array>
#include <algorithm>
#include <vector>
#include <cstdint>
namespace ns_core99_rom_test {
using Bank = std::array<uint8_t, 8192>;
using Banks = std::array<Bank, 2>;
inline uint32_t be32(const Bank &b, size_t p) {
    return uint32_t(b[p]) << 24 | uint32_t(b[p+1]) << 16 |
           uint32_t(b[p+2]) << 8 | b[p+3];
}
inline void put32(Bank &b, size_t p, uint32_t v) {
    for (unsigned i = 0; i != 4; ++i) b[p+i] = uint8_t(v >> (24-8*i));
}
// R2 +10..58: fold EACH byte's carry, including the last byte's carry.
// A wrapping uint8_t sum loses information; a final fold alone must preserve
// the all-ones representation rather than treating 255 as zero modulo 255.
inline uint8_t header(const Bank &b) {
    unsigned sum = 0;
    for (size_t i = 0; i != 16; ++i) {
        unsigned next = sum + (i == 1 ? 0 : b[i]);
        sum = (next & 255) + (next >> 8);
    }
    return uint8_t(sum);
}
// R2 +5c..1f0, callers +264..288/+708..720: Adler seed 1, max
// chunk 5000, domain [0x14,0x2000). Trace records reduction boundaries so a
// correct final value alone cannot hide a widened uint32_t overflow window.
inline uint32_t adler(const uint8_t *data, size_t n, std::vector<size_t> *trace = nullptr) {
    uint32_t low = 1, high = 0;
    while (n) {
        size_t chunk = std::min(n, size_t(5000));
        if (trace) trace->push_back(chunk);
        for (size_t i = 0; i != chunk; ++i) { low += *data++; high += low; }
        low %= 65521; high %= 65521; n -= chunk;
    }
    return high << 16 | low;
}
inline uint32_t adler(const Bank &b) { return adler(b.data()+0x14, b.size()-0x14); }
// R2 +1f4..2b4 returns zero for failure AND a valid zero-generation bank.
// Do not add a validity flag to selection or infer partition validity here.
inline uint32_t validate(const Bank &b) {
    if (b[0] != 0x5a || b[1] != header(b) || be32(b, 0x10) != adler(b)) return 0;
    return be32(b, 0x14);
}
struct Client {
    Bank shadow;
    unsigned current, next;
    uint32_t generation;
    explicit Client(const Banks &b) {
        uint32_t a = validate(b[0]), other = validate(b[1]);
        current = other > a ? 1 : 0; next = 1-current;
        generation = current ? other : a;
        shadow = b[current]; // R2 +338..368 copies even both-invalid data.
    }
    uint8_t read(size_t offset) const { return shadow.at(offset); }
    void write(size_t offset, uint8_t value) { shadow.at(offset) = value; }
    template<class IO> int flush(IO &io) {
        if (be32(shadow, 0x10) == adler(shadow)) return 0;
        // R2 +730..754 mutates shadow/tracked generation BEFORE callbacks.
        // Failure does not roll back, and retry can skip; success here is only
        // the ROM client's return, never proof of durable or physical commit.
        put32(shadow, 0x14, ++generation);
        put32(shadow, 0x10, adler(shadow));
        int result = io.erase(next);
        if (result) return result;
        result = io.program(next, shadow);
        if (result) return result;
        std::swap(current, next);
        return 0;
    }
};
// Construct only synthetic test images; never exposed to a guest or P1 store.
// Intentionally meaningless length/name fields prove validation does not parse.
inline Bank synthetic(uint32_t gen, unsigned salt) {
    Bank b;
    for (size_t i = 0; i != b.size(); ++i)
        b[i] = uint8_t((i*73 + (i>>3)*19 + salt*41) ^ (i>>7));
    b[0] = 0x5a; b[1] = 0; b[1] = header(b);
    put32(b, 0x14, gen); put32(b, 0x10, adler(b));
    return b;
}
} // namespace ns_core99_rom_test
#endif
