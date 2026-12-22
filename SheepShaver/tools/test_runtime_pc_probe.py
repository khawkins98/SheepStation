"""Portable publication contract; does not certify live observer coverage."""
import pathlib
import subprocess
import tempfile
import unittest


class RuntimePCProbeTest(unittest.TestCase):
    def test_production_observer_lane_partition_and_shared_cap(self):
        header = pathlib.Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/ppc"
        production = (header / "ppc-cpu-observers.cpp").read_text()
        begin = "// RPC publishes host-only configuration once;"
        end = "// NS_PROBE_PC: dump registers/memory at specified guest PCs without recompilation."
        self.assertEqual(production.count(begin), 1)
        self.assertEqual(production.count(end), 1)
        observer = production.split(begin)[1].split(end)[0]
        # Keep the first comment's continuation valid in the extracted source.
        observer = begin + observer
        hpp = (header / "ppc-cpu-observers.hpp").read_text()
        enum_line = next(line for line in hpp.splitlines() if "enum RuntimePCLane" in line)
        source = r'''
#include "runtime_pc_probe.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
struct powerpc_registers { uint32_t gpr[32]; uint32_t lr; };
''' + enum_line + "\n" + observer + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    setenv("NS_RUNTIME_PC_PROBE", argv[1], 1);
    powerpc_registers regs = {};
    regs.gpr[2] = 0x12345678; regs.gpr[31] = 0; regs.lr = 0xabcdef00;
    const powerpc_registers before = regs;
    const bool enabled = strcmp(argv[1], "1") == 0;
    for (int i = 0; i < 3; ++i) {
        ns_runtime_pc_observe(&regs, 0x1000, (RuntimePCLane)i);
        assert(!s_runtime_pc_observed[i].load());
        assert(s_runtime_pc_lane_hits[i].load() == 0);
    }
    assert(ns_runtime_pc_publish(0x1000, 7) ==
           (enabled ? RuntimePCProbeRequest::ACCEPTED : RuntimePCProbeRequest::DISABLED));
    for (int i = 0; i < 3; ++i)
        ns_runtime_pc_observe(&regs, 0x2000, (RuntimePCLane)i);
    for (int i = 0; i < 18; ++i) {
        // Distinct high/low bits expose stale, constant or wrong-register output.
        regs.gpr[0] = 0x89abc000u + i;
        const powerpc_registers event_before = regs;
        ns_runtime_pc_observe(&regs, 0x1000, (RuntimePCLane)(i % 3));
        assert(memcmp(&event_before, &regs, sizeof(regs)) == 0);
    }
    regs.gpr[0] = before.gpr[0];
    assert(memcmp(&before, &regs, sizeof(regs)) == 0);
}
'''
        with tempfile.TemporaryDirectory(prefix="ns-runtime-pc-lanes-") as tmp:
            binary = pathlib.Path(tmp) / "test"
            subprocess.run(["c++", "-std=c++11", "-I", str(header),
                            "-x", "c++", "-", "-o", str(binary)],
                           input=source, text=True, check=True, timeout=120)
            off = subprocess.run([str(binary), "0"], capture_output=True, text=True, check=True, timeout=30)
            self.assertEqual(off.stderr, "")
            on = subprocess.run([str(binary), "1"], capture_output=True, text=True, check=True, timeout=30)
            lines = on.stderr.splitlines()
            rows = [line for line in lines if line.startswith("[RUNTIME-PC] nonce=")]
            self.assertEqual(len(rows), 16)
            self.assertTrue(all("r2=12345678" in row and "r31=00000000" in row for row in rows))
            self.assertEqual([row.rsplit(" r0=", 1)[-1] for row in rows],
                             [f"{0x89abc000 + i:08x}" for i in range(16)])
            for lane in ("original-native-entry", "existing-cached-exact-preexec", "uncached-preexec"):
                self.assertEqual(sum(line.startswith("[RUNTIME-PC-LIVE]") and
                                     f"lane={lane}" in line for line in lines), 1)
                self.assertIn(f"[RUNTIME-PC-LANE-SUM] nonce=00000007 lane={lane} observed=1 matches=6", lines)
            self.assertTrue(any("matches=18 cap=16 sink_failed=0" in line for line in lines))

    def test_one_shot_request(self):
        header = pathlib.Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/ppc"
        source = r'''
#include "runtime_pc_probe.h"
#include <cassert>
#include <thread>
int main() {
    RuntimePCProbeRequest request;
    assert(request.snapshot() == 0);
    assert(request.publish(false, 0x1000, 1) == RuntimePCProbeRequest::DISABLED);
    assert(request.publish(true, 0, 1) == RuntimePCProbeRequest::INVALID);
    assert(request.publish(true, 0x1001, 1) == RuntimePCProbeRequest::INVALID);
    assert(request.publish(true, 0x1000, 0) == RuntimePCProbeRequest::INVALID);
    assert(request.snapshot() == 0);
    std::thread a([&] { request.publish(true, 0x1000, 1); });
    std::thread b([&] { request.publish(true, 0x2000, 2); });
    a.join(); b.join();
    const auto result = request.snapshot();
    assert(result == 0x100001000ULL || result == 0x200002000ULL);
    assert(request.publish(true, 0x3000, 3) == RuntimePCProbeRequest::ALREADY_REGISTERED);
    assert(request.snapshot() == result);
}
'''
        with tempfile.TemporaryDirectory(prefix="ns-runtime-pc-probe-") as tmp:
            binary = pathlib.Path(tmp) / "test"
            subprocess.run(["c++", "-std=c++11", "-pthread", "-I", str(header),
                            "-x", "c++", "-", "-o", str(binary)],
                           input=source, text=True, check=True, timeout=120)
            subprocess.run([str(binary)], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
