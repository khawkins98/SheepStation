#include "nvram_micron_flash.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using Flash = ns_nvram::MicronFlash;
using Result = Flash::Result;
using Completion = Flash::Completion;
static unsigned checks;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                              \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

static Flash::Image pattern() {
    Flash::Image b(Flash::capacity);
    for (size_t i = 0; i < b.size(); ++i)
        b[i] = uint8_t((i * 37) ^ (i >> 8) ^ (i >> 16));
    return b;
}
static uint8_t read(Flash &f, uint32_t a) {
    uint8_t v = 0x35;
    CHECK(f.read(a, v) == Result::ok);
    return v;
}
static void write(Flash &f, uint32_t a, uint8_t v) { CHECK(f.write(a, v) == Result::ok); }
static Flash::Operation pending(Flash &f) {
    Flash::Operation op{};
    CHECK(f.pending(op));
    return op;
}
static void finish(Flash &f) {
    auto op = pending(f);
    Flash::Image candidate;
    CHECK(f.prepare(op.token, candidate) == Result::ok);
    CHECK(candidate.size() == Flash::capacity);
    CHECK(f.complete(op.token, Completion::durable) == Result::ok);
    CHECK(f.completed_image() == candidate);
    CHECK(f.complete(op.token, Completion::durable) == Result::stale);
}
static void geometry_and_array() {
    auto b = pattern();
    Flash f(b);
    bool threw = false;
    try {
        Flash bad(Flash::Image(8192));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    CHECK(threw);
    const uint32_t starts[] = {0,       0x4000,  0x6000,  0x8000,  0x20000, 0x40000,
                               0x60000, 0x80000, 0xa0000, 0xc0000, 0xe0000, 0x100000};
    for (unsigned i = 0; i < 11; ++i) {
        for (uint32_t a : {starts[i], starts[i + 1] - 1}) {
            Flash::Block block{};
            CHECK(Flash::block_at(a, block));
            CHECK(block.start == starts[i] && block.size == starts[i + 1] - starts[i]);
            CHECK(read(f, a) == b[a]);
        }
    }
    Flash::Block sentinel{123, 456};
    CHECK(!Flash::block_at(0x100000, sentinel));
    CHECK(!Flash::block_at(0xffffffff, sentinel));
    CHECK(sentinel.start == 123 && sentinel.size == 456);
    uint8_t out = 0x77;
    CHECK(f.read(Flash::capacity, out) == Result::range && out == 0x77);
    CHECK(f.write(0xffffffff, 0xff) == Result::range);
    CHECK(f.write(0, 0x00) == Result::unsupported);
    CHECK(f.completed_image() == b);
    write(f, 0x80000, 0x90);
    for (uint32_t a : {0u, 1u, 0x4000u, 0x6001u, 0xffffeu, 0xfffffu})
        CHECK(read(f, a) == ((a & 1) ? 0x99 : 0x89));
    write(f, 0x6000, 0xff);
    CHECK(read(f, 0x4007) == b[0x4007]);
    // Exercise each actual erase region, including the 96 KiB region. Compare
    // every byte to an independently constructed oracle, not block_at().
    f.set_pins(true, true);
    for (unsigned i = 0; i < 11; ++i) {
        Flash test(b);
        test.set_pins(true, true);
        write(test, 7, 0x20); // setup address does not select the block
        write(test, starts[i + 1] - 1, 0xd0);
        auto op = pending(test);
        CHECK(op.kind == Flash::Kind::erase && op.start == starts[i]);
        CHECK(op.size == starts[i + 1] - starts[i]);
        Flash::Image expected = b;
        std::fill(expected.begin() + starts[i], expected.begin() + starts[i + 1], 0xff);
        CHECK(test.completed_image() == b);
        finish(test);
        CHECK(test.completed_image() == expected);
    }
}
static void cross_bank_and_completion() {
    auto b = pattern();
    Flash f(b);
    write(f, 0x6000, 0x20);
    write(f, 0x6000, 0xd0);
    auto erase = pending(f);
    CHECK(read(f, 0x4000) == 0 && read(f, 0x6000) == 0);
    CHECK(f.write(0x4000, 0xff) == Result::busy);
    CHECK(f.write(0x4000, 0x50) == Result::busy);
    CHECK(f.completed_image() == b);
    Flash::Image untouched{1, 2, 3};
    CHECK(f.prepare(erase.token + 1, untouched) == Result::stale);
    CHECK(untouched == Flash::Image({1, 2, 3}));
    CHECK(f.complete(erase.token + 1, Completion::durable) == Result::stale);
    finish(f);
    CHECK(read(f, 0x4000) == 0x80);
    write(f, 0x4000, 0xff);
    CHECK(read(f, 0x6000) == 0xff && read(f, 0x7fff) == 0xff);
    CHECK(std::equal(b.begin() + 0x4000, b.begin() + 0x6000, f.completed_image().begin() + 0x4000));
    write(f, 0x4000, 0x40);
    write(f, 0x6123, 0xa6);
    auto program = pending(f);
    CHECK(program.token != erase.token && program.kind == Flash::Kind::program);
    CHECK(program.start == 0x6123 && program.size == 1);
    CHECK(f.write(0x4000, 0xb0) == Result::busy); // no program suspend
    CHECK(read(f, 0x4000) == 0);
    finish(f);
    write(f, 0x4000, 0xff);
    CHECK(read(f, 0x6123) == 0xa6);
    write(f, 0, 0x10);      // alternate program setup, address ignored
    write(f, 0x6123, 0xe7); // asks for forbidden 0->1 bits
    finish(f);
    CHECK(read(f, 0x4000) == 0x90);
    write(f, 0x4000, 0xff);
    CHECK(read(f, 0x6123) == uint8_t(0xa6 & 0xe7));
    write(f, 0x6000, 0x70);
    CHECK(read(f, 0x4000) == 0x90); // FF did not clear error
    write(f, 0, 0x50);
    CHECK(read(f, 0x4000) == 0x80);
    auto before = f.completed_image();
    write(f, 0, 0x40);
    write(f, 0x6123, 0xff); // null WRITE, not programming one's back
    Flash::Operation none{};
    CHECK(!f.pending(none) && f.completed_image() == before);
}
static void errors_and_protection() {
    Flash f(pattern());
    auto before = f.completed_image();
    Flash::Operation op{};
    write(f, 0, 0x40);
    uint8_t unchanged = 7;
    CHECK(f.read(0, unchanged) == Result::unsupported && unchanged == 7);
    CHECK(f.write(Flash::capacity, 0) == Result::range);
    write(f, 0, 0); // protected boot program
    CHECK(!f.pending(op) && read(f, 0) == 0x90 && f.completed_image() == before);
    write(f, 0, 0x50);
    write(f, 0, 0x20);
    write(f, 0x3fff, 0xd0);
    CHECK(!f.pending(op) && read(f, 0) == 0xa0);
    f.reset_pin();
    write(f, 0, 0x20);
    write(f, 0x6000, 0xff); // bad erase-confirm, not array reset
    CHECK(read(f, 0) == 0xb0 && !f.pending(op));
    write(f, 0, 0x50);
    f.set_pins(false, true);
    write(f, 0, 0x40);
    write(f, 0x6000, 0);
    CHECK(read(f, 0) == 0x98 && !f.pending(op));
    f.set_pins(true, true);
    write(f, 0, 0x40);
    write(f, 0x6000, 0);
    CHECK(!f.pending(op)); // restored VPP does not clear latched error
    write(f, 0, 0x50);
    write(f, 0, 0x40);
    write(f, 0x6000, 0);
    auto writeop = pending(f);
    Flash::Image prepared;
    CHECK(f.prepare(writeop.token, prepared) == Result::ok);
    CHECK(f.complete(writeop.token, Completion::failed) == Result::ok);
    CHECK(read(f, 0) == 0x90 && f.completed_image() == before);
    write(f, 0, 0x20);
    write(f, 0x6000, 0xd0);
    auto erase = pending(f);
    CHECK(f.prepare(erase.token, prepared) == Result::ok);
    CHECK(f.complete(erase.token, Completion::failed) == Result::ok);
    CHECK(read(f, 0) == 0xb0 && f.completed_image() == before);
    f.reset_pin();
    write(f, 0, 0x70);
    CHECK(read(f, 0) == 0x80);
    f.set_pins(true, true);
    write(f, 0, 0x40);
    write(f, 0, 0);
    finish(f);
    CHECK(f.completed_image()[0] == 0);
}
static void suspend_reset_and_recovery() {
    auto b = pattern();
    Flash f(b);
    write(f, 0x6000, 0x20);
    write(f, 0x6000, 0xd0);
    auto erase = pending(f);
    write(f, 0x4000, 0xb0);
    CHECK(read(f, 0x4000) == 0xc0 && read(f, 0x6000) == 0xc0);
    Flash::Image candidate{3};
    CHECK(f.prepare(erase.token, candidate) == Result::suspended);
    CHECK(candidate == Flash::Image{3});
    CHECK(f.complete(erase.token, Completion::durable) == Result::suspended);
    write(f, 0x4000, 0xff);
    CHECK(read(f, 0x4000) == b[0x4000]);
    uint8_t v = 9;
    CHECK(f.read(0x6000, v) == Result::suspended && v == 9);
    CHECK(f.write(0x4000, 0x40) == Result::unsupported);
    CHECK(f.write(0x4000, 0x50) == Result::unsupported);
    write(f, 0, 0x70);
    CHECK(read(f, 0) == 0xc0);
    write(f, 0, 0xd0);
    CHECK(read(f, 0) == 0);
    CHECK(pending(f).token == erase.token);
    finish(f);
    for (bool do_erase : {false, true}) {
        Flash test(b);
        write(test, 0x6000, do_erase ? 0x20 : 0x40);
        write(test, 0x6000, do_erase ? 0xd0 : 0);
        auto op = pending(test);
        test.reset_pin();
        CHECK(test.recovery_required());
        CHECK(test.read(0, v) == Result::recovery_required);
        CHECK(test.write(0, 0xff) == Result::recovery_required);
        CHECK(test.complete(op.token, Completion::durable) == Result::recovery_required);
        CHECK(test.completed_image() == b); // retained last-completed evidence only
        CHECK(test.recover(Flash::Image(2)) == Result::range);
        auto recovered = b;
        recovered[0x6000] ^= 0x63; // external authoritative fixture, not model corruption
        CHECK(test.recover(recovered) == Result::ok);
        CHECK(read(test, 0x6000) == recovered[0x6000]);
        CHECK(test.complete(op.token, Completion::durable) == Result::stale);
        write(test, 0, 0x40);
        write(test, 0x6000, 0);
        CHECK(pending(test).token != op.token);
        CHECK(test.complete(op.token, Completion::durable) == Result::stale);
    }
    Flash test(b);
    CHECK(test.recover(b) == Result::unsupported);
    write(test, 0, 0x40);
    write(test, 0x6000, 0);
    auto op = pending(test);
    CHECK(test.recover(b) == Result::busy);
    Flash::Image prepared;
    CHECK(test.prepare(op.token, prepared) == Result::ok);
    CHECK(test.complete(op.token, Completion::indeterminate) == Result::recovery_required);
    CHECK(test.recovery_required() && test.completed_image() == b);
    CHECK(test.recover(b) == Result::ok);
    CHECK(read(test, 0x6000) == b[0x6000]);
}
static void execution_suspend_race() {
    Flash f(pattern());
    write(f, 0, 0x20);
    write(f, 0x6000, 0xd0);
    auto op = pending(f);
    CHECK(f.complete(op.token, Completion::durable) == Result::unsupported);
    Flash::Image replacement;
    CHECK(f.prepare(op.token, replacement) == Result::ok);
    Flash::Image sentinel{4};
    CHECK(f.prepare(op.token, sentinel) == Result::busy && sentinel == Flash::Image{4});
    write(f, 0x4000, 0xb0); // executor already owns publication; completion wins
    CHECK(read(f, 0x4000) == 0);
    CHECK(f.write(0x4000, 0xff) == Result::busy);
    CHECK(f.complete(op.token, Completion::durable) == Result::ok);
    CHECK(read(f, 0x4000) == 0x80);
    CHECK(f.completed_image() == replacement);
    // Reset with a prepared operation requires fencing and an authoritative
    // reload. A late acknowledgment cannot modify the recovered/new operation.
    write(f, 0, 0x40);
    write(f, 0x6000, 0x42);
    op = pending(f);
    CHECK(f.prepare(op.token, replacement) == Result::ok);
    f.reset_pin();
    CHECK(f.recovery_required());
    CHECK(f.recover(replacement) == Result::ok); // test owner's explicit reload
    write(f, 0, 0x40);
    write(f, 0x6000, 0);
    CHECK(f.complete(op.token, Completion::durable) == Result::stale);
    CHECK(f.completed_image() == replacement);
    // Reset a suspended erase is also indeterminate, not successful cancellation.
    Flash suspended(pattern());
    write(suspended, 0, 0x20);
    write(suspended, 0x6000, 0xd0);
    write(suspended, 0, 0xb0);
    suspended.reset_pin();
    CHECK(suspended.recovery_required());
}
int main() {
    geometry_and_array();
    cross_bank_and_completion();
    errors_and_protection();
    suspend_reset_and_recovery();
    execution_suspend_race();
    std::printf("PASS Micron selected virtual chip: %u checks; no CPU mapping/durability claim\n",
                checks);
}
