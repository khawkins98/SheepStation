"""Compile the actual terminal observer, ring, and summary with read-only memory edges.

No emulator/guest assets. Tests drive production gate/lane/trigger bodies rather
than a second implementation of exception admission or chronological wrapping.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
OBSERVERS_HPP = Path(__file__).resolve().parents[2] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.hpp"
OBSERVERS = Path(__file__).resolve().parents[2] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp"


def function(source, name):
    match = re.search(r"^(?:static|bool|void|int)[^\n]*\b" + name + r"\([^;\n]*\)\s*\{", source, re.MULTILINE)
    if not match:
        raise AssertionError(f"production function missing: {name}")
    start = match.start()
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


PRELUDE = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <algorithm>
#include <thread>
using uint16=uint16_t; using uint32=uint32_t; using uint64=uint64_t;
struct powerpc_registers { uint32_t gpr[32]; };
static uint32_t app_words[2] = {0xffffffffu, 0xffffffffu};
static uint16_t opcode = 0x4e71;
static unsigned reads = 0;
static unsigned char guest_bytes[128] = {};
static void (*final_summary)() = nullptr;
static int fixture_atexit(void (*callback)()) { final_summary=callback; return 0; }
#define atexit fixture_atexit
static uint32_t ns_m18_zone_rdword(uint32_t address) {
    ++reads;
    return address==0x910 ? app_words[0] : address==0x914 ? app_words[1] : 0;
}
static bool ns_m18_ati_mode_read16(uint32_t, uint16_t *value) { ++reads; *value=opcode; return true; }
static bool ns_m18_ati_mode_read32(uint32_t, uint32_t *) { ++reads; return false; }
static uint32_t RAMBase=0;
static bool guest_range_ok(uint32_t, uint32_t, uint32_t) { return false; }
'''

DRIVER = r'''
static void observe(powerpc_registers &regs, uint32_t bpc) {
    const powerpc_registers before=regs;
    unsigned char memory_before[sizeof(guest_bytes)];
    memcpy(memory_before,guest_bytes,sizeof(guest_bytes));
    ns_m18_exit_shell_check(&regs,bpc);
    assert(!memcmp(&before,&regs,sizeof(regs)));
    assert(!memcmp(memory_before,guest_bytes,sizeof(guest_bytes)));
}
int main(int argc,char **argv) {
    assert(argc==2);
    powerpc_registers regs={};
    regs.gpr[6]=8; regs.gpr[7]=40; regs.gpr[24]=0x123456; regs.gpr[1]=0x45678;
    if(!strcmp(argv[1],"off")) {
        for(unsigned i=0;i<200;i++) observe(regs,0x6806d7cc);
        ns_m18_exit_exception_record(1,&regs,0x6806d7cc);
        ns_m18_exit_exception_dump(false); ns_m18_exit_exception_dump(true);
        for(unsigned i=0;i<20;i++) ns_m18_exit_exception_cpu_snapshot_request();
        assert(!reads && !s_exit_exception_total.load() && !s_exit_exception_epoch.load());
        assert(!s_exit_exception_cpu_dump_requested.load());
        assert(!final_summary);
        return 0;
    }
    if(!strcmp(argv[1],"cpu-before-arm")) {
        ns_m18_exit_exception_cpu_snapshot_request();
        assert(!reads && !s_exit_exception_cpu_dump_requested.load());
    }
    observe(regs,0); // Resolve the real gate but do not enter any observer lane.
    assert(final_summary && !reads && !s_exit_exception_total.load());
    if(!strcmp(argv[1],"vector-source")) {
        // The prepush producer is R6; R7 is deliberately inconsistent scratch.
        for(uint32_t ordinary: {0x28u,0x2cu,0xe028u,0xf02cu}) {
            regs.gpr[6]=ordinary; regs.gpr[7]=8;
            unsigned before=reads;
            ns_m18_exit_exception_record(1,&regs,0x6806d7cc);
            assert(reads==before && !s_exit_exception_total.load());
            observe(regs,0x6806d7cc);
            assert(!s_exit_shell_exceptions && !s_exit_exception_total.load());
        }
        regs.gpr[6]=0xe008; regs.gpr[7]=40; observe(regs,0x6806d7cc);
        regs.gpr[6]=0xf024; regs.gpr[7]=0; observe(regs,0x6806d7cc);
        NSExitExceptionContext records[32]={}; uint64_t total=0;
        assert(ns_m18_exit_exception_snapshot(records,total) && total==2);
        assert(records[0].vector==2 && records[0].r6==0xe008 && records[0].r7==40);
        assert(records[1].vector==9 && records[1].r6==0xf024 && records[1].r7==0);
        final_summary(); return 0;
    }
    if(!strcmp(argv[1],"cpu-disabled")) {
        for(unsigned i=0;i<20;i++) ns_m18_exit_exception_cpu_snapshot_request();
        assert(!reads && !s_exit_exception_cpu_dump_requested.load() && !s_exit_exception_dump_id.load());
        return 0;
    }
    if(!strcmp(argv[1],"cpu-empty") || !strcmp(argv[1],"cpu-before-arm")) {
        for(unsigned i=0;i<20;i++) ns_m18_exit_exception_cpu_snapshot_request();
        assert(!reads && s_exit_exception_cpu_dump_requested.load() && s_exit_exception_dump_id.load()==1);
        assert(!s_exit_exception_exit_requests.load());
        return 0;
    }
    if(!strcmp(argv[1],"cpu-busy")) {
        s_exit_exception_epoch.store(1);
        for(unsigned i=0;i<20;i++) ns_m18_exit_exception_cpu_snapshot_request();
        assert(!reads && s_exit_exception_snapshot_misses.load()==1 && s_exit_exception_dump_id.load()==1);
        assert(!s_exit_exception_exit_requests.load());
        return 0;
    }
    if(!strcmp(argv[1],"busy")) {
        s_exit_exception_epoch.store(1);
        final_summary();
        assert(s_exit_exception_snapshot_misses.load()==1);
        return 0;
    }
    if(!strcmp(argv[1],"empty")) { final_summary(); return 0; }
    if(!strcmp(argv[1],"concurrent")) {
        app_words[0]=0x0646696e; app_words[1]=0x64657200;
        std::atomic<bool> go{false}, done{false}, midpoint{false}, resume{false};
        std::thread writer([&]() {
            while(!go.load()) {}
            for(unsigned i=1;i<=10000;i++) {
                regs.gpr[7]=40; regs.gpr[24]=0x100000+i;
                regs.gpr[1]=0x200000+i; regs.gpr[6]=(i<<12)|8;
                ns_m18_exit_exception_record(i,&regs,0x6806d7cc);
                if(i==5000) { midpoint.store(true); while(!resume.load()) {} }
            }
            done.store(true);
        });
        go.store(true);
        unsigned coherent=0;
        do {
            NSExitExceptionContext records[32]={}; uint64_t total=0;
            if(!ns_m18_exit_exception_snapshot(records,total)) continue;
            ++coherent;
            uint64_t seqs[32]={}; unsigned count=0;
            for(const auto &record:records) if(record.seq) {
                seqs[count++]=record.seq;
                assert(record.fault_pc==0x100000+record.seq);
                assert(record.a7==0x200000+record.seq && record.r6==((record.seq<<12)|8));
                assert(record.vector==2 && record.r7==40 && record.bpc==0x6806d7cc);
            }
            assert(count==(total<32?total:32));
            std::sort(seqs,seqs+count);
            for(unsigned i=0;i<count;i++) assert(seqs[i]==total-count+1+i);
            if(midpoint.load() && total==5000) resume.store(true);
        } while(!done.load());
        writer.join();
        NSExitExceptionContext records[32]={}; uint64_t total=0;
        assert(ns_m18_exit_exception_snapshot(records,total) && total==10000);
        assert(coherent);
        final_summary(); return 0;
    }
    for(unsigned i=1;i<=140;i++) {
        regs.gpr[7]=40; regs.gpr[24]=0x100000+i;
        regs.gpr[1]=0x200000+i; regs.gpr[6]=(i<<12)|(4*((i%8)+2));
        if(i==129) { app_words[0]=0x0646696e; app_words[1]=0x64657200; }
        observe(regs,0x6806d7cc);
    }
    assert(s_exit_shell_exceptions==140 && s_exit_shell_exception_dropped==12);
    assert(s_exit_exception_total.load()==140);
    if(!strcmp(argv[1],"cpu-wrap")) {
        unsigned before=reads;
        std::thread callers[16];
        for(auto &caller:callers) caller=std::thread(ns_m18_exit_exception_cpu_snapshot_request);
        for(auto &caller:callers) caller.join();
        assert(reads==before && s_exit_exception_total.load()==140);
        assert(s_exit_exception_dump_id.load()==1 && !s_exit_exception_exit_requests.load());
    }
    for(uint32_t vector: {0u,4u,40u,44u,48u}) {
        regs.gpr[6]=vector; regs.gpr[7]=8; observe(regs,0x6806d7cc);
    }
    regs.gpr[6]=8;
    observe(regs,0x6806d7d0); // Correct arena, wrong frame-builder site.
    observe(regs,0x50300000); // Not the admitted DR arena.
    assert(s_exit_exception_total.load()==140);
    opcode=0xa9f4;
    for(unsigned i=0;i<20;i++) observe(regs,0x68067f80);
    assert(s_exit_shell_hits==20 && s_exit_exception_exit_requests.load()==20);
    final_summary();
    return 0;
}
'''


class AppExceptionTrail(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("clang++") or shutil.which("c++")
        if not compiler:
            raise RuntimeError("a C++ compiler is required for the production observer fixture")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        source = SOURCE.read_text() + "\n" + OBSERVERS_HPP.read_text() + "\n" + OBSERVERS.read_text()
        globals_ = source[source.index("static int s_exit_shell_trace_state"):
                          source.index("enum { NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL")]
        macros = "\n".join(line for line in source.splitlines() if line.startswith("#define NS_DR_ARENA_"))
        names = ["ns_dr_r24_live", "ns_m18_current_app_is_deus_ex", "ns_m18_is_terminal_exception_vector",
                 "ns_m18_exit_exception_record", "ns_m18_exit_exception_snapshot", "ns_m18_exit_exception_dump",
                 "ns_m18_exit_exception_cpu_snapshot_request",
                 "ns_m18_exit_shell_summary", "ns_m18_exit_shell_check"]
        fixture = root / "fixture.cpp"
        cls.fixture_source = PRELUDE + globals_ + macros + "\n" + "\n".join(function(source, name) for name in names) + DRIVER
        cls.compiler = compiler
        fixture.write_text(cls.fixture_source)
        cls.binary = root / "fixture"
        built = subprocess.run([compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror",
                                "-Wno-unused-variable", "-pthread", str(fixture), "-o", str(cls.binary)],
                               text=True, capture_output=True, timeout=60)
        if built.returncode:
            raise AssertionError(built.stderr)

    def run_fixture(self, mode, gate="1", on_cpu=None):
        env = dict(os.environ)
        env.pop("NS_M18_EXIT_TO_SHELL_TRACE", None)
        env.pop("NS_M18_EXIT_EXCEPTION_ON_CPU_SNAPSHOT", None)
        if gate is not None:
            env["NS_M18_EXIT_TO_SHELL_TRACE"] = gate
        if on_cpu is not None:
            env["NS_M18_EXIT_EXCEPTION_ON_CPU_SNAPSHOT"] = on_cpu
        result = subprocess.run([str(self.binary), mode], env=env, text=True,
                                capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "")
        return result.stderr.splitlines()

    def test_unarmed_has_no_reads_records_or_output(self):
        for gate in (None, "", "0", "00"):
            with self.subTest(gate=gate):
                self.assertEqual(self.run_fixture("off", gate), [])

    def test_bound_wrap_order_and_unknown_ownership_remain_separate_from_first128(self):
        lines = self.run_fixture("wrap")
        self.assertEqual(sum(line.startswith("[APP-TERMINAL-EXCEPTION]") for line in lines), 128)
        headers = [line for line in lines if line.startswith("[APP-EXCEPTION-TRAIL]")]
        self.assertEqual(len(headers), 9) # Eight bounded A9F4 snapshots and one final summary.
        rows = [line for line in lines if line.startswith("[APP-EXCEPTION-CONTEXT]")]
        self.assertEqual(len(rows), 9*32)
        for offset in range(0, len(rows), 32):
            chunk = rows[offset:offset+32]
            self.assertTrue(all(f"dump_id={offset//32+1} " in line for line in chunk))
            self.assertEqual([int(re.search(r"\bseq=(\d+)", line)[1]) for line in chunk], list(range(109,141)))
            self.assertTrue(all("ownership=UNKNOWN" in line for line in chunk))
            self.assertEqual(sum("name_hint=Finder-name" in line for line in chunk), 12)
            self.assertTrue(all("name_hint=unqualified" in line for line in chunk[:20]))
            for seq, line in zip(range(109,141), chunk):
                self.assertIn(f"fault_pc={0x100000+seq:08x}", line)
                self.assertIn(f"a7={0x200000+seq:08x}", line)
                self.assertIn(f"r6={(seq<<12)|(4*((seq%8)+2)):08x}", line)
        self.assertIn("total=140 wrapped=108 capture_dropped=0 exit_dump_dropped=12", headers[-1])
        self.assertIn("unknown_ownership=32", headers[-1])
        self.assertTrue(any("exception_dropped=12" in line and "positive_control=PASS" in line for line in lines))

    def test_busy_snapshot_refuses_instead_of_printing_mixed_contexts(self):
        lines = self.run_fixture("busy")
        self.assertTrue(any("snapshot=UNAVAILABLE reason=writer-active" in line for line in lines))
        self.assertFalse(any(line.startswith("[APP-EXCEPTION-CONTEXT]") for line in lines))
        self.assertTrue(any("positive_control=FAIL" in line for line in lines))

    def test_empty_trail_cannot_mint_dispatch_liveness(self):
        lines = self.run_fixture("empty")
        self.assertTrue(any("entries=0 total=0 wrapped=0" in line for line in lines))
        self.assertTrue(any("positive_control=FAIL" in line for line in lines))
        self.assertFalse(any(line.startswith("[APP-EXCEPTION-CONTEXT]") for line in lines))

    def test_concurrent_snapshot_never_joins_fields_from_different_records(self):
        lines = self.run_fixture("concurrent")
        self.assertTrue(any("total=10000 wrapped=9968" in line for line in lines))
        self.assertEqual(sum(line.startswith("[APP-EXCEPTION-CONTEXT]") for line in lines), 32)

    def test_prepush_r6_format_word_controls_admission_and_rendered_vector(self):
        lines = self.run_fixture("vector-source")
        first = [line for line in lines if line.startswith("[APP-TERMINAL-EXCEPTION]")]
        rows = [line for line in lines if line.startswith("[APP-EXCEPTION-CONTEXT]")]
        self.assertEqual([int(re.search(r"\bvector=(\d+)", line)[1]) for line in first], [2, 9])
        self.assertEqual([int(re.search(r"\bvector=(\d+)", line)[1]) for line in rows], [2, 9])
        self.assertTrue(all("vector_source=r6-format-vector-prepush" in line for line in first + rows))
        self.assertIn("r6=0000e008 r7=00000028", rows[0])
        self.assertIn("r6=0000f024 r7=00000000", rows[1])

    def test_stale_r7_admission_and_vector_mutations_are_rejected(self):
        changes = {
            "admission": ("ns_m18_is_terminal_exception_vector(r->gpr[6])",
                          "ns_m18_is_terminal_exception_vector(r->gpr[7])"),
            "vector": ("out.vector.store((r->gpr[6] & 0xffcu) / 4u)",
                       "out.vector.store((r->gpr[7] & 0xffcu) / 4u)"),
        }
        for name, (old, new) in changes.items():
            with self.subTest(mutation=name):
                self.assertIn(old, self.fixture_source)
                root = Path(self.temp.name)
                cpp, binary = root / (name + ".cpp"), root / name
                cpp.write_text(self.fixture_source.replace(old, new))
                built = subprocess.run([self.compiler, "-std=c++14", "-pthread", str(cpp), "-o", str(binary)],
                                       capture_output=True, text=True, timeout=30)
                self.assertEqual(built.returncode, 0, built.stderr)
                env = dict(os.environ, NS_M18_EXIT_TO_SHELL_TRACE="1")
                result = subprocess.run([str(binary), "vector-source"], env=env,
                                        capture_output=True, text=True, timeout=5)
                self.assertNotEqual(result.returncode, 0)

    def test_explicit_cpu_trigger_requires_both_flags_and_strict_opt_in(self):
        for on_cpu in (None, "", "0", "00", "true", "2"):
            with self.subTest(on_cpu=on_cpu):
                lines = self.run_fixture("cpu-disabled", on_cpu=on_cpu)
                self.assertFalse(any("[APP-EXCEPTION-" in line for line in lines))
        for gate in (None, "", "0", "00"):
            with self.subTest(trace=gate):
                self.assertEqual(self.run_fixture("off", gate, on_cpu="1"), [])

    def test_explicit_cpu_empty_and_early_requests_are_one_shot_without_guest_reads(self):
        for mode in ("cpu-empty", "cpu-before-arm"):
            with self.subTest(mode=mode):
                lines = self.run_fixture(mode, on_cpu="1")
                headers = [line for line in lines if line.startswith("[APP-EXCEPTION-TRAIL]")]
                self.assertEqual(len(headers), 1)
                self.assertIn("trigger=cpu-snapshot snapshot=CONSISTENT", headers[0])
                self.assertIn("entries=0 total=0 wrapped=0", headers[0])

    def test_explicit_cpu_busy_refusal_consumes_only_its_separate_allowance(self):
        lines = self.run_fixture("cpu-busy", on_cpu="1")
        headers = [line for line in lines if line.startswith("[APP-EXCEPTION-TRAIL]")]
        self.assertEqual(len(headers), 1)
        self.assertIn("trigger=cpu-snapshot snapshot=UNAVAILABLE reason=writer-active", headers[0])
        self.assertFalse(any(line.startswith("[APP-EXCEPTION-CONTEXT]") for line in lines))

    def test_explicit_cpu_concurrent_requests_preserve_a9f4_cap_and_unknown_ownership(self):
        lines = self.run_fixture("cpu-wrap", on_cpu="1")
        headers = [line for line in lines if line.startswith("[APP-EXCEPTION-TRAIL]")]
        self.assertEqual(len(headers), 10)
        self.assertEqual(sum("trigger=cpu-snapshot " in line for line in headers), 1)
        self.assertEqual(sum("trigger=a9f4 " in line for line in headers), 8)
        self.assertEqual(sum("trigger=summary " in line for line in headers), 1)
        rows = [line for line in lines if line.startswith("[APP-EXCEPTION-CONTEXT]") and "trigger=cpu-snapshot " in line]
        self.assertEqual([int(re.search(r"\bseq=(\d+)", line)[1]) for line in rows], list(range(109,141)))
        self.assertTrue(all("ownership=UNKNOWN" in line for line in rows))
        self.assertEqual(sum("name_hint=Finder-name" in line for line in rows), 12)
        self.assertIn("exit_dump_dropped=12", headers[-1])


if __name__ == "__main__":
    unittest.main()
