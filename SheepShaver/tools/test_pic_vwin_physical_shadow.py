"""Compile the production PIC surrogate replay/reset against the real model.

The miniature RAM accessor models S1's +0x4000 logical alias; it is not a
guest boot or a producer census. Physical accessor bodies, replay, reset and
the endian bus adapter are extracted from production, rather than duplicated.
"""

from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "src/Unix/newworld_bus_wiring.cpp"
VM = ROOT / "src/kpx_cpu/src/cpu/vm.hpp"


def function(source, signature):
    match = re.search(re.escape(signature) + r"[^;{]*\{", source)
    if match is None:
        raise ValueError(f"definition not found: {signature}")
    start = match.start()
    brace = match.end() - 1
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


PREAMBLE = r'''
#include "dev_openpic.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
using uint32 = uint32_t;
using vm_addr_t = uint32_t;
using uintptr = uintptr_t;
static unsigned char ram[0x40000];
static uintptr VMBaseDiff = reinterpret_cast<uintptr>(ram);
static bool s1;
static unsigned logical_reads, logical_writes;
static uintptr vm_wrap_address(vm_addr_t a) { assert(a + 4 <= sizeof ram); return a; }
static uint32 vm_do_read_memory_4(uint32 *p) {
    auto b = reinterpret_cast<unsigned char *>(p);
    return (uint32(b[0]) << 24) | (uint32(b[1]) << 16) | (uint32(b[2]) << 8) | b[3];
}
static void vm_do_write_memory_4(uint32 *p, uint32 v) {
    auto b = reinterpret_cast<unsigned char *>(p);
    b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}
static uint32 ReadMacInt32(uint32 a) {
    ++logical_reads;
    return vm_do_read_memory_4(reinterpret_cast<uint32 *>(ram + a + (s1 ? 0x4000 : 0)));
}
static void WriteMacInt32(uint32 a, uint32 v) {
    ++logical_writes;
    vm_do_write_memory_4(reinterpret_cast<uint32 *>(ram + a + (s1 ? 0x4000 : 0)), v);
}
static OpenPICDevice openpic;
struct FakeNewWorldMachine {
    OpenPICDevice &openpic() { return ::openpic; }
};
static FakeNewWorldMachine newworld_machine;
static bool nw_pic_vwin_on = true;
// #2670: the GMAC gate appends source 0x1c to the wired set; off keeps the 7 above.
static bool gmac_on = false;
static bool laptop_on = false;
static bool awacs_on = false;
static bool MachineIsLaptop() { return laptop_on; }
static std::atomic<uint32_t> nw_pic_vwin_epoch{0};
static std::atomic<bool> nw_pic_vwin_seed_baseline{false};
static bool pic_trace_on() { return false; }
static uint32_t ns_device_access_guest_pc(const char **k) { if (k) *k = "none"; return 0; }
static void ns_pic_eoigate_trace(const char *, uint32_t) {}
'''


