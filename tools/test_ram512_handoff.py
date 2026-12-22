"""Host-only failure controls; never evidence of guest execution."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class HandoffTests(unittest.TestCase):
    def test_actual_refusal_and_execution_boundary(self):
        program = r'''
#include <initializer_list>
#include <cstdio>
#include <cstdint>
#include "host_force_quit.h"
#include "newworld_ram_capacity.h"
#define TRAMPOLINE_LOADER_STANDALONE_TEST
#include "trampoline_loader.h"
#include "ns_ram_handoff.h"
using uint32 = uint32_t;
static uint32 RAMSize;
static bool newworld = true, loaded, staged, published, producer_only;
static int status, guest_calls;
static HostForceQuitLatch host_force_quit_request;
struct TermDrainStub { bool stop_requested() const { return false; } };
static TermDrainStub &ns_term_dump_drain_controller() {
    static TermDrainStub stub;
    return stub;
}
static bool ns_ram_handoff_admitted(bool l, bool s, bool p) {
    return ns_ram_handoff_admit_impl(
        newworld,
        RAMSize,
        producer_only,
        l,
        s,
        p,
        TrampolineRequiredPreparationFailure,
        NewWorldRamRequiresGuestPageMap,
        [](int code) { status = code; },
        []() { host_force_quit_request.request(); });
}
static void init_emul_ppc() {
    ns_ram_handoff_admitted(loaded, staged, published);
}
static void emul_ppc(uint32) { ++guest_calls; }
static void jump_to_rom(uint32 entry) {
    ns_ram_jump_to_rom_impl(
        entry,
        []() { init_emul_ppc(); },
        []() -> bool { return host_force_quit_request.requested(); },
        []() -> bool { return ns_term_dump_drain_controller().stop_requested(); },
        [](uint32 e) { emul_ppc(e); });
}
int main() {
    for (unsigned size : {0x04000000u, 0x08000000u, 0x10000000u, 0x20000000u}) {
      for (bool probe : {false, true}) {
        producer_only = probe;
        for (unsigned outcomes = 0; outcomes < 8; ++outcomes) {
            RAMSize = size; loaded = outcomes & 1; staged = outcomes & 2;
            published = outcomes & 4; status = guest_calls = 0;
            host_force_quit_request.consume();
            jump_to_rom(0);
            const bool refused = (size != 0x10000000u || probe) && outcomes != 7;
            if (status != (refused ? 78 : 0) ||
                host_force_quit_request.requested() != refused ||
                guest_calls != (refused ? 0 : 1)) return 1;
        }
      }
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="ram512-handoff-") as directory:
            source = Path(directory) / "handoff.cpp"
            binary = Path(directory) / "handoff"
            source.write_text(program)
            subprocess.run(["c++", "-std=c++11", "-I", str(ROOT / "SheepShaver/src/include"),
                            str(source), "-o", str(binary)], check=True, capture_output=True, timeout=120)
            subprocess.run([str(binary)], check=True, capture_output=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
