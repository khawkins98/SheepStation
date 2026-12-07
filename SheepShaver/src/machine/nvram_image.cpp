#include "nvram_store.h"
#include <algorithm>
#include "rom_identity_digest.hpp"
#include <cstring>
#include <limits>
namespace ns_nvram {
namespace {
const size_t header = 128;
void put(Bytes &b, size_t p, uint64_t v, unsigned n) {
    while (n) {
        b[p + --n] = uint8_t(v);
        v >>= 8;
    }
}
uint64_t get(const Bytes &b, size_t p, unsigned n) {
    uint64_t v = 0;
    while (n--)
        v = (v << 8) | b[p++];
    return v;
}
bool identity_valid(const std::string &s) {
    if (s.empty() || s.size() > 32)
        return false;
    for (unsigned char c : s)
        if (c < 33 || c > 126)
            return false;
    return true;
}
void digest(Bytes b, char out[65]) {
    // Hash the fixed-endian envelope with its digest field zeroed, not a C++
    // struct. Padding and host ABI therefore cannot silently change the format.
    std::fill(b.begin() + 64, b.begin() + 128, 0);
    rom_identity_sha256_hex(b.data(), b.size(), out);
}
} // namespace
Error encode_for_layout(const Snapshot &s, Layout layout, Bytes &out) {
    if (layout != Layout::synthetic && layout != Layout::core99_parameter_banks)
        return Error::layout;
    if (layout == Layout::core99_parameter_banks && s.payload.size() != parameter_payload_bytes)
        return Error::invalid;
    if (!identity_valid(s.identity) || !s.generation || s.payload.size() > max_payload)
        return Error::invalid;
    Bytes b(header + s.payload.size(), 0);
    memcpy(b.data(), "NSNVRAM1", 8);
    put(b, 8, 1, 4);
    put(b, 12, header, 4);
    put(b, 16, uint32_t(layout), 4);
    put(b, 20, s.payload.size(), 4);
    put(b, 24, s.generation, 8);
    memcpy(b.data() + 32, s.identity.data(), s.identity.size());
    std::copy(s.payload.begin(), s.payload.end(), b.begin() + header);
    char hash[65];
    digest(b, hash);
    memcpy(b.data() + 64, hash, 64);
    out.swap(b);
    return Error::ok;
}
Error decode_for_layout(const Bytes &b, const std::string &identity, Layout layout, Snapshot &out) {
    if (layout != Layout::synthetic && layout != Layout::core99_parameter_banks)
        return Error::layout;
    if (!identity_valid(identity) || b.size() < header || b.size() > header + max_payload)
        return Error::invalid;
    if (memcmp(b.data(), "NSNVRAM1", 8))
        return Error::invalid;
    if (get(b, 8, 4) != 1)
        return Error::version;
    if (get(b, 12, 4) != header || get(b, 20, 4) != b.size() - header || !get(b, 24, 8))
        return Error::invalid;
    if (get(b, 16, 4) != uint32_t(layout))
        return Error::layout;
    if (layout == Layout::core99_parameter_banks && b.size() != header + parameter_payload_bytes)
        return Error::invalid;
    char expected[32] = {};
    memcpy(expected, identity.data(), identity.size());
    if (memcmp(expected, b.data() + 32, 32))
        return Error::identity;
    char hash[65];
    digest(b, hash);
    if (memcmp(hash, b.data() + 64, 64))
        return Error::invalid;
    Snapshot s{identity, get(b, 24, 8), Bytes(b.begin() + header, b.end())};
    out = std::move(s);
    return Error::ok;
}
Error encode(const Snapshot &s, Bytes &out) {
    return encode_for_layout(s, Layout::synthetic, out);
}
Error decode(const Bytes &b, const std::string &identity, Snapshot &out) {
    return decode_for_layout(b, identity, Layout::synthetic, out);
}
} // namespace ns_nvram
