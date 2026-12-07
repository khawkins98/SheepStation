#!/usr/bin/env python3
"""Execute the production repair readers against distinct logical/physical views."""
from pathlib import Path
import subprocess
import tempfile
import unittest

src = (Path(__file__).parents[1] / "src/disk_repair.cpp").read_text()
readers = src[src.index("static uint8 rp_u8("):src.index("static std::string lowercase(")]
fixture = r'''
#include <cassert>
#include <cstdint>
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
static uint8 physical[0x10000];
static bool armed = true;
static unsigned logical_reads, physical_reads;
static int resolve(uint32 ea, uint32 *pa) {
    if (!armed || ea < 0x3000) return 0;
    if (ea >= 0x9000) return -1;
    // Cross-page reads must resolve each byte, including noncontiguous frames.
    *pa = ea < 0x8000 ? ea + 0x1000 : ea + 0x2000;
    return 1;
}
static auto ns_xlate_host_thread_pa = resolve;
static uint8 ReadMacInt8(uint32 ea) {
    ++logical_reads;
    return physical[ea + 0x4000]; // the S1 alias, deliberately a different home
}
static uint8 vm_phys_read_memory_1(uint32 pa) {
    ++physical_reads;
    return physical[pa];
}
'''
checks = r'''
int main() {
    physical[0x8000] = 0x12;
    physical[0xc000] = 0xee; // re-translating PA would read this wrong byte
    assert(rp_u8(0x7000) == 0x12);
    assert(physical_reads == 1 && logical_reads == 0);
    physical[0x89d6] = 0x00;
    physical[0x89d7] = 0x00;
    physical[0x89d8] = 0x70;
    physical[0x89d9] = 0x00;
    physical[0x49d6] = 0x00;
    physical[0x49d7] = 0x00;
    physical[0x49d8] = 0x70;
    physical[0x49d9] = 0x00;
    assert(rp_u32(0x09d6) == 0x7000); // low global keeps its logical alias
    assert(logical_reads == 4);
    physical[0x8fff] = 0xab;
    physical[0xa000] = 0xcd;
    assert(rp_u16(0x7fff) == 0xabcd); // split across distinct physical frames
    const auto reads = logical_reads + physical_reads;
    assert(rp_u8(0x9000) == 0);
    assert(logical_reads + physical_reads == reads); // no flat fallback on refusal
    armed = false;
    physical[0xb000] = 0x56;
    assert(rp_u8(0x7000) == 0x56); // Routed Memory keeps the pre-existing reader
}
'''
class RepairMemoryTest(unittest.TestCase):
    def test_physical_ownership_and_logical_fallback(self):
        with tempfile.TemporaryDirectory(prefix="repair-memory-") as tmp:
            path = Path(tmp)
            (path / "test.cpp").write_text(fixture + readers + checks)
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Werror", "-DEMULATED_PPC=1", str(path / "test.cpp"),
                            "-o", str(path / "test")], check=True, timeout=120)
            subprocess.run([str(path / "test")], check=True, timeout=30)

    def test_native_configuration_needs_no_physical_accessor(self):
        # This configuration deliberately declares neither the XLATE resolver
        # nor a physical accessor: cpu_emulation.h supplies only ReadMacInt*.
        native = r'''
#include <cstdint>
#include <cassert>
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
static uint8 ReadMacInt8(uint32 a) { return a & 255; }
'''
        with tempfile.TemporaryDirectory(prefix="repair-native-") as tmp:
            path = Path(tmp)
            (path / "test.cpp").write_text(native + readers + r'''
int main() {
    assert(rp_u8(0x12) == 0x12);
    assert(rp_u16(0x12) == 0x1213);
    assert(rp_u32(0x12) == 0x12131415);
}
''')
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Werror", "-DEMULATED_PPC=0",
                            str(path / "test.cpp"), "-o", str(path / "test")], check=True, timeout=120)
            subprocess.run([str(path / "test")], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
