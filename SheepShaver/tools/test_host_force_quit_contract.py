"""Source firewall for UI-request -> CPU-unwind -> main-thread teardown."""

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()
SHARED_MAIN = (ROOT / "src/main.cpp").read_text()
WINDOWS = (ROOT / "src/Windows/main_windows.cpp").read_text()
SDL3 = (ROOT / "src/SDL/video_sdl3.cpp").read_text()


def body(source: str, leader: str, next_leader: str) -> str:
    begin = source.index(leader)
    end = source.index(next_leader, begin + len(leader))
    return source[begin:end]


class HostForceQuitContract(unittest.TestCase):
    def test_redraw_thread_only_requests_force_quit(self):
        handler = body(
            SDL3,
            "static void handle_quit_dialog_choice(void)",
            "static void handle_events(void)",
        )
        force_case = handler[handler.index("case 2:") : handler.index("default:")]
        self.assertIn("RequestHostForceQuit();", force_case)
        self.assertNotIn("QuitEmulator();", force_case)

    def test_request_is_published_before_cpu_unwind(self):
        request = body(
            MAIN,
            "void RequestHostForceQuit(void)",
            "/*\n *  Dump 68k registers",
        )
        self.assertLess(
            request.index("host_force_quit_request.request();"),
            request.index("ns_request_cpu_exec_return();"),
        )
        self.assertNotIn("Quit();", request)

    def test_main_thread_consumes_only_after_rom_execution_returns(self):
        begin = MAIN.index("static void *emul_func(void *arg)")
        end = MAIN.index("/*\n *  Execute 68k subroutine", begin)
        emul = MAIN[begin:end]
        self.assertLess(
            emul.index("jump_to_rom(ROMBase + 0x310000);"),
            emul.index("host_force_quit_request.consume();"),
        )
        self.assertIn("if (restart_requested && !host_force_quit)", emul)
        launch_begin = MAIN.index("emul_func(NULL);")
        launch_end = MAIN.index("static void Quit(void)", launch_begin)
        launch = MAIN[launch_begin:launch_end]
        self.assertLess(launch.index("emul_func(NULL);"), launch.index("Quit();"))

    def test_pre_cpu_close_is_sticky_across_construction(self):
        jump = body(MAIN, "void jump_to_rom(uint32 entry)", "#endif")
        self.assertLess(
            jump.index("init_emul_ppc();"),
            jump.index("host_force_quit_request.requested()"),
        )
        self.assertLess(
            jump.index("host_force_quit_request.requested()"),
            jump.index("emul_ppc(entry);"),
        )

    def test_windows_uses_the_same_sticky_lifecycle(self):
        request = body(
            WINDOWS,
            "void RequestHostForceQuit(void)",
            "/*\n *  Pause/resume emulator",
        )
        self.assertLess(
            request.index("host_force_quit_request.request();"),
            request.index("ns_request_cpu_exec_return();"),
        )
        jump = body(
            WINDOWS,
            "void jump_to_rom(uint32 entry)",
            "/*\n *  Quit emulator",
        )
        self.assertLess(jump.index("init_emul_ppc();"), jump.index("requested()"))
        self.assertLess(jump.index("requested()"), jump.index("emul_ppc(entry);"))
        launch_begin = WINDOWS.index("jump_to_rom(ROMBase + 0x310000);")
        launch_end = WINDOWS.index("static void Quit(void)", launch_begin)
        launch = WINDOWS[launch_begin:launch_end]
        self.assertLess(launch.index("jump_to_rom("), launch.index("consume()"))
        self.assertLess(launch.index("consume()"), launch.index("Quit();"))

    def test_native_ppc_never_borrows_emulation_return_stack(self):
        request = body(
            MAIN,
            "void RequestHostForceQuit(void)",
            "/*\n *  Dump 68k registers",
        )
        native = request[request.index("#else") : request.index("#endif")]
        self.assertNotIn("quit_emulator();", native)
        self.assertIn("host_force_quit_request.request();", native)
        self.assertIn("_Exit(1);", native)
        self.assertIn("without guest-shutdown or clean-teardown claims", native)

    def test_bootglobs_writer_runs_before_cold_and_warm_boot(self):
        cold = body(SHARED_MAIN, "bool InitAll(const char *vmdir)", "void ExitAll(void)")
        warm = body(MAIN, "static bool ns_newworld_reset_machine()", "// S3: synthetic 60Hz tick")
        dispatch = body(MAIN, "} else if (MachineProfileIsNewWorld()) {", "} else {")
        # Cold path stays untouched: clears only the final page, runs
        # InitializeBootGlobs() once and shared InitializeLowMemory() once.
        self.assertEqual(cold.count("memset(RAMBaseHost, 0, RAMSize)"), 0)
        self.assertEqual(cold.count("memset(RAMBaseHost + RAMSize - 4096, 0, 4096);"), 1)
        self.assertEqual(cold.count("InitializeBootGlobs();"), 1)
        self.assertEqual(cold.count("InitializeLowMemory();"), 1)
        self.assertLess(cold.index("memset(RAMBaseHost"), cold.index("InitializeBootGlobs();"))
        self.assertLess(cold.index("InitializeBootGlobs();"), cold.index("ThunksInit()"))
        self.assertLess(cold.index("PatchROM()"), cold.index("InitializeLowMemory();"))
        self.assertEqual(cold.count("ClearBootGlobsFrameForRestart"), 0)

        # Warm Restart path zeroes all guest RAM only AFTER ns_s1_reset_boot(),
        # ns_xlate_reset_boot(), and pml_live_reset(), then clears the [0, 0x4000)
        # EMU view BEFORE InitializeLowMemory(), runs InitializeLowMemory(), and
        # only THEN re-seeds the 68k low-memory view (when built on macOS arm64)
        # followed by InitializeBootGlobs() and the in-band witness before rebind.
        self.assertEqual(warm.count("memset(RAMBaseHost, 0, RAMSize);"), 1)
        self.assertEqual(warm.count("ns_m18_seed_emu_lowmem(ns_m18_natmem_emu_base);"), 1)
        self.assertEqual(warm.count("InitializeLowMemory();"), 1)
        self.assertEqual(warm.count("InitializeBootGlobs();"), 1)
        self.assertGreaterEqual(warm.count("#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)"), 4)
        self.assertGreaterEqual(warm.count("if (ns_m18_natmem_emu_base != 0)"), 2)
        self.assertLess(warm.index("ns_s1_reset_boot()"),
                        warm.index("memset(RAMBaseHost, 0, RAMSize);"))
        self.assertLess(warm.index("ns_xlate_reset_boot();"),
                        warm.index("memset(RAMBaseHost, 0, RAMSize);"))
        self.assertLess(warm.index("pml_live_reset();"),
                        warm.index("memset(RAMBaseHost, 0, RAMSize);"))
        self.assertLess(warm.index("memset(RAMBaseHost, 0, RAMSize);"),
                        warm.index("memset((void *)(uintptr_t)ns_m18_natmem_emu_base, 0, 0x4000);"))
        self.assertLess(warm.index("memset((void *)(uintptr_t)ns_m18_natmem_emu_base, 0, 0x4000);"),
                        warm.index("InitializeLowMemory();"))
        self.assertLess(warm.index("InitializeLowMemory();"),
                        warm.index("ns_m18_seed_emu_lowmem(ns_m18_natmem_emu_base);"))
        self.assertLess(warm.index("ns_m18_seed_emu_lowmem(ns_m18_natmem_emu_base);"),
                        warm.index("InitializeBootGlobs();"))
        self.assertLess(warm.index("InitializeBootGlobs();"),
                        warm.index('"[RESTART] guest RAM cleared '))
        self.assertLess(warm.index('"[RESTART] guest RAM cleared '),
                        warm.index("newworld_machine.ResetRuntimeForRestart()"))
        self.assertLess(warm.index("newworld_machine.ResetRuntimeForRestart()"),
                        warm.index("newworld_machine.BindRuntime()"))
        self.assertLess(warm.index("newworld_machine.BindRuntime()"),
                        warm.index("ppc_jit_aarch64_flush();"))
        start_fail = body(warm, "if (!newworld_machine.StartRuntime()) {", "#ifdef USE_AARCH64_JIT")
        self.assertLess(start_fail.index("NSSetFatalExitCode(70);"),
                        start_fail.index("return false;"))
        self.assertNotIn("QuitEmulator();", start_fail)
        self.assertLess(dispatch.index("exit_emul_ppc();"),
                        dispatch.index("if (!ns_newworld_reset_machine())"))

    def test_newworld_reset_machine_fatal_paths_fail_closed_exit_70(self):
        warm = body(MAIN, "static bool ns_newworld_reset_machine()", "// S3: synthetic 60Hz tick")
        dispatch = body(MAIN, "} else if (MachineProfileIsNewWorld()) {", "} else {")
        # Fatal branches must return false without calling QuitEmulator() so
        # VideoRestartResumeGuard unwinds redraw_thread and emul_func() owns
        # single-path teardown through main() -> Quit() with exit 70.
        self.assertNotIn("QuitEmulator();", warm)
        nvram_fail = body(
            warm,
            "if (ns_nvram::native_wire_enabled() && !ns_nvram::native_wire_reset_for_restart()) {",
            "__atomic_store_n(&g_exc_consume_stats.ticks_guest_owner",
        )
        self.assertLess(nvram_fail.index("NSSetFatalExitCode(70);"),
                        nvram_fail.index("return false;"))
        s1_fail = body(warm, "if (!ns_s1_reset_boot()) {", "SheepResetNewWorldBootLatches();")
        self.assertLess(s1_fail.index("ns_s1_set_terminal_failure();"),
                        s1_fail.index("return false;"))
        start_fail = body(warm, "if (!newworld_machine.StartRuntime()) {", "#ifdef USE_AARCH64_JIT")
        self.assertLess(start_fail.index("NSSetFatalExitCode(70);"),
                        start_fail.index("return false;"))
        caller_fail = dispatch[dispatch.index("if (!ns_newworld_reset_machine()) {"):]
        self.assertIn("restart_requested = false;", caller_fail)
        self.assertIn("g_ns_intended_exit_code = 70;", caller_fail)
        self.assertIn("power_off_requested = true;", caller_fail)

    def test_bootglobs_writer_replaces_stale_words_and_keeps_neighbors(self):
        # Compile the real BootGlobs and InitializeLowMemory writers plus
        # machine-profile geometry against contiguous big-endian guest RAM
        # covering both coherent (NATMEM == NATMEM_EMU) and split low-mem views.
        writer = body(SHARED_MAIN, "void InitializeBootGlobs()", "void InitializeLowMemory()")
        lowmem = body(SHARED_MAIN, "void InitializeLowMemory()", "bool InitAll(const char *vmdir)")
        driver = r"""
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "machine_profile.h"
#include "xlowmem.h"
using uint16 = uint16_t;
using uint32 = uint32_t;
#define D(x) do {} while (0)
#define EMULATED_PPC 1
#define FOURCC(a, b, c, d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
#define M68K_EXEC_RETURN 0xfe41u
enum {
    NATIVE_ETHER_AO_GET_HWADDR = 1, NATIVE_ETHER_AO_ADD_MULTI,
    NATIVE_ETHER_AO_DEL_MULTI, NATIVE_ETHER_AO_SEND_PACKET,
    NATIVE_ETHER_INIT, NATIVE_ETHER_TERM, NATIVE_ETHER_OPEN,
    NATIVE_ETHER_CLOSE, NATIVE_ETHER_WPUT, NATIVE_ETHER_RSRV,
    NATIVE_VIDEO_DO_DRIVER_IO
};
namespace SheepMem { static uint32 ZeroPage() { return 0x50501000u; } }
static uint32 NativeFunction(int op) { return 0x50510000u + (uint32)op * 4u; }
static uint32 RAMBase, RAMSize = 0x10000000, ROMBase = 0x50000000, BootGlobsAddr;
static uint32 KernelDataAddr = 0x68ffe000u, PVR = 0x000c0000u;
static int64_t BusClockSpeed = 100000000;
static uint32 g_top_win_base = 0;
static std::vector<uint8_t> low_ram(0x4000, 0);
static std::vector<uint8_t> top_ram(0x200, 0);
static std::vector<uint8_t> split_emu_ram(0x4000, 0);

static uint8_t *guest_ptr(uint32 address, uint32 width)
{
    if (address + width <= low_ram.size())
        return low_ram.data() + address;
    assert(address >= g_top_win_base && (address - g_top_win_base) + width <= top_ram.size());
    return top_ram.data() + (address - g_top_win_base);
}

static void WriteMacInt32(uint32 address, uint32 value)
{
    uint8_t *p = guest_ptr(address, 4);
    p[0] = uint8_t(value >> 24);
    p[1] = uint8_t(value >> 16);
    p[2] = uint8_t(value >> 8);
    p[3] = uint8_t(value);
}

static uint32 ReadMacInt32(uint32 address)
{
    const uint8_t *p = guest_ptr(address, 4);
    return (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | uint32(p[3]);
}

static void WriteMacInt16(uint32 address, uint16 value)
{
    uint8_t *p = guest_ptr(address, 2);
    p[0] = uint8_t(value >> 8);
    p[1] = uint8_t(value);
}

static uint16 ReadMacInt16(uint32 address)
{
    const uint8_t *p = guest_ptr(address, 2);
    return uint16((uint16(p[0]) << 8) | uint16(p[1]));
}

static void Mac_memset(uint32 address, int c, uint32 size)
{
    assert(address == 0 && size <= low_ram.size());
    std::memset(low_ram.data() + address, c, size);
}

static void seed_emu_lowmem(std::vector<uint8_t> &emu)
{
    auto emu_be32 = [&](uint32 off, uint32 v) {
        emu[off + 0] = uint8_t(v >> 24);
        emu[off + 1] = uint8_t(v >> 16);
        emu[off + 2] = uint8_t(v >> 8);
        emu[off + 3] = uint8_t(v);
    };
    auto emu_be16 = [&](uint32 off, uint16 v) {
        emu[off + 0] = uint8_t(v >> 8);
        emu[off + 1] = uint8_t(v);
    };
    emu_be32(0x0000, 0x00100000u);
    emu_be32(0x0004, ROMBase + 0x2au);
    emu_be16(0x3ffc, 0x60feu);
    for (int vec = 2; vec < 64; ++vec)
        emu_be32(uint32(vec * 4), 0x3ffcu);
    for (uint32 off = 0x3fd0; off < 0x3fd0 + 24; off += 4)
        emu_be32(off, 0);
    emu_be32(0x3fec, 0x3fd0u);
    emu_be32(0x0a50, 0x3fecu);
}
""" + writer + "\n" + lowmem + r"""
static void run_parity_case(bool coherent, uint32 address, uint32 top)
{
    std::vector<uint8_t> &emu = coherent ? low_ram : split_emu_ram;

    // Cold baseline matching InitAll() + NewWorld S1 bringup: zero RAM, run
    // InitializeLowMemory(), then seed NATMEM_EMU via ns_m18_seed_emu_lowmem()
    // and write BootGlobs. Restarted state must match this cold state identically.
    std::fill(low_ram.begin(), low_ram.end(), 0);
    std::fill(top_ram.begin(), top_ram.end(), 0);
    std::fill(split_emu_ram.begin(), split_emu_ram.end(), 0);
    InitializeLowMemory();
    seed_emu_lowmem(emu);
    InitializeBootGlobs();
    const std::vector<uint8_t> cold_low = low_ram;
    const std::vector<uint8_t> cold_top = top_ram;
    const std::vector<uint8_t> cold_emu = emu;

    // Poison guest RAM (low + BootGlobs/.EDisk high window), dynamic XLM
    // cells, and split EMU overlay from boot 1.
    std::fill(low_ram.begin(), low_ram.end(), 0xbb);
    std::fill(top_ram.begin(), top_ram.end(), 0xbb);
    std::fill(split_emu_ram.begin(), split_emu_ram.end(), 0xee);
    WriteMacInt32(XLM_IRQ_NEST, 0xffffffffu);
    WriteMacInt32(XLM_RUN_MODE, 0x00000002u);
    WriteMacInt32(XLM_RES_LIB_TOC, 0xdeadbeefu);
    WriteMacInt32(address - 0x4a, 0x70000000u);
    WriteMacInt32(address - 0x46, 0xbb61ffecu);
    WriteMacInt32(address, 0x7c000775u);

    // Run exact ns_newworld_reset_machine() sequence:
    std::fill(low_ram.begin(), low_ram.end(), 0);
    std::fill(top_ram.begin(), top_ram.end(), 0);
    std::fill(emu.begin(), emu.end(), 0);
    InitializeLowMemory();
    seed_emu_lowmem(emu);
    InitializeBootGlobs();

    assert(BootGlobsAddr == address);
    assert(low_ram == cold_low);
    assert(top_ram == cold_top);
    assert(emu == cold_emu);
    assert(ReadMacInt32(XLM_SIGNATURE) == FOURCC('B','a','a','h'));
    assert(ReadMacInt32(XLM_IRQ_NEST) == 0);
    assert(ReadMacInt16(XLM_EXEC_RETURN_OPCODE) == M68K_EXEC_RETURN);
    assert(ReadMacInt32(XLM_VIDEO_DOIO) == NativeFunction(NATIVE_VIDEO_DO_DRIVER_IO));
    assert(ReadMacInt32(address - 20) == top);
    assert(ReadMacInt32(address - 0x4a) == 0);
    assert(ReadMacInt32(address - 0x46) == 0);
    // Verify coherent seeds were NOT wiped by InitializeLowMemory()!
    if (coherent) {
        assert(ReadMacInt32(0x0000) == 0x00100000u);
        assert(ReadMacInt32(0x0004) == ROMBase + 0x2au);
        assert(ReadMacInt32(0x0a50) == 0x3fecu);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    RAMBase = std::strtoul(argv[1], nullptr, 16);
    const uint32 top = std::strtoul(argv[2], nullptr, 16);
    const uint32 address = top - 0x1c;
    g_top_win_base = address - 0x100;

    // Neighbor preservation on InitializeBootGlobs() alone.
    std::fill(top_ram.begin(), top_ram.end(), 0);
    WriteMacInt32(address - 24, 0x12345678u);
    WriteMacInt32(address - 4, 0x89abcdefu);
    WriteMacInt32(address + 12, 0x87654321u);
    WriteMacInt32(address - 20, 0x7c000775u);
    WriteMacInt32(address, 0x7c000775u);
    WriteMacInt32(address + 4, 0x7c000775u);
    WriteMacInt32(address + 8, 0x7c000775u);
    InitializeBootGlobs();
    assert(BootGlobsAddr == address);
    assert(ReadMacInt32(address - 24) == 0x12345678u);
    assert(ReadMacInt32(address - 20) == top);
    assert(ReadMacInt32(address - 4) == 0x89abcdefu);
    assert(ReadMacInt32(address) == RAMBase);
    assert(ReadMacInt32(address + 4) == RAMSize);
    assert(ReadMacInt32(address + 8) == 0xffffffffu);
    assert(ReadMacInt32(address + 12) == 0x87654321u);

    run_parity_case(true, address, top);
    run_parity_case(false, address, top);
}
"""
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "bootglobs.cpp"
            executable = Path(folder) / "bootglobs"
            source.write_text(driver)
            subprocess.run([
                *shlex.split(os.environ.get("CXX", "c++")), "-std=c++11",
                "-DMACHINE_PROFILE_STANDALONE_TEST",
                "-I", str(ROOT / "src/include"), str(source),
                str(ROOT / "src/machine/machine_profile.cpp"), "-o", str(executable),
            ], check=True, timeout=60)
            for carve, base, top in (("1", "0", "0fa23000"), ("0", "10000000", "20000000")):
                with self.subTest(carve=carve):
                    subprocess.run([str(executable), base, top], check=True, timeout=10,
                                   env={**os.environ, "NS_M18_NK_MEM_CARVE": carve,
                                        "NS_NW_NK_CONSISTENT_TOP": "1"})

    def test_s1_reset_failure_quits_with_terminal_status(self):
        reset = body(
            MAIN,
            "if (!ns_s1_reset_boot()) {",
            "#endif",
        )
        self.assertLess(reset.index("ns_s1_set_terminal_failure();"), reset.index("return false;"))
        self.assertNotIn("QuitEmulator();", reset)
        terminal = body(
            MAIN,
            "static void ns_s1_set_terminal_failure()",
            "static bool ns_s1_rollback_alias",
        )
        self.assertIn("NSSetFatalExitCode(70);", terminal)
        setter = body(
            MAIN,
            'extern "C" void NSSetFatalExitCode(int code)\n{',
            "static void ns_register_late_atexit_dumps",
        )
        self.assertIn("g_ns_intended_exit_code = (sig_atomic_t)code;", setter)
        quit_entry = body(
            MAIN,
            "void QuitEmulator(void)\n{",
            "void QuitEmulatorFatalFault(void)",
        )
        self.assertIn("#if EMULATED_PPC\n\tQuit();", quit_entry)
        self.assertIn("exit((int)g_ns_intended_exit_code);", MAIN)

    def test_s1_partial_alias_is_rolled_back_or_fatal(self):
        alias = body(MAIN, "static bool ns_s1_build_alias", "static void ns_s1_arm")
        tail = body(alias, "private tail allocation FAILED", "memcpy")
        falsifier = alias[alias.index("falsifier FAILED") :]
        for failure in (tail, falsifier):
            self.assertIn("return ns_s1_rollback_alias(EMU_BASE);", failure)
        rollback = body(MAIN, "static bool ns_s1_rollback_alias", "static bool ns_s1_build_alias")
        self.assertIn("if (ns_s1_restore_flat_mirror(EMU_BASE))\n\t\treturn false;", rollback)
        self.assertLess(
            rollback.index("ns_s1_set_terminal_failure();"),
            rollback.index("QuitEmulatorFatalFault();"),
        )

    def test_guest_powerdown_remains_a_separate_authentic_request(self):
        self.assertIn("cuda_system_control_request.store(command", MAIN)
        self.assertIn("if (cuda_request == CUDA_CMD_POWERDOWN)", MAIN)
        self.assertNotIn("host_force_quit_request.request();", body(
            MAIN,
            "static void cuda_system_control_adapter",
            "// End-of-session capacity report",
        ))


if __name__ == "__main__":
    unittest.main()
