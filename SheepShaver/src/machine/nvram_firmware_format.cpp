#include "nvram_firmware_format.h"
#include <algorithm>
#include <cstring>

namespace ns_nvram_firmware {
namespace {
void put32(Bytes &b, size_t p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i)
        b[p + i] = uint8_t(n >> (24 - 8 * i));
}
void partition(Bytes &b, size_t start, uint8_t signature, size_t size, const char *name) {
    b[start] = signature;
    b[start + 2] = uint8_t((size / 16) >> 8);
    b[start + 3] = uint8_t(size / 16);
    std::memcpy(&b[start + 4], name, std::strlen(name));
    // CHRP end-around carry, excluding checksum byte. The final carry matters;
    // losing it can make a bank invisible to the exact v02.28 client.
    unsigned sum = 0;
    for (size_t i = 0; i < 16; ++i) {
        if (i == 1) continue;
        sum += b[start + i];
        sum = (sum & 255) + (sum >> 8);
    }
    b[start + 1] = uint8_t(sum);
}
}
FormatResult format_new_device(CreationContext authority, uint32_t version,
                               const Bytes &erased, Bytes &out) {
    if (authority != CreationContext::new_device)
        return FormatResult::authority;
    if (version != newsheep_format_v1)
        return FormatResult::version;
    if (erased.size() != image_bytes)
        return FormatResult::size;
    if (!std::all_of(erased.begin(), erased.end(), [](uint8_t b) { return b == 0xff; }))
        return FormatResult::not_erased;
    Bytes next(image_bytes, 0xff);
    std::fill(next.begin(), next.begin() + bank_bytes, 0);
    // Explicit NewSheep virtual policy, not a recovered Apple factory image.
    // A short metadata partition lets Trampoline reach common/free. The guest
    // remains the author of APL,MacOS75 and all of its preference payload.
    partition(next, 0, 0x5a, 0x20, "NewSheep");
    partition(next, 0x20, 0x70, 0xc10, "common");
    partition(next, 0xc30, 0x7f, 0x13d0, "free");
    put32(next, 20, 1);
    // Core99 Adler domain starts at generation, not at the CHRP header. Seed1
    // and per-byte reduction match the admitted modulo result without overflow.
    uint32_t low = 1, high = 0;
    for (size_t i = 20; i < bank_bytes; ++i) {
        low = (low + next[i]) % 65521;
        high = (high + low) % 65521;
    }
    put32(next, 16, (high << 16) | low);
    out.swap(next);
    return FormatResult::ok;
}
}
