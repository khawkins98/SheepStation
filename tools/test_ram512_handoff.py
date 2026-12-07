"""Host-only failure controls; never evidence of guest execution."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


class HandoffTests(unittest.TestCase):
    def test_actual_refusal_and_execution_boundary(self):
        glue = (ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        unix = (ROOT / "SheepShaver/src/Unix/main_unix.cpp").read_text()
        refusal = function(glue, "static bool ns_ram_handoff_admitted(")
        boundary = function(unix, "void jump_to_rom(uint32 entry)")
        # Join the preparation owners to the tested wrapper. Extraction below
        # executes the production wrapper and boundary, with only host services
        # and preparation outcomes stubbed; no emulator/guest state is forged.
        init = function(glue, "void init_emul_ppc(void)")
        for call in (
            "if (!ns_ram_handoff_admitted(false, true, true)) return;",
            "if (!ns_ram_handoff_admitted(true, true, property_ok)) return;",
            "if (!ns_ram_handoff_admitted(true, false, false)) return;",
            "if (!ns_ram_handoff_admitted(TrampolineLoaderRan(), parcels_staged, toolbox_published)) return;",
        ):
            self.assertIn(call, init)
        program = r'''
#include <cstdio>
#include <cstdint>
#include "host_force_quit.h"
#include "newworld_ram_capacity.h"
#define TRAMPOLINE_LOADER_STANDALONE_TEST
#include "trampoline_loader.h"
using uint32 = uint32_t;
static uint32 RAMSize;
static bool newworld = true, loaded, staged, published, producer_only;
static bool NewWorldRamProducerProbeRequested() { return producer_only; }
static int status, guest_calls;
static HostForceQuitLatch host_force_quit_request;
// #3332 added ns_term_dump_drain_controller().stop_requested() to jump_to_rom()
// to guard pre-CPU SIGTERM teardown; stub that host drain service here without
// pulling <thread>/pthreads into this standalone RAM-handoff boundary check
// (drain arbitration is tested separately by ns_term_dump_drain unit tests).
struct TermDrainStub { bool stop_requested() const { return false; } };
static TermDrainStub &ns_term_dump_drain_controller() {
    static TermDrainStub stub;
    return stub;
}
static bool MachineProfileIsNewWorld() { return newworld; }
static void NSSetFatalExitCode(int code) { status = code; }
static void RequestHostForceQuit() { host_force_quit_request.request(); }
''' + refusal + r'''
static void init_emul_ppc() {
    ns_ram_handoff_admitted(loaded, staged, published);
}
static void emul_ppc(uint32) { ++guest_calls; }
''' + boundary + r'''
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
        program = "#include <initializer_list>\n" + program
        with tempfile.TemporaryDirectory(prefix="ram512-handoff-") as directory:
            source = Path(directory) / "handoff.cpp"
            binary = Path(directory) / "handoff"
            source.write_text(program)
            subprocess.run(["c++", "-std=c++11", "-I", str(ROOT / "SheepShaver/src/include"),
                            str(source), "-o", str(binary)], check=True, capture_output=True, timeout=120)
            subprocess.run([str(binary)], check=True, capture_output=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
