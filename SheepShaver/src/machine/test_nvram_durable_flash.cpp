#include "nvram_durable_flash.h"
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <sys/wait.h>
#include <fstream>
#include <thread>
#include <unistd.h>
using namespace ns_nvram;
using R = MicronFlash::Result;
static unsigned checks;
#define CHECK(x) do { ++checks; assert(x); } while (0)
static std::string directory() {
    char path[] = "/tmp/ns-nvram-durable-XXXXXX";
    char *result = mkdtemp(path);
    assert(result);
    return result;
}
static Bytes file(const std::string &path) {
    std::ifstream input(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(input), {});
}
struct FaultState {
    const char *stage = "";
    unsigned skip = 0;
    bool block = false, crash = false;
    std::atomic<bool> entered{false}, release{false};
};
static int fault(const char *stage, void *ptr) {
    auto &state = *static_cast<FaultState *>(ptr);
    if (strcmp(stage, state.stage))
        return 0;
    if (state.skip) {
        --state.skip;
        return 0;
    }
    if (state.crash)
        _exit(77);
    if (state.block) {
        state.entered = true;
        while (!state.release.load())
            std::this_thread::yield();
        return 0;
    }
    state.stage = "";
    return EIO;
}
static void program(DurableFlash &flash, uint32_t offset, uint8_t value) {
    CHECK(flash.write(0x4000, 0xff) == R::ok);
    CHECK(flash.write(offset, 0x40) == R::ok);
    CHECK(flash.write(offset, value) == R::ok);
}
int main() {
    Bytes banks(parameter_bytes, 0xff);
    banks[0] = 0x2a;
    banks[0x182] = 0; // opaque intentional-zero settings are never repaired.
    Bytes bound(context_digest_bytes, 'a');
    bound.insert(bound.end(), banks.begin(), banks.end());
    Snapshot sample{"vm", 9, bound}, decoded;
    Bytes encoded;
    CHECK(encode_for_layout(sample, Layout::core99_parameter_banks, encoded) == Error::ok);
    CHECK(decode(encoded, "vm", decoded) == Error::layout);
    CHECK(decode_for_layout(encoded, "vm", Layout::core99_parameter_banks, decoded) == Error::ok);
    CHECK(decoded.payload == bound && decoded.generation == 9);
    sample.payload.pop_back();
    CHECK(encode_for_layout(sample, Layout::core99_parameter_banks, encoded) == Error::invalid);
    CHECK(decode_for_layout(encoded, "wrong", Layout::core99_parameter_banks, decoded) == Error::identity);
    CHECK(decode_for_layout(encoded, "vm", static_cast<Layout>(77), decoded) == Error::layout);

    MicronFlash::Image context(MicronFlash::capacity, 0x6d);
    const auto path = directory();
    FaultState failure;
    DurableFlash flash, competing;
    CHECK(flash.open_owned(path, "vm", context, fault, &failure) == Error::missing);
    CHECK(competing.open_owned(path, "vm", context) == Error::busy);
    uint8_t value = 0x83;
    CHECK(flash.read(0x4000, value) == R::recovery_required && value == 0x83);
    CHECK(file(path + "/state.v1").empty());
    CHECK(flash.initialize(Bytes(3)) == Error::invalid);
    CHECK(flash.initialize(banks) == Error::ok);
    CHECK(flash.initialize(banks) == Error::conflict);
    const Bytes initial_file = file(path + "/state.v1");
    CHECK(flash.read(0x4182, value) == R::ok && value == 0);
    CHECK(flash.write(0x3fff, 0x20) == R::range);
    CHECK(flash.write(0x8000, 0xd0) == R::range);
    DurableFlash::Ticket ticket;
    CHECK(flash.prepare(ticket) == Error::missing);
    program(flash, 0x6182, 0x39);
    CHECK(flash.read(0x4000, value) == R::ok && !(value & 0x80));
    CHECK(flash.prepare(ticket) == Error::ok);
    CHECK(ticket->banks.size() == parameter_bytes && ticket->banks[0x2182] == 0x39);
    for (size_t i = 0; i < banks.size(); ++i)
        CHECK(ticket->banks[i] == (i == 0x2182 ? 0x39 : banks[i]));
    CHECK(file(path + "/state.v1") == initial_file);
    DurableFlash::Ticket duplicate;
    CHECK(flash.prepare(duplicate) == Error::busy);

    // Real executor thread is held inside write; chip reads and FF stay busy.
    failure.stage = "write";
    failure.block = true;
    std::unique_ptr<DurableFlash::Receipt> receipt;
    std::atomic<bool> done{false};
    std::thread executor([&] {
        receipt.reset(new DurableFlash::Receipt(flash.persist(ticket)));
        done = true;
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!failure.entered.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    CHECK(failure.entered.load());
    CHECK(flash.read(0x6000, value) == R::ok && !(value & 0x80));
    CHECK(flash.initialize(banks) == Error::conflict);
    CHECK(flash.write(0x4000, 0xff) == R::busy);
    CHECK(flash.read(0x4000, value) == R::ok && !(value & 0x80));
    failure.release = true;
    while (!done.load()) {
        CHECK(flash.initialize(banks) == Error::conflict);
        CHECK(flash.read(0x4000, value) == R::ok && !(value & 0x80));
    }
    executor.join();
    failure.stage = "";
    failure.block = false;
    CHECK(receipt->error() == Error::ok);
    CHECK(flash.read(0x4000, value) == R::ok && !(value & 0x80));
    auto replay = flash.persist(ticket);
    CHECK(replay.error() == Error::conflict && flash.finish(replay) == Error::conflict);
    CHECK(flash.finish(*receipt) == Error::ok);
    CHECK(flash.finish(*receipt) == Error::conflict);
    CHECK(flash.write(0x4000, 0xff) == R::ok);
    CHECK(flash.read(0x6182, value) == R::ok && value == 0x39);
    CHECK(flash.read(0x4000, value) == R::ok && value == 0x2a);
    CHECK(file(path + "/previous.v1") == initial_file);
    const Bytes committed = file(path + "/state.v1");
    flash.close();
    CHECK(flash.open_owned(path, "vm", context, fault, &failure) == Error::ok);
    CHECK(flash.persist(ticket).error() == Error::conflict);
    CHECK(flash.finish(*receipt) == Error::conflict);
    CHECK(flash.read(0x6182, value) == R::ok && value == 0x39);

    // A known pre-publication failure cannot publish the candidate or success.
    program(flash, 0x6183, 0x72);
    CHECK(flash.prepare(ticket) == Error::ok);
    failure.stage = "write";
    auto failed = flash.persist(ticket);
    CHECK(failed.error() == Error::io && flash.finish(failed) == Error::io);
    CHECK(flash.read(0x4000, value) == R::ok && (value & 0x90) == 0x90);
    CHECK(file(path + "/state.v1") == committed);
    CHECK(flash.write(0x4000, 0xff) == R::ok);
    CHECK(flash.read(0x6183, value) == R::ok && value == 0xff);
    CHECK(flash.write(0x4000, 0x50) == R::ok);

    // Directory-sync failure after current rename is quarantined, never rollback.
    program(flash, 0x6183, 0x72);
    CHECK(flash.prepare(ticket) == Error::ok);
    failure.stage = "directory-sync";
    failure.skip = 1;
    auto uncertain = flash.persist(ticket);
    CHECK(uncertain.error() == Error::indeterminate);
    CHECK(flash.finish(uncertain) == Error::indeterminate);
    CHECK(flash.read(0x4000, value) == R::recovery_required);
    CHECK(flash.write(0x4000, 0x50) == R::recovery_required);
    CHECK(flash.prepare(ticket) == Error::indeterminate);
    flash.close();
    CHECK(flash.open_owned(path, "vm", context) == Error::ok);
    CHECK(flash.read(0x6183, value) == R::ok && value == 0x72);
    flash.close();
    // Death after publication but before model acknowledgment must reopen the
    // actual file, not the old in-memory chip or a manufactured default image.
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        DurableFlash next;
        FaultState crash;
        CHECK(next.open_owned(path, "vm", context, fault, &crash) == Error::ok);
        program(next, 0x6210, 0x51);
        DurableFlash::Ticket work;
        CHECK(next.prepare(work) == Error::ok);
        crash.stage = "directory-sync";
        crash.skip = 1;
        crash.crash = true;
        next.persist(work);
        _exit(1);
    }
    int exit_status;
    CHECK(waitpid(child, &exit_status, 0) == child);
    CHECK(WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 77);
    CHECK(flash.open_owned(path, "vm", context) == Error::ok);
    CHECK(flash.read(0x6210, value) == R::ok && value == 0x51);
    CHECK(flash.read(0x4182, value) == R::ok && value == 0);
    CHECK(flash.write(0x6000, 0x20) == R::ok);
    CHECK(flash.write(0x6000, 0xd0) == R::ok);
    CHECK(flash.prepare(ticket) == Error::ok);
    for (size_t i = 0; i < parameter_bytes; ++i)
        CHECK(ticket->banks[i] == (i >= 0x2000 ? 0xff : banks[i]));
    auto erased = flash.persist(ticket);
    CHECK(erased.error() == Error::ok && flash.finish(erased) == Error::ok);
    CHECK(flash.write(0x4000, 0xff) == R::ok);
    CHECK(flash.read(0x6210, value) == R::ok && value == 0xff);
    CHECK(flash.read(0x4182, value) == R::ok && value == 0);
    flash.close();
    CHECK(flash.open_owned(path, "wrong", context) == Error::identity);
    const Bytes current = file(path + "/state.v1");
    auto changed_context = context;
    changed_context[0x100] ^= 1;
    CHECK(flash.open_owned(path, "vm", changed_context) == Error::identity);
    CHECK(file(path + "/state.v1") == current);
    changed_context = context;
    changed_context[0x4001] ^= 1;
    CHECK(flash.open_owned(path, "vm", changed_context) == Error::ok);
    CHECK(flash.read(0x4000, value) == R::ok && value == 0x2a);
    flash.close();
    Store wrong_layout;
    CHECK(wrong_layout.open_owned(path, "vm") == Error::layout);
    CHECK(file(path + "/state.v1") == current);
    {
        std::ofstream corrupt(path + "/state.v1", std::ios::binary | std::ios::trunc);
        corrupt << "broken";
    }
    CHECK(flash.open_owned(path, "vm", context) == Error::invalid);
    CHECK(file(path + "/state.v1") == Bytes({'b','r','o','k','e','n'}));
    // Explicit creation failures never conjure a chip or silently retry.
    for (bool after_rename : {false, true}) {
        auto fresh = directory();
        FaultState create_failure;
        CHECK(flash.open_owned(fresh, "new-vm", context, fault, &create_failure) == Error::missing);
        create_failure.stage = after_rename ? "directory-sync" : "write";
        CHECK(flash.initialize(banks) == (after_rename ? Error::indeterminate : Error::io));
        CHECK(flash.read(0x4000, value) == R::recovery_required);
        if (after_rename) {
            CHECK(flash.initialize(banks) == Error::indeterminate);
            flash.close();
            CHECK(flash.open_owned(fresh, "new-vm", context) == Error::ok);
            CHECK(flash.initialize(banks) == Error::conflict);
        } else {
            CHECK(flash.initialize(banks) == Error::ok);
        }
        CHECK(flash.read(0x4000, value) == R::ok && value == 0x2a);
        flash.close();
    }
    printf("Durable flash: %u checks PASS (offline host transactions; no guest claim)\n", checks);
}