FIXTURE = r'''
// Literal input set and addresses are independent of the production loop.
static const unsigned sources[] = {0x19, 0x24, 0x25, 0x0d, 0x0e, 0x1b, 0x1d};
static const uint32_t words[] = {0x20320,0x20330,0x20480,0x20490,0x204a0,0x204b0,
    0x201a0,0x201b0,0x201c0,0x201d0,0x20360,0x20370,0x203a0,0x203b0,0x30080};
static uint32_t ivpr(unsigned i, unsigned version) {
    return (1u << 22) | ((8u + version) << 16) | (0x40u + i + 8u * version);
}
static void program_shadow(unsigned version) {
    for (unsigned i = 0; i < 7; ++i) {
        vm_phys_write_memory_4(words[2*i], __builtin_bswap32(ivpr(i, version)));
        vm_phys_write_memory_4(words[2*i+1], __builtin_bswap32(1u));
    }
    vm_phys_write_memory_4(0x30080, __builtin_bswap32(3u + version));
}
static void check_model(unsigned version) {
    for (unsigned i = 0; i < 7; ++i) {
        assert(openpic.ivpr[sources[i]] == ivpr(i, version));
        assert(openpic.idr[sources[i]] == 1u);
    }
    assert(openpic.ctpr == int(3u + version));
}
static void activate_alias() {
    s1 = true;
    // Distinct unrelated logical contents; never modify physical surrogate cells.
    for (unsigned i = 0; i < 15; ++i)
        vm_phys_write_memory_4(words[i] + 0x4000, 0);
    vm_phys_write_memory_4(0x34080, __builtin_bswap32(15u));
}
int main(int argc, char **argv) {
    assert(argc == 2);
    OpenPICReset(&openpic, OPENPIC_CORE99_BASE);
    program_shadow(0);
    if (!strcmp(argv[1], "replay")) {
        pic_vwin_sync_locked(&openpic);
        check_model(0);
        uint64_t writes = openpic.writes;
        activate_alias();
        pic_vwin_sync_locked(&openpic);
        check_model(0);
        assert(openpic.writes == writes); // A read-view switch is not a guest transition.
        // Later physical guest programming remains observable for every wired IVPR and CTPR.
        program_shadow(1);
        pic_vwin_sync_locked(&openpic);
        check_model(1);
        // Exercise every IDR transition independently, not just the IVPRs.
        for (unsigned i = 0; i < 7; ++i) vm_phys_write_memory_4(words[2*i+1], 0);
        pic_vwin_sync_locked(&openpic);
        for (unsigned i = 0; i < 7; ++i) assert(openpic.idr[sources[i]] == 0);
        // Full-generation replay and diagnostics must also stay physical with S1 already active.
        program_shadow(0);
        OpenPICReset(&openpic, OPENPIC_CORE99_BASE);
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        check_model(0);
        assert(logical_reads == 0);
    } else if (!strcmp(argv[1], "ordering")) {
        // The older virtual programming masks VIA; the later direct MMIO write unmasks it.
        vm_phys_write_memory_4(0x20320, __builtin_bswap32(ivpr(0, 0) | 0x80000000u));
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x19] & 0x80000000u);
        openpic_bus_write(&openpic, OPENPIC_CORE99_BASE + 0x10320, 4,
                          __builtin_bswap32(ivpr(0, 1)));
        activate_alias();
        uint64_t writes = openpic.writes;
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x19] == ivpr(0, 1));
        assert(openpic.writes == writes);
        vm_phys_write_memory_4(0x20320, __builtin_bswap32(ivpr(0, 2)));
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x19] == ivpr(0, 2)); // A genuinely later surrogate transition wins.
        assert(logical_reads == 0);
    } else if (!strcmp(argv[1], "reset")) {
        pic_vwin_sync_locked(&openpic);
        activate_alias();
        for (unsigned i = 0; i < 15; ++i) {
            vm_phys_write_memory_4(words[i] + 0x4000, 0xdecaf000u + i);
            vm_phys_write_memory_4(words[i] + 4, 0xfeed0000u + i);
        }
        nw_pic_vwin_on = false;
        nw_pic_vwin_shadow_reset();
        check_model(0);
        assert(vm_phys_read_memory_4(0x20330) == 0x01000000u);
        nw_pic_vwin_on = true;
        nw_pic_vwin_shadow_reset();
        for (unsigned i = 0; i < 15; ++i) {
            assert(vm_phys_read_memory_4(words[i]) == 0);
            assert(vm_phys_read_memory_4(words[i] + 0x4000) == 0xdecaf000u + i);
            assert(vm_phys_read_memory_4(words[i] + 4) == 0xfeed0000u + i);
        }
        OpenPICReset(&openpic, OPENPIC_CORE99_BASE);
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ctpr == 0);
        for (unsigned i = 0; i < 7; ++i) {
            assert(openpic.ivpr[sources[i]] == 0);
            assert(openpic.idr[sources[i]] == 0);
        }
        // Identical new-generation contents must populate a freshly reset model.
        program_shadow(0);
        pic_vwin_sync_locked(&openpic);
        OpenPICReset(&openpic, OPENPIC_CORE99_BASE);
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        check_model(0);
        assert(logical_reads == 0 && logical_writes == 0);
    } else if (!strcmp(argv[1], "gmac")) {
        // #2670: shadow IVPR/IDR for 0x1c (0x20380/0x20390) reach the model only
        // with NS_NW_GMAC; gate-off leaves the source at its masked reset state.
        const uint32_t gmac_ivpr = (1u << 22) | (3u << 16) | 0x06u;
        vm_phys_write_memory_4(0x20380, __builtin_bswap32(gmac_ivpr));
        vm_phys_write_memory_4(0x20390, __builtin_bswap32(1u));
        const uint32_t reset_ivpr = openpic.ivpr[0x1c];
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x1c] == reset_ivpr);
        check_model(0);
        gmac_on = true;
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x1c] == gmac_ivpr && openpic.idr[0x1c] == 1u);
        check_model(0);
        nw_pic_vwin_shadow_reset();
        assert(vm_phys_read_memory_4(0x20380) == 0 && vm_phys_read_memory_4(0x20390) == 0);
        assert(logical_reads == 0);
    } else if (!strcmp(argv[1], "laptop")) {
        // Issue #10: shadow IVPR/IDR for 0x2f extint-gpio1 (0x205e0/0x205f0) replay
        // only when MachineIsLaptop() is true; desktop leaves 0x2f untouched.
        const uint32_t gpio_ivpr = (1u << 22) | (2u << 16) | 0x02u;
        vm_phys_write_memory_4(0x205e0, __builtin_bswap32(gpio_ivpr));
        vm_phys_write_memory_4(0x205f0, __builtin_bswap32(1u));
        const uint32_t reset_ivpr = openpic.ivpr[0x2f];
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x2f] == reset_ivpr);
        check_model(0);
        laptop_on = true;
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        assert(openpic.ivpr[0x2f] == gpio_ivpr && openpic.idr[0x2f] == 1u);
        check_model(0);
        nw_pic_vwin_shadow_reset();
        assert(vm_phys_read_memory_4(0x205e0) == 0 && vm_phys_read_memory_4(0x205f0) == 0);
        assert(logical_reads == 0);
    } else if (!strcmp(argv[1], "awacs")) {
        // KeyLargo Screamer/AWACS: shadow IVPR/IDR for 0x18 (0x20300/0x20310),
        // 0x09 (0x20120/0x20130), and 0x0a (0x20140/0x20150) replay only when
        // NS_M18_DEV_AWACS is on; gate-off leaves all 3 sources at reset state.
        static const unsigned awacs_srcs[3] = {0x18u, 0x09u, 0x0au};
        static const uint32_t awacs_ivpr_addrs[3] = {0x20300u, 0x20120u, 0x20140u};
        static const uint32_t awacs_idr_addrs[3] = {0x20310u, 0x20130u, 0x20150u};
        uint32_t reset_ivprs[3];
        for (unsigned j = 0; j < 3; ++j) {
            const uint32_t v = (1u << 22) | (4u << 16) | (0x30u + j);
            vm_phys_write_memory_4(awacs_ivpr_addrs[j], __builtin_bswap32(v));
            vm_phys_write_memory_4(awacs_idr_addrs[j], __builtin_bswap32(1u));
            reset_ivprs[j] = openpic.ivpr[awacs_srcs[j]];
        }
        pic_vwin_sync_locked(&openpic);
        for (unsigned j = 0; j < 3; ++j) {
            assert(openpic.ivpr[awacs_srcs[j]] == reset_ivprs[j]);
        }
        check_model(0);
        awacs_on = true;
        ++nw_pic_vwin_epoch;
        pic_vwin_sync_locked(&openpic);
        for (unsigned j = 0; j < 3; ++j) {
            const uint32_t v = (1u << 22) | (4u << 16) | (0x30u + j);
            assert(openpic.ivpr[awacs_srcs[j]] == v);
            assert(openpic.idr[awacs_srcs[j]] == 1u);
        }
        check_model(0);
        nw_pic_vwin_shadow_reset();
        for (unsigned j = 0; j < 3; ++j) {
            assert(vm_phys_read_memory_4(awacs_ivpr_addrs[j]) == 0);
            assert(vm_phys_read_memory_4(awacs_idr_addrs[j]) == 0);
        }
        assert(logical_reads == 0);
    } else { return 2; }
    puts("PASS physical PIC surrogate");
}
'''


class PicVwinPhysicalShadowCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="pic-vwin-physical-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.directory = Path(cls.tmp.name)
        source = MAIN.read_text()
        cls.replay = function(source, "void pic_vwin_sync_locked(void *opaque)")
        cls.reset = function(source, "void nw_pic_vwin_shadow_reset(void)")
        cls.adapter = function(source, "static void openpic_bus_write(void *opaque,")
        vm = VM.read_text()
        cls.accessors = "\n".join(function(vm, signature) for signature in (
            "static inline uint32 vm_phys_read_memory_4(vm_addr_t pa)",
            "static inline void vm_phys_write_memory_4(vm_addr_t pa, uint32 value)",
        ))
        cls.binary = cls.compile("production", cls.replay, cls.reset)

    @classmethod
    def compile(cls, name, replay, reset):
        cpp = cls.directory / (name + ".cpp")
        cpp.write_text("\n".join((PREAMBLE, cls.accessors, cls.adapter, reset, replay, FIXTURE)))
        binary = cls.directory / name
        result = subprocess.run([
            "c++", "-std=c++11", "-O1", "-DMACHINE_PROFILE_STANDALONE_TEST",
            "-I", str(ROOT / "src/include"), str(cpp),
            str(ROOT / "src/machine/dev_openpic.cpp"), "-o", str(binary),
        ], capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise RuntimeError("PIC fixture compilation failed:\n" + result.stderr)
        return binary

    def run_fixture(self, binary, mode):
        return subprocess.run([str(binary), mode], capture_output=True, text=True, timeout=30)

    def test_production_replay_ordering_and_restart(self):
        for mode in ("replay", "ordering", "reset", "gmac", "laptop", "awacs"):
            with self.subTest(mode=mode):
                result = self.run_fixture(self.binary, mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("PASS physical PIC surrogate", result.stdout)

    def test_old_logical_replay_is_rejected(self):
        replay = self.replay.replace("vm_phys_read_memory_4(", "ReadMacInt32(")
        self.assertNotEqual(replay, self.replay)
        binary = self.compile("old-replay", replay, self.reset)
        for mode in ("replay", "ordering"):
            with self.subTest(mode=mode):
                result = self.run_fixture(binary, mode)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("PASS physical PIC surrogate", result.stdout)

    def test_old_logical_reset_is_rejected(self):
        reset = self.reset.replace("vm_phys_write_memory_4(", "WriteMacInt32(")
        self.assertNotEqual(reset, self.reset)
        binary = self.compile("old-reset", self.replay, reset)
        result = self.run_fixture(binary, "reset")
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("PASS physical PIC surrogate", result.stdout)


if __name__ == "__main__":
    unittest.main()
