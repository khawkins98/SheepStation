// Independent synthetic executable specification, Part of #2681.
// Tier 2: exact media v02.28 Core99 plugin executable SHA256
// eabb98707a7492002493b498052e492ccbc231428e2adf9a536841669a807e7a.
// Section-relative offsets below refer to the retained independent decode pinned
// in PR #2706 / docs/newworld-boot/CORE99-NVRAM-CONTRACT.md on that PR.
// No ROM bytes or donor implementation are embedded here. This file is linked
// only as a standalone test: it specifies the CLIENT, not flash silicon, MMIO,
// native service installation, bounds ABI, host persistence or factory defaults.
#include "core99_rom_client_test.h"
#include <array>
#include <algorithm>
#include <vector>

namespace {
using namespace ns_core99_rom_test;
unsigned checks = 0;
void check(bool ok, int line) { ++checks; if (!ok) { fprintf(stderr, "line %d check %u failed\n", line, checks); abort(); } }
#define require(expr) check((expr), __LINE__)
// Scripted callback results, NOT an erase/program or power-loss model. Arbitrary
// partial writes witness that the client has no rollback; they assert no chip
// polarity, sector boundary, timing, status scope or interruption contents.
struct Script {
    Banks &banks;
    explicit Script(Banks &b) : banks(b) {}
    int erase_result = 0, program_result = 0;
    size_t erase_prefix = 0, program_prefix = 0;
    std::vector<unsigned> calls;
    int erase(unsigned target) {
        calls.push_back(10+target);
        std::fill_n(banks[target].begin(), erase_prefix, uint8_t(0xe3));
        return erase_result;
    }
    int program(unsigned target, const Bank &shadow) {
        calls.push_back(20+target);
        std::copy_n(shadow.begin(), program_result ? program_prefix : shadow.size(), banks[target].begin());
        return program_result;
    }
};
// Separate wide/weighted oracle: unlike the implementation, no running high
// sum or chunking. Fixed vectors below also avoid self-confirming generation.
uint32_t reference_adler(const uint8_t *p, size_t n) {
    uint64_t low = 1, high = n;
    for (size_t i = 0; i != n; ++i) { low += p[i]; high += uint64_t(n-i)*p[i]; }
    return uint32_t(high % 65521) << 16 | uint32_t(low % 65521);
}
void checksums() {
    Bank b = {};
    require(header(b) == 0);
    b[0] = 255; require(header(b) == 255);
    b[15] = 1; require(header(b) == 1); // final carry, not plain byte sum 0
    b.fill(255); require(header(b) == 255);
    b[1] = 37; require(header(b) == 255); // checksum byte excluded
    for (unsigned salt = 0; salt != 32; ++salt) {
        b = synthetic(0x12345678, salt);
        unsigned sum = 0;
        for (size_t i = 0; i != 16; ++i) if (i != 1) sum += b[i];
        require(header(b) == (sum ? 1+(sum-1)%255 : 0));
        for (size_t n : {size_t(0), size_t(1), size_t(4999), size_t(5000), size_t(5001), size_t(8172)})
            require(adler(b.data(), n) == reference_adler(b.data(), n));
    }
    std::vector<size_t> trace;
    b.fill(255);
    require(adler(b.data()+20, 8172, &trace) == 0x0c8dcde6u);
    require(trace == std::vector<size_t>({5000,3172}));
    require(adler(reinterpret_cast<const uint8_t *>("Wikipedia"), 9) == 0x11e60398);
    b = synthetic(0x12345678, 7);
    require(validate(b) == 0x12345678 && b[20] == 0x12 && b[23] == 0x78);
    // Every header byte, Adler byte, generation byte and tail is checked.
    for (size_t i = 0; i != 25; ++i) {
        Bank corrupt = b; corrupt[i] ^= 1; require(validate(corrupt) == 0);
    }
    Bank tail = b; tail[8191] ^= 1; require(validate(tail) == 0);
    Bank h = b; h[2] ^= 1;
    require(adler(h) == adler(b)); // header excluded from Adler
    h[1] = header(h); require(validate(h) == 0x12345678); // no length parser
    h = b; h[16] ^= 1; require(adler(h) == adler(b)); // stored Adler excluded
}
void selection() {
    for (auto gens : {std::array<uint32_t,2>{{4,9}}, {{9,4}}, {{9,9}},
                     {{0x80000000u,0x7fffffffu}}, {{0,0xffffffffu}}, {{0xffffffffu,0}}}) {
        Banks b = {{synthetic(gens[0],1),synthetic(gens[1],2)}};
        Client c(b); unsigned expected = gens[1] > gens[0] ? 1 : 0;
        require(c.current == expected && c.next == 1-expected);
        require(c.shadow == b[expected] && c.generation == gens[expected]);
    }
    for (unsigned invalid = 0; invalid != 4; ++invalid) {
        Banks b = {{synthetic(7,3),synthetic(8,4)}};
        if (invalid & 1) b[0][0] = 0;
        if (invalid & 2) b[1][1] ^= 3;
        Client c(b);
        unsigned expected = invalid == 0 || invalid == 1 ? 1 : 0;
        require(c.current == expected && c.shadow == b[expected]);
    }
    Banks b = {{synthetic(5,5),synthetic(0,6)}};
    b[0][0] = 0;
    Client c(b); require(c.current == 0 && c.shadow == b[0] && c.generation == 0);
    std::swap(b[0], b[1]); Client d(b);
    require(d.current == 0 && d.shadow == b[0] && validate(b[0]) == 0);
}
void flushes() {
    // Both bank directions; asymmetric old images must survive byte for byte.
    for (unsigned active = 0; active != 2; ++active) {
        Banks b = {{synthetic(active ? 2:9,1),synthetic(active ? 9:2,2)}};
        const Banks original = b; Client c(b); Script io(b);
        require(c.flush(io) == 0 && io.calls.empty() && b == original);
        c.write(0x182, uint8_t(c.read(0x182)^0x6d));
        require(b == original && c.read(0x182) != b[active][0x182]);
        require(c.flush(io) == 0 && c.current == 1-active && c.next == active);
        require(io.calls == std::vector<unsigned>({10+1-active,20+1-active}));
        require(b[active] == original[active] && b[1-active] == c.shadow);
        require(validate(b[1-active]) == 10 && Client(b).current == 1-active);
        io.calls.clear(); require(c.flush(io) == 0 && io.calls.empty());
    }
    // Header-only edits do not change Adler and therefore cause no I/O.
    Banks b = {{synthetic(31,7),synthetic(9,8)}};
    const Banks before = b; Client h(b); Script io(b);
    h.write(0, 0); h.write(1, 0x82);
    require(h.flush(io) == 0 && io.calls.empty() && b == before && h.generation == 31);
    h.write(0x80, uint8_t(h.read(0x80)^1));
    require(h.flush(io) == 0 && b[1][0] == 0 && b[1][1] == 0x82);
    require(validate(b[1]) == 0); // flush must not synthesize a valid header
    // Collision control: equal Adler does not establish identical payload.
    b = before; Client collision(b);
    collision.shadow[100] = 40; collision.shadow[101] = 60; collision.shadow[102] = 80;
    put32(collision.shadow,16,adler(collision.shadow));
    collision.write(100,41); collision.write(101,58); collision.write(102,81);
    Script skip(b); require(collision.flush(skip) == 0 && skip.calls.empty() && b == before);
    b = {{synthetic(0xffffffffu,9),synthetic(8,10)}};
    const Bank older = b[0]; Client wrap(b); Script success(b);
    wrap.write(8000,uint8_t(wrap.read(8000)^0x42));
    require(wrap.flush(success) == 0 && wrap.generation == 0 && wrap.current == 1);
    require(b[0] == older && be32(b[1],20) == 0 && be32(b[1],16) == adler(b[1]));
    require(Client(b).current == 0); // unsigned ordering, no invented wrap repair
}
void failures() {
    for (unsigned active = 0; active != 2; ++active)
    for (bool erase_failure : {false,true})
    for (int failure : {-0x96f, -0x25c, -0x54})
    for (size_t prefix : {size_t(0),size_t(1),size_t(4097),size_t(8192)}) {
        Banks b = {{synthetic(active ? 3:20,11),synthetic(active ? 20:3,12)}};
        const Banks old = b; Client c(b); Script io(b);
        c.write(7001,uint8_t(c.read(7001)^0xa7));
        if (erase_failure) { io.erase_result = failure; io.erase_prefix = prefix; }
        else { io.program_result = failure; io.erase_prefix = 8192; io.program_prefix = prefix; }
        require(c.flush(io) == failure);
        require(c.current == active && c.next == 1-active && b[active] == old[active]);
        require(c.generation == 21 && be32(c.shadow,20) == 21 && be32(c.shadow,16) == adler(c.shadow));
        require(io.calls == (erase_failure ? std::vector<unsigned>({10+1-active}) :
                                           std::vector<unsigned>({10+1-active,20+1-active})));
        if (erase_failure) {
            Bank expected = old[1-active]; std::fill_n(expected.begin(),prefix,uint8_t(0xe3));
            require(b[1-active] == expected);
        } else {
            Bank expected; expected.fill(0xe3); std::copy_n(c.shadow.begin(),prefix,expected.begin());
            require(b[1-active] == expected);
        }
        Banks after = b; io.calls.clear();
        require(c.flush(io) == 0 && io.calls.empty() && b == after && c.current == active);
    }
}
}
int main() {
    checksums(); selection(); flushes(); failures();
    printf("Core99 ROM client algorithm: %u checks PASS (synthetic; no device/persistence claim)\n", checks);
}
