"""Source/build firewall for canonical instruction fetch and precise ISI."""

from pathlib import Path
import platform
import re
import signal
import subprocess
import tempfile
import unittest


SHEEPSHAVER = Path(__file__).resolve().parents[2]
SRC = SHEEPSHAVER / "src"
ENTRY = "guest_instruction_mmu_execute_live"
ISI_ENTRY = "guest_isi_live_execute"
ROUTE_REQUESTED = "guest_isi_live_route_requested"
ROUTE_AUTHORIZED = "guest_isi_live_route_authorized"
ROUTE_ENABLED = "guest_isi_live_route_enabled"
ROUTE_SEALED_AUTHORITY = "guest_isi_live_active_recipe"
TEST_SCOPE = "ns_opcode_test_v0227_instruction_mmu_scope_active"
A64_ROUTE_REQUESTED = "guest_instruction_jit_live_route_requested"
A64_ROUTE_ENABLED = "guest_instruction_jit_live_route_enabled"
A64_BEGIN = "guest_instruction_jit_live_begin"
A64_PROBE = "guest_instruction_jit_live_probe"
A64_FINALIZE = "guest_instruction_jit_live_finalize"
A64_DISCARD = "guest_instruction_jit_live_discard"
A64_COMPILE = "ppc_jit_aarch64_compile_canonical"


COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)


def code_only(text: str) -> str:
    """Drop comments. A firewall over CONSUMERS must not count prose: a design
    note that merely names an entry point is not a caller of it."""
    return COMMENT_RE.sub(" ", text)


def _end_of_function(text: str, start: int) -> int:
    """Index just past the closing brace of the definition at `start`."""
    open_brace = text.index("{", start)
    depth = 0
    for index in range(open_brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return index + 1
    raise AssertionError("unterminated function body at offset %d" % start)


class GuestInstructionMmuScopeTest(unittest.TestCase):

    def test_scalar_fatal_register_layout_and_fatal_only_placement(self):
        jit_hdr = (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-internal.h").read_text()
        jit = (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp").read_text()
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        for name, offset in (("msr", 1224), ("srr0", 1152), ("srr1", 1156),
                             ("lr", 1044), ("ctr", 1048), ("pc", 1052)):
            self.assertRegex(jit_hdr, rf"#define PPCR_{name.upper()}\s+{offset}\b")
            self.assertIn(f"offsetof(powerpc_registers, {name}) == {offset}", cpu)
        start = jit.index("static bool emit_canonical_scalar_terminator(")
        scalar = code_only(jit[start:_end_of_function(jit, start)])
        branch = scalar.index("uint32_t *to_slow3 = jit.emit.code_ptr; emit32(jit, 0);")
        fatal = scalar.index("&ppc_jit_canonical_scalar_fatal")
        emu = scalar.index("uint32_t *emu = jit.emit.code_ptr;")
        self.assertLess(scalar.index("ra_flush_all(jit);"), branch)
        for argument, name in ((3, "MSR"), (4, "SRR0"), (5, "SRR1")):
            load = f"a64_ldr_w_imm(jit.emit, {argument}, RSTATE, PPCR_{name});"
            self.assertEqual(scalar[branch:emu].count(load), 1)
            self.assertLess(branch, scalar.index(load, branch))
            self.assertLess(scalar.index(load, branch), fatal)
        self.assertLess(fatal, emu)
        for argument in ("a64_mov_reg(jit.emit, 6, RSTATE);",
                         "emit_load_imm32(jit, 7, (int32_t)op);"):
            self.assertEqual(scalar[branch:emu].count(argument), 1)
            self.assertLess(branch, scalar.index(argument, branch))
            self.assertLess(scalar.index(argument, branch), fatal)
        self.assertIn("offsetof(powerpc_registers, gpr) == 0", cpu)

    def test_scalar_fatal_reports_explicit_state_and_still_aborts(self):
        self.scalar_fatal_fixture(native=False)

    @unittest.skipUnless(platform.machine() in {"arm64", "aarch64"},
                         "native fatal seam requires AArch64")
    def test_scalar_fatal_native_seam_passes_live_cpu_state(self):
        self.scalar_fatal_fixture(native=True)

    @unittest.skipUnless(platform.machine() in {"arm64", "aarch64"},
                         "native history seam requires AArch64")
    def test_scalar_fatal_native_history_preserves_fault_arguments(self):
        self.scalar_fatal_fixture(native=True, history=True)

    def test_shutdown_history_phase_wrap_and_cpu_identity(self):
        fixture = r'''
#include <cassert>
#include <cstring>
#include <string>
#include <thread>
#include "ns_2337_shutdown_history.h"
static std::string dump(const ns2337::History &h, const ns2337::Snapshot *s) {
    FILE *f = tmpfile(); assert(f);
    h.dump(f, "fixture", s, 0x00ce8e48, 0x816c0000, 0x6805fff8);
    rewind(f); std::string result; char buffer[1024];
    while (size_t n = fread(buffer, 1, sizeof(buffer), f)) result.append(buffer, n);
    assert(!ferror(f)); fclose(f); return result;
}
int main() {
    assert(ns2337::enabled("1"));
    const char *disabled[] = {nullptr, "", "0", "true", "1x", "01", " 1"};
    for (const char *s : disabled)
        assert(!ns2337::enabled(s));
    ns2337::History h; ns2337::Snapshot s = {};
    s.cpu = 0x12345678; s.msr = 0x1030;
    for (unsigned i = 0; i < 32; ++i) s.gpr[i] = 0x1000 + i;
    const ns2337::Snapshot before = s;
    h.note(0, ns2337::MsrStore, s, 1, 2);
    h.note(1, ns2337::Srr0Store, s, 1, 2);
    h.note(2, ns2337::Event(-1), s, 1, 2);
    assert(h.count == 0 && h.before_shutdown == 2);
    assert(dump(h, nullptr).find("coverage=UNREACHED") != std::string::npos);
    for (unsigned i = 0; i < 260; ++i)
        h.note(2, ns2337::Event(i % ns2337::Events), s, i, 0x10000 + i, i + 9);
    assert(h.count == 260 && h.rows[4].sequence == 5 && h.rows[3].sequence == 260);
    assert(h.rows[4].state.gpr[31] == 0x101f && !memcmp(&s, &before, sizeof(s)));
    uint64_t total = 0; for (auto n : h.counts) total += n; assert(total == 260);
    // The fatal CPU differs from the last recorder. Its identity and registers
    // must remain explicit; history is never rebound to it by assumption.
    s.cpu = 0xabcdef12; s.gpr[3] = 0x68060000;
    std::string out = dump(h, &s);
    assert(out.find("retained=256 overwritten=4") != std::string::npos);
    assert(out.find("ROW n=1 ") == std::string::npos);
    assert(out.find("ROW n=5 ") != std::string::npos);
    assert(out.find("ROW n=260 ") != std::string::npos);
    assert(out.find("cpu=12345678") != std::string::npos);
    assert(out.find("FATAL cpu=abcdef12") != std::string::npos);
    assert(out.find("r3=68060000") != std::string::npos);
    assert(out.find("writer_ownership=UNMEASURED") != std::string::npos);
    // A timeout's drain thread can overlap the CPU writer. Each dump must
    // remain a complete, chronological snapshot, even while rows wrap.
    ns2337::History concurrent;
    std::thread writer([&] {
        for (unsigned i = 0; i < 5000; ++i) {
            concurrent.note_before_shutdown();
            concurrent.note(2, ns2337::MsrStore, before, i, i);
        }
    });
    for (unsigned i = 0; i < 100; ++i) {
        std::string snapshot = dump(concurrent, nullptr);
        assert(snapshot.find("END reason=fixture") != std::string::npos);
        const char *cursor = snapshot.c_str();
        unsigned long long previous = 0;
        while ((cursor = strstr(cursor, "ROW n="))) {
            unsigned long long n = 0;
            assert(sscanf(cursor, "ROW n=%llu", &n) == 1);
            assert(!previous || n == previous + 1);
            previous = n; ++cursor;
        }
    }
    writer.join();
    assert(concurrent.count == 5000 && concurrent.before_shutdown == 5000);
}
'''
        with tempfile.TemporaryDirectory(prefix="ss-shutdown-history-") as tmp:
            cpp, exe = Path(tmp) / "history.cpp", Path(tmp) / "history"
            cpp.write_text(fixture)
            subprocess.run(["c++", "-std=c++11", "-pthread", "-Wall", "-Wextra", "-Werror",
                            "-I", str(SRC / "include"), str(cpp), "-o", str(exe)],
                           check=True, capture_output=True, text=True, timeout=30)
            subprocess.run([str(exe)], check=True, capture_output=True, timeout=10)

    def scalar_fatal_fixture(self, native, history=False):
        # Compile the production fatal helper and exact emitted fatal arm. The
        # independent state image uses the register ABI pinned by CPU assertions;
        # executing its A64 loads catches swapped arguments and truncated words.
        jit_dir = SRC / "kpx_cpu/src/cpu/jit/aarch64"
        jit_hdr = (jit_dir / "ppc-jit-internal.h").read_text()
        jit_canon = (jit_dir / "ppc-jit-canonical.cpp").read_text()
        jit_ra = (jit_dir / "ppc-jit-ra.cpp").read_text()
        definitions = ["static int s_jit_imm32_lo0_opt = -1;"]
        for src_text, signature in (
            (jit_ra, r"static inline bool jit_imm32_lo0_opt_enabled\([^;{]+\)\s*\{"),
            (jit_ra, r"void emit_load_imm64\([^;{]+\)\s*\{"),
            (jit_ra, r"void emit_load_imm32\([^;{]+\)\s*\{"),
            (jit_canon, r'extern "C" void ppc_jit_canonical_scalar_fatal\([^;{]+\)\s*\{'),
        ):
            match = re.search(signature, src_text)
            self.assertIsNotNone(match, signature)
            definitions.append(src_text[match.start():_end_of_function(src_text, match.start())])
        defines = "\n".join(re.findall(
            r"^#define (?:RSTATE|PPCR_MSR|PPCR_SRR0|PPCR_SRR1|PPCR_PC|PPCR_LR|PPCR_CTR)\s+\d+", jit_hdr, re.M))
        defines += "\n" + re.search(r"^#define PPCR_GPR\(n\).+$", jit_hdr, re.M).group(0)
        start = jit_canon.index("/* Fatal/unknown classifier result. */")
        seam = jit_canon[start:jit_canon.index("uint32_t *emu = jit.emit.code_ptr;", start)]
        fixture = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/resource.h>
#if defined(__APPLE__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#endif
#include "ppc-codegen-aarch64.h"
#define SHEEPSHAVER 1
#include "ns_2337_shutdown_history.h"
struct JitCompilerState {
    A64EmitContext emit;
};
static inline void emit32(JitCompilerState &jit, uint32_t insn) {
    a64_emit32(jit.emit, insn);
}
extern "C" { uint8_t ns_m18_2337_history_on = HISTORY_ENABLED; }
static uint32_t expected_msr;
static const void *expected_state;
extern "C" void ns_m18_2337_history_fatal(const void *state, uint32_t pc,
                                         uint32_t op, uint32_t ea) {
    const uint32_t *r = static_cast<const uint32_t *>(state);
    assert(state == expected_state && pc == 0x00ce8e48 && op == 0x816c0000);
    assert(ea == 0x6805fff8 && r[1224 / 4] == expected_msr);
    assert(r[1152 / 4] == 0x12345678 && r[1156 / 4] == 0x89abcdef);
    fputs("[2337-HISTORY-FIXTURE] owner/op/ea VERIFIED\n", stderr);
}
DEFINES
DEFINITIONS
int main(int argc, char **argv) {
    struct rlimit no_core = {0, 0};
    assert(setrlimit(RLIMIT_CORE, &no_core) == 0);
    assert(argc == 4);
    const uint32_t msr = strtoul(argv[1], nullptr, 16);
    expected_msr = msr;
    alignas(16) uint32_t state[400] = {};
    for (unsigned i = 0; i < 32; ++i) state[i] = 0x90000000u + i;
    state[3] = 0x68060000;
    state[12] = 0x6805fff8;
    state[1044 / 4] = 0x8badf00d;
    state[1048 / 4] = 0xfed01234;
    state[1052 / 4] = 0x0badcafe;
    state[1224 / 4] = msr;
    state[1152 / 4] = 0x12345678;
    state[1156 / 4] = 0x89abcdef;
    expected_state = state;
    printf("[FIXTURE-RSTATE] %llx\n", (unsigned long long)(uintptr_t)state);
    fflush(stdout);
    if (argv[2][0] == '0')
        ppc_jit_canonical_scalar_fatal(0x00ce8e48, 0x6805fff8, 4,
                                     msr, 0x12345678, 0x89abcdef,
                                     argv[3][0] == '1' ? nullptr : state, 0x816c0000);
    int flags = MAP_PRIVATE | MAP_ANON;
#if defined(__APPLE__) && defined(__aarch64__)
    flags |= MAP_JIT;
    pthread_jit_write_protect_np(0);
#endif
    void *code = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                      flags, -1, 0);
    assert(code != MAP_FAILED);
    JitCompilerState jit{};
    jit.emit.code_ptr = static_cast<uint32_t *>(code);
    // Use the production register convention at the fatal edge. There is no
    // return: the unchanged helper aborts this isolated fixture process.
    a64_mov_reg(jit.emit, RSTATE, 0);
    emit_load_imm32(jit, 21, 0x6805fff8);
    const uint32_t pc = 0x00ce8e48, width = 4, op = 0x816c0000;
    (void)op;
SEAM
#if defined(__APPLE__) && defined(__aarch64__)
    sys_icache_invalidate(code, reinterpret_cast<char *>(jit.emit.code_ptr) -
                               static_cast<char *>(code));
    pthread_jit_write_protect_np(1);
#else
    __builtin___clear_cache(static_cast<char *>(code),
                            reinterpret_cast<char *>(jit.emit.code_ptr));
#endif
    reinterpret_cast<void (*)(void *)>(code)(state);
    return 1;
}
'''
        fixture = fixture.replace("HISTORY_ENABLED", str(int(history))).replace("DEFINES", defines).replace(
            "DEFINITIONS", "\n".join(definitions)).replace("SEAM", seam)
        with tempfile.TemporaryDirectory(prefix="ss-scalar-fatal-") as tmp:
            cpp, exe = Path(tmp) / "fatal.cpp", Path(tmp) / "fatal"
            cpp.write_text(fixture)
            build = subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                                    "-I", str(jit_dir), "-I", str(SRC / "include"),
                                    str(cpp), "-o", str(exe)],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            for msr in ("00001000", "00001030", "fedcba98"):
                for missing in ((False,) if native else (False, True)):
                    with self.subTest(native=native, msr=msr, missing=missing):
                        result = subprocess.run([str(exe), msr, str(int(native)), str(int(missing))],
                                                capture_output=True, text=True, timeout=10)
                        self.assertEqual(result.returncode, -signal.SIGABRT, result.stderr)
                        expected = (
                            ("[2337-HISTORY-FIXTURE] owner/op/ea VERIFIED\n" if history else "") +
                            "[GUEST-IJIT] FATAL scalar realm pc=00ce8e48 ea=6805fff8 width=4 "
                            f"msr={msr} srr0=12345678 srr1=89abcdef\n")
                        if missing:
                            expected += ("[GUEST-IJIT] FATAL-STATE UNAVAILABLE "
                                         "reason=null-RSTATE compiled_op=816c0000\n")
                        else:
                            address = result.stdout.strip().removeprefix("[FIXTURE-RSTATE] ")
                            self.assertRegex(address, r"^[0-9a-f]+$")
                            expected += (f"[GUEST-IJIT] FATAL-STATE state={address} "
                                         "compiled_op=816c0000 state_pc=0badcafe lr=8badf00d "
                                         "ctr=fed01234 scope=flushed-RSTATE-low32 producer=UNMEASURED\n")
                            for i in range(32):
                                value = {3: 0x68060000, 12: 0x6805fff8}.get(i, 0x90000000 + i)
                                expected += f"[GUEST-IJIT] FATAL-GPR r{i}={value:08x}\n"
                        self.assertEqual(result.stderr, expected)

    def test_arena_realm_caller_populates_route_neutral_authority(self):
        implementation = (SRC / "kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
        self.assertIn("NsPpcCanonicalDataAuthority(", implementation)
        self.assertIn("request.arena_context = NsPpcIsArenaInstruction(", implementation)
        self.assertIn("NsPpcArenaMmu32ModeSnapshot(", implementation)
        self.assertIn("request.arena_mmu32_available = arena_mode.available", implementation)
        self.assertIn("request.arena_mmu32_enabled = arena_mode.enabled", implementation)
        self.assertIn("request.logical_ready = ns_m18_natmem_logical_base != 0", implementation)
    def source_files_containing(self, pattern: re.Pattern[str]) -> set[str]:
        matches: set[str] = set()
        for path in SRC.rglob("*"):
            if path.suffix not in {".c", ".cpp", ".h", ".hpp"}:
                continue
            try:
                source = path.read_text(encoding="utf-8", errors="replace")
            except FileNotFoundError:
                # Autoconf creates and removes conftest sources while shared
                # builds run; those transient files are not repository users.
                continue
            if pattern.search(code_only(source)):
                matches.add(path.relative_to(SRC).as_posix())
        return matches

    def test_live_transaction_remains_behind_private_isi_authority(self):
        # #1070's CPU consumer must use the combined preflight/fetch/ISI operation;
        # it may not call the lower live transaction and manufacture delivery.
        users = self.source_files_containing(
            re.compile(r"\b" + ENTRY + r"\s*\(")
        )
        self.assertEqual(
            users,
            {
                "include/guest_address.hpp",
                "include/guest_instruction_mmu_live.hpp",
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_instruction_mmu_live.cpp",
                "machine/tests/test_guest_isi_live.cpp",
                "machine/tests/test_guest_instruction_jit_live.cpp",
                "machine/tests/test_guest_instruction_mmu_live.cpp",
            },
        )

    def test_public_live_header_still_is_not_imported_by_execution_engines(self):
        includers = self.source_files_containing(
            re.compile(r'#include\s+["<]guest_instruction_mmu_live\.hpp[">]')
        )
        self.assertEqual(
            includers,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_instruction_mmu_live.cpp",
                "machine/tests/test_guest_instruction_mmu_live.cpp",
            },
        )

    def test_private_isi_facade_has_exactly_one_production_consumer(self):
        users = self.source_files_containing(
            re.compile(r"\b" + ISI_ENTRY + r"\b")
        )
        self.assertEqual(
            users,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_isi_live.h",
                "kpx_cpu/guest_instruction_jit_live.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
                "machine/tests/test_guest_instruction_jit_live.cpp",
                "machine/tests/test_guest_isi_live.cpp",
            },
        )

        includers = self.source_files_containing(
            re.compile(r'#include\s+["<][^">]*guest_isi_live\.h[">]')
        )
        self.assertEqual(
            includers,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_instruction_jit_live.h",
                "kpx_cpu/sheepshaver_glue.cpp",
                "kpx_cpu/sheepshaver_glue_tests.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
                "machine/tests/test_guest_isi_live.cpp",
            },
        )

        production = {
            path for path in users
            if path not in {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_isi_live.h",
                "kpx_cpu/guest_instruction_jit_live.cpp",
                "machine/tests/test_guest_instruction_jit_live.cpp",
                "machine/tests/test_guest_isi_live.cpp",
            }
        }
        self.assertEqual(
            production,
            {"kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"},
        )

    def test_test_authority_is_query_only_and_lexically_owned(self):
        users = self.source_files_containing(re.compile(r"\b" + TEST_SCOPE + r"\b"))
        self.assertEqual(
            users,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/opcode_test_authority.h",
                "kpx_cpu/sheepshaver_glue_tests.cpp",
                "machine/tests/test_guest_isi_live.cpp",
                "machine/tests/test_guest_instruction_jit_live.cpp",
                # A read, in a diagnostic fprintf on the native-vector
                # admission line. Query-only is the rule this test names, and
                # a reader is what it permits; the writer set is pinned below.
                "kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
                # An abort()ing link stub in a standalone machine test, so the
                # scope can never read true there.
                "machine/tests/test_subpage_physical.cpp",
            },
        )

        header = (SRC / "kpx_cpu/opcode_test_authority.h").read_text(encoding="utf-8")
        self.assertIn(f"bool {TEST_SCOPE}(void);", header)
        self.assertNotRegex(header, re.compile(r"\b(set|install|enter|leave).*instruction", re.I))

        glue = (SRC / "kpx_cpu/sheepshaver_glue_tests.cpp").read_text(encoding="utf-8")
        # The backing bit and both writes remain translation-unit private. The
        # public surface is the const query above, never an authority setter.
        self.assertRegex(
            glue,
            re.compile(
                r"static\s+thread_local\s+bool\s+"
                r"s_opcode_test_v0227_instruction_mmu_scope\s*=\s*false\s*;"
            ),
        )
        # Two RAII writers, not one: the data-MMU scope also opens the
        # instruction lease for the native-vector store-authority and
        # native-cache cases, because publication activates canonical
        # instruction fetch too. Both are still lexically private classes in
        # this TU, and the counts below are what stops a THIRD appearing.
        self.assertEqual(
            len(re.findall(r"s_opcode_test_v0227_instruction_mmu_scope\s*=\s*true\s*;", glue)),
            2,
        )
        self.assertEqual(
            len(re.findall(r"s_opcode_test_v0227_instruction_mmu_scope\s*=\s*false\s*;", glue)),
            3,  # declaration plus one RAII destructor per writer
        )
        # Each writer must be a class with a destructor, so every set true has a
        # scope-exit clear; a bare assignment would satisfy the counts above.
        for writer in ("NsOpcodeTestV0227InstructionMmuScope",
                       "NsOpcodeTestV0227DataMmuScope"):
            self.assertRegex(glue, re.compile(r"class\s+" + writer + r"\b"))
            self.assertRegex(glue, re.compile(r"~" + writer + r"\s*\("))

        # The lexical writer is constructible at exactly one callsite, inside
        # the already-validated single-vector fixture. Merely declaring a safe
        # RAII type is vacuous if the harness never enters it; allowing another
        # construction site would turn a test lease into reusable authority.
        constructions = re.findall(
            r"(?m)^\s*NsOpcodeTestV0227InstructionMmuScope\s+"
            r"([A-Za-z_]\w*)\s*\(",
            glue,
        )
        self.assertEqual(constructions, ["scope"])
        self.assertEqual(glue.count("ns_test_instruction_mmu_parse_request("), 2)
        self.assertIn('? "10012ff8" : "10012120"', glue)

        vector_start = glue.index("static bool ns_run_one_vector(const char *hex)")
        vector_end = glue.index("bool ns_run_opcode_test(void)", vector_start)
        vector = glue[vector_start:vector_end]
        route_start = vector.index("if (instruction_mmu_fixture.requested) {")
        route_end = vector.index("if (data_mmu_fixture.requested) {", route_start)
        route = vector[route_start:route_end]
        self.assertIn(
            "NsOpcodeTestV0227InstructionMmuScope scope(\n"
            "\t\t\t\tinstruction_mmu_fixture);",
            route,
        )
        self.assertIn("instruction_mmu_fixture.scope_entered = scope.armed()", route)
        # The arena-source fixture deliberately performs one producer plus
        # three named controls under the same lexical lease. The authority
        # fixture adds two same-PC dispatches to prove fresh/cache ownership.
        # Pin every entry expression so another reusable execution route cannot
        # hide in this test-only authority scope.
        execute_entries = re.findall(r"cpu->execute\(([^;]+)\);", route)
        self.assertEqual(
            execute_entries,
            [
                "instruction_mmu_fixture.scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20 ? 0x68061474u : instruction_mmu_fixture.ea",
                "instruction_mmu_fixture.ea",
                "instruction_mmu_fixture.ea",
                "RAMBase + 0x700u",
                "RAMBase + 0x700u",
                "0x68061474u",
            ],
        )
        self.assertLess(
            route.index("NsOpcodeTestV0227InstructionMmuScope scope("),
            route.index("cpu->execute("),
        )
        self.assertLess(
            route.rindex("cpu->execute("),
            route.index("ns_test_instruction_mmu_write_sidecar("),
        )

    def test_route_gate_uses_exact_env_intent_and_sealed_authority(self):
        implementation = (SRC / "kpx_cpu/guest_isi_live.cpp").read_text(encoding="utf-8")
        self.assertIn('getenv("NS_GUEST_INSTRUCTION_MMU")', implementation)
        self.assertRegex(
            implementation,
            re.compile(r"strcmp\s*\(\s*value\s*,\s*\"1\"\s*\)\s*==\s*0"),
        )
        self.assertIn("RomCompatIsV0227()", implementation)
        self.assertIn(f"{TEST_SCOPE}()", implementation)
        self.assertNotIn('MachineEnvFlag("NS_GUEST_INSTRUCTION_MMU")', implementation)
        # 4919cd5ba moved the sealed identity test one level down, into the
        # per-ROM recipe selector, and left guest_isi_live_route_authorized as a
        # pure derivation of it. The invariant did not change, so the assertions
        # follow the predicate rather than being dropped: authorization is still
        # exact-ROM identity plus the lexically owned test scope, and NULL still
        # means refuse.
        authorized_body = implementation[
            implementation.index("bool " + ROUTE_AUTHORIZED):
        ]
        authorized_body = authorized_body[:authorized_body.index("\n}") + 2]
        self.assertIn(ROUTE_SEALED_AUTHORITY + "() != NULL", authorized_body)
        self.assertNotIn("RomCompat", authorized_body)

        sealed_body = implementation[
            implementation.index("*" + ROUTE_SEALED_AUTHORITY + "(void)"):
        ]
        sealed_body = sealed_body[:sealed_body.index("\n}") + 2]
        self.assertIn("RomCompatIsV0227()", sealed_body)
        self.assertIn("return &kIsiRecipeV0227;", sealed_body)
        self.assertIn("if (RomCompatIsV0228())", sealed_body)
        self.assertIn("return &kIsiRecipeV0228;", sealed_body)
        self.assertIn("RomCompatIsV0213() && ns_m18_natmem_logical_base != 0", sealed_body)
        self.assertIn("ns_m18_packed_translation_active != 0", sealed_body)
        self.assertIn(TEST_SCOPE + "()", sealed_body)
        self.assertIn("return NULL;", sealed_body)
        enabled_body = implementation[
            implementation.index("bool " + ROUTE_ENABLED):
        ]
        enabled_body = enabled_body[:enabled_body.index("\n}") + 2]
        self.assertIn(ROUTE_REQUESTED + "() ||", enabled_body)
        self.assertIn("ns_m18_vm_shadow_active_flag != 0", enabled_body)
        self.assertIn(ROUTE_AUTHORIZED + "()", enabled_body)

        requested_users = self.source_files_containing(
            re.compile(r"\b" + ROUTE_REQUESTED + r"\b")
        )
        enabled_users = self.source_files_containing(
            re.compile(r"\b" + ROUTE_ENABLED + r"\b")
        )
        authorized_users = self.source_files_containing(
            re.compile(r"\b" + ROUTE_AUTHORIZED + r"\b")
        )
        self.assertEqual(
            requested_users,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_isi_live.h",
                "kpx_cpu/sheepshaver_glue.cpp",
                "kpx_cpu/sheepshaver_glue_tests.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
                # WP3 Stage 3 offline fixture (#3116): defines a stub that returns
                # false; it is compiled only by check-wp3-stage3, never linked
                # into SheepShaver, so it is not a production route caller.
                "machine/wp3-stage3/entry.cpp",
                # rfi-latch hook-parity fixture (#3244): names the gate only as a string
                # in its set_msr_architectural call table; never linked into SheepShaver.
                "machine/tests/test_ns_wp3_rfi_latch.cpp",
            },
        )
        self.assertEqual(
            authorized_users,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_isi_live.h",
                "kpx_cpu/sheepshaver_glue_tests.cpp",
                "machine/tests/test_guest_isi_live.cpp",
            },
        )
        self.assertEqual(
            enabled_users,
            {
                "kpx_cpu/guest_isi_live.cpp",
                "kpx_cpu/guest_isi_live.h",
                "kpx_cpu/guest_instruction_jit_live.cpp",
                "kpx_cpu/sheepshaver_glue_tests.cpp",
                "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
                "machine/tests/test_guest_instruction_jit_live.cpp",
            },
        )
        allowed_route_files = {
            "kpx_cpu/guest_isi_live.cpp",
            "kpx_cpu/guest_isi_live.h",
            "kpx_cpu/guest_instruction_jit_live.cpp",
            "kpx_cpu/sheepshaver_glue.cpp",
            "kpx_cpu/sheepshaver_glue_tests.cpp",
            "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
            "kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
            "machine/tests/test_guest_isi_live.cpp",
            "machine/tests/test_guest_instruction_jit_live.cpp",
            # Unlinked WP3 Stage 3 fixture stub (#3116); see the set above.
            "machine/wp3-stage3/entry.cpp",
            # rfi-latch hook-parity fixture (#3244); names the gate only as a string.
            "machine/tests/test_ns_wp3_rfi_latch.cpp",
        }
        self.assertTrue(requested_users)
        self.assertTrue(enabled_users)
        self.assertTrue(authorized_users)
        self.assertLessEqual(requested_users, allowed_route_files)
        self.assertLessEqual(enabled_users, allowed_route_files)
        self.assertLessEqual(authorized_users, allowed_route_files)

        # No native compiler/decode/host-service file may acquire the primary
        # route gate. The A64 compiler receives only a private session callback.
        forbidden = {
            "kpx_cpu/src/cpu/ppc/ppc-jit.cpp",
            "kpx_cpu/src/cpu/ppc/ppc-decode.cpp",
            "kpx_cpu/src/cpu/ppc/ppc-translate.cpp",
        }
        self.assertTrue(
            forbidden.isdisjoint(
                requested_users | authorized_users | enabled_users
            )
        )

    def test_one_step_route_dominates_caches_and_has_no_raw_failure_fallback(self):
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text(encoding="utf-8")
        execute_start = cpu.index("void powerpc_cpu::execute(uint32 entry)")
        execute_end = cpu.index("void powerpc_cpu::execute()", execute_start)
        body = cpu[execute_start:execute_end]

        a64_bypass = body.index("if (guest_instruction_jit_route &&")
        self.assertIn("ns_m18_instruction_arena_pc((uint32)pc())", body[a64_bypass:])
        bypass = body.index(
            "if (guest_isi_fetch_route || ns_m18_vm_shadow_active_flag != 0)\n"
            "\t\tgoto do_interpret;"
        )
        cached_dispatch = body.index("#if PPC_DECODE_CACHE || PPC_ENABLE_JIT")
        self.assertLess(a64_bypass, bypass)
        self.assertLess(bypass, cached_dispatch)
        self.assertIn("guest_isi_live_execute(request)", body)
        self.assertEqual(body.count("guest_isi_live_execute("), 1)
        self.assertIn("const uint32 le_fetch_xor = le_insn ? 4u : 0u;", body)
        self.assertIn("const uint32 fetch_ea = fetch_pc ^ le_fetch_xor;", body)
        self.assertIn("guest_isi_completed_opcode(outcome, fetch_ea, &opcode)", body)
        self.assertIn("guest_isi_fault_plan_valid(outcome, fetch_pc, fetch_ea)", body)

        # The legacy fetch remains solely in the explicit gate-off branch. All
        # non-Completed/non-FaultPrepared canonical outcomes terminate loudly.
        # (Foreign-SDR1 host-tail fix: an S1a-armed low PC reads only through
        # ns_s1_fetch_word; every other PC keeps the single legacy read.)
        self.assertRegex(
            body,
            re.compile(r"\}\s*else\s*\n#endif\n\s*\{\s*\n#ifdef SHEEPSHAVER\n(?:\s*/\*(?:(?!\*/).)*\*/\n)*"
                       r"\s*const uint32 raw_fetch_ea = \(uint32\)pc\(\) \^ le_fetch_xor;\n"
                       r"\s*if \(__builtin_expect\(ns_s1_low_armed != 0, 0\) && raw_fetch_ea < s1::LOW_END\)\n"
                       r"\s*opcode = ns_s1_fetch_word\(raw_fetch_ea, \(uint32\)regs\(\)\.msr\);\n"
                       r"\s*else\n\s*opcode\s*=\s*vm_read_memory_4\(raw_fetch_ea\);", re.S),
        )
        failure = body.index("[GUEST-ISI] canonical fetch failed")
        self.assertLess(failure, body.index("abort();", failure))
        self.assertNotIn("vm_read_memory_4", body[failure:body.index("abort();", failure)])

        # Handler PC is the publication marker and therefore must be last in
        # the shared exception-entry applier called by guest_isi_apply_plan.
        apply_start = cpu.index("static void guest_isi_apply_plan(")
        apply_end = cpu.index("} // anonymous namespace", apply_start)
        apply = cpu[apply_start:apply_end]
        self.assertIn("cpu->apply_exception_entry(", apply)
        self.assertIn("ExcEntryPlan::with_sprg_save(", apply)
        execute = (SRC / "kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text(encoding="utf-8")
        applier_start = execute.index("void powerpc_cpu::apply_exception_entry(")
        applier_end = execute.index("\n}", applier_start) + 2
        applier = execute[applier_start:applier_end]
        publish = applier.index("sprg_reg(1) = plan.sprg1;")
        ordered = [
            applier.index("sprg_reg(2) = plan.sprg2;", publish),
            applier.index("srr0_reg() = plan.entry.srr0;", publish),
            applier.index("srr1_reg() = plan.entry.srr1;", publish),
            applier.index("set_msr_architectural(plan.entry.msr);", publish),
            applier.index("pc() = plan.entry.pc;", publish),
        ]
        self.assertEqual(ordered, sorted(ordered))

    def test_a64_intent_session_and_compiler_authority_are_private(self):
        live = (SRC / "kpx_cpu/guest_instruction_jit_live.cpp").read_text(
            encoding="utf-8"
        )
        self.assertIn('getenv("NS_GUEST_INSTRUCTION_A64")', live)
        self.assertRegex(
            live, re.compile(r'\bstrcmp\s*\(\s*value\s*,\s*"1"\s*\)\s*==\s*0')
        )
        self.assertNotIn('MachineEnvFlag("NS_GUEST_INSTRUCTION_A64")', live)
        enabled_body = live[live.index("bool " + A64_ROUTE_ENABLED + "_slow"):]
        enabled_body = enabled_body[:enabled_body.index("\n}") + 2]
        self.assertIn("const bool req = " + A64_ROUTE_REQUESTED + "();", enabled_body)
        self.assertIn("if (!req)\n\t\tg_guest_instruction_jit_live_route_ready = 1;", enabled_body)
        self.assertIn("req || ns_m18_vm_shadow_active_flag != 0", enabled_body)
        self.assertIn(ROUTE_ENABLED + "()", enabled_body)
        header = (SRC / "kpx_cpu/guest_instruction_jit_live.h").read_text(
            encoding="utf-8"
        )
        fast_body = header[header.index("bool " + A64_ROUTE_ENABLED + "(void)"):]
        fast_body = fast_body[:fast_body.index("\n}") + 2]
        self.assertIn("g_guest_instruction_jit_live_route_ready != 0", fast_body)
        self.assertIn("ns_m18_vm_shadow_active_flag == 0", fast_body)
        self.assertIn(A64_ROUTE_ENABLED + "_slow()", fast_body)

        requested = self.source_files_containing(
            re.compile(r"\b" + A64_ROUTE_REQUESTED + r"\b")
        )
        enabled = self.source_files_containing(
            re.compile(r"\b" + A64_ROUTE_ENABLED + r"\b")
        )
        begin = self.source_files_containing(re.compile(r"\b" + A64_BEGIN + r"\b"))
        probe = self.source_files_containing(re.compile(r"\b" + A64_PROBE + r"\b"))
        finalize = self.source_files_containing(
            re.compile(r"\b" + A64_FINALIZE + r"\b")
        )
        compile_users = self.source_files_containing(
            re.compile(r"\b" + A64_COMPILE + r"\b")
        )
        self.assertEqual(
            requested,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/guest_instruction_jit_live.h",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        self.assertEqual(
            enabled,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/guest_instruction_jit_live.h",
             "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        self.assertEqual(
            begin,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/guest_instruction_jit_live.h",
             "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        self.assertEqual(
            finalize,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/guest_instruction_jit_live.h",
             "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-fixtures.cpp",
             "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        # ppc-jit-fixtures.cpp is on that list for exactly one reason: the
        # NS_TEST_ROUTING_BOUND opcode-harness fixture finalizes the session it
        # was handed. File granularity cannot say that, so pin it here --
        # otherwise the canonical emitter itself could start finalizing (i.e.
        # sealing its own intent session) and this set would not move.
        jit_source = (
            SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-fixtures.cpp"
        ).read_text(encoding="utf-8")
        fixture_start = jit_source.index("void ppc_jit_routing_bound_run(")
        fixture_end = _end_of_function(jit_source, fixture_start)
        fixture = jit_source[fixture_start:fixture_end]
        self.assertEqual(code_only(jit_source).count(A64_FINALIZE), 1)
        self.assertIn(A64_FINALIZE, fixture)
        self.assertEqual(
            probe,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/guest_instruction_jit_live.h",
             "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        self.assertEqual(
            compile_users,
            {"kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp",
             "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-fixtures.cpp",
             "kpx_cpu/src/cpu/jit/aarch64/ppc-jit.h",
             "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"},
        )

        includers = self.source_files_containing(
            re.compile(r'#include\s+["<][^">]*guest_instruction_jit_live\.h[">]')
        )
        self.assertEqual(
            includers,
            {"kpx_cpu/guest_instruction_jit_live.cpp",
             "kpx_cpu/sheepshaver_glue.cpp",
             "kpx_cpu/sheepshaver_glue_tests.cpp",
             "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-internal.h",
             "kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp",
             "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
             "machine/tests/test_guest_instruction_jit_live.cpp"},
        )
        # fd47af7ca gave the glue the include so the #1151 native-cache fixture
        # can WRITE OUT the cache counters it is measuring. Including the header
        # is not holding a session, so pin the difference rather than accept the
        # file wholesale: the glue and its extracted test TU may name the
        # read-only observation calls and none of the session lifecycle.
        for glue_name in ("kpx_cpu/sheepshaver_glue.cpp",
                          "kpx_cpu/sheepshaver_glue_tests.cpp"):
            glue_code = code_only((SRC / glue_name).read_text(encoding="utf-8"))
            for entry in (A64_BEGIN, A64_PROBE, A64_FINALIZE, A64_DISCARD,
                          A64_COMPILE, "GuestInstructionJitLiveSession"):
                self.assertNotIn(entry, glue_code, f"{glue_name}: {entry}")

    def test_canonical_a64_emitter_has_no_raw_fetch_or_publication(self):
        implementation = (
            SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp"
        ).read_text(encoding="utf-8")
        start = implementation.index(
            "ppc_jit_aarch64_compile_canonical("
        )
        # Stop at the emitter's closing brace, not at the file's trailing
        # #endif. The old end marker swept in everything defined after the
        # emitter -- today that is ppc_jit_routing_bound_run, the NS_TEST_
        # ROUTING_BOUND opcode-harness fixture, whose deliberate jit_fetch_ptr
        # extent probe then read as raw fetch inside the canonical emitter. It
        # also cut the other way: every assertIn below could be satisfied by
        # text anywhere later in the file, so this narrows the check as well.
        end = _end_of_function(implementation, start)
        body = implementation[start:end]
        self.assertIn("guest_instruction_jit_live_probe(session, pc, &op)", body)
        self.assertIn("guest_instruction_jit_live_probe(session, cur_pc, &op)", body)
        self.assertNotIn("vm_read_memory", body)
        self.assertNotIn("jit_fetch_ptr", body)
        self.assertNotIn("Mac2HostAddr", body)
        self.assertNotIn("jit_bc_lookup", body)
        self.assertNotIn("jit_bc_insert", body)
        self.assertNotIn("jit_native_map_add", body)
        self.assertIn("false, /* allow_chaining */", body)
        self.assertIn("false, /* allow_publication */", body)
        self.assertIn("result.block.chain_code = NULL", body)
        self.assertNotIn("chain_entry_start", body)
        # Renamed from jit_opcode_has_arch_data_access when the predicate moved
        # into the shared include/ppc_legacy_jit_data_policy.h; the old spelling
        # no longer exists anywhere in the tree.
        self.assertIn("NsPpcOpcodeHasArchitecturalDataAccess(op)", body)
        self.assertIn("!session->data_real_mode()", body)
        self.assertIn("emit_inline_interp_call(jit, op, cur_pc - 4u)", body)
        # DR1 memory deopt is an immediate interpreter bridge and terminal;
        # DR0 may use native compile_one under the sealed session policy.
        deopt = body.index("const bool vm_data_deopt")
        native = body.index("const bool native = scalar_terminated ||", deopt)
        fallback = body.index("if (!native)", native)
        bridge = body.index("emit_inline_interp_call(jit, op, cur_pc - 4u)", fallback)
        terminal = body.index("all_paths_exit = true", bridge)
        self.assertEqual(
            [deopt, native, fallback, bridge, terminal],
            sorted([deopt, native, fallback, bridge, terminal]),
        )
        alu_impl = (
            SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp"
        ).read_text(encoding="utf-8")
        self.assertIn("case 146: /* mtmsr */", alu_impl)
        self.assertIn("rfi and isync are intentionally absent", implementation)
        for case in (32, 36, 34, 38, 40, 42, 44):
            self.assertIn("case %d:" % case, implementation)
        self.assertIn("VmDataRealmClassify(request).kind", implementation)
        self.assertIn("MMIOBusClassifySpan(ea, width, &resolved)", implementation)
        self.assertIn("pml_live_span_is_identity(ea, width)", implementation)
        self.assertIn("VM_DATA_EMU_DIRECT", implementation)
        self.assertIn("VM_DATA_NATMEM_DIRECT", implementation)
        self.assertIn("VM_DATA_MMIO_SLOW", implementation)
        self.assertIn("VM_DATA_CANONICAL_SLOW", implementation)
        self.assertIn("ppc_jit_canonical_scalar_fatal", implementation)
        self.assertIn("emit_inline_interp_call(jit, op, pc)", implementation)
        self.assertIn("a64_str_w_imm(jit.emit, 16, RSTATE, PPCR_PC)", implementation)
        self.assertIn("emit_bare_epilogue(jit);", implementation)

        # The CPU obtains, compiles, finalizes and immediately invokes one
        # session. A successful marker is after final closure and before entry.
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text(
            encoding="utf-8"
        )
        loop_start = cpu.index("do_instruction_jit:")
        loop_end = cpu.index("\n  do_interpret:", loop_start)
        loop = cpu[loop_start:loop_end]
        begin_at = loop.index("guest_instruction_jit_live_begin()")
        compile_at = loop.index("ppc_jit_aarch64_compile_canonical(")
        finalize_at = loop.index("guest_instruction_jit_live_finalize(&session)")
        marker_at = loop.index('"[GUEST-IJIT] pc=%08x status=%s')
        # The authority wrapper owns enter/call/leave, but custody refusal must
        # never remove or reroute this canonical execution boundary.
        enter_at = loop.index("guest_instruction_jit_live_execute_block(")
        self.assertEqual(
            [begin_at, compile_at, finalize_at, marker_at, enter_at],
            sorted([begin_at, compile_at, finalize_at, marker_at, enter_at]),
        )
        self.assertNotIn("my_block_cache", loop)
        self.assertNotIn("jit_bc_", loop)
        self.assertIn("ns_m18_instruction_arena_pc(fetch_pc)", loop)
        self.assertIn('getenv("NS_GUEST_INSTRUCTION_A64_TRACE")', loop)
        self.assertIn('getenv("NS_GUEST_INSTRUCTION_A64_TRACE_PCS")', loop)
        self.assertIn("trace_pc_count < 32", loop)
        self.assertIn("trace_pc_hits[i]++ == 0", loop)
        self.assertIn("fetch_pc <= trace_pcs[i]", loop)
        self.assertIn("trace_pcs[i] < compiled.block.ppc_end_pc", loop)

        # Both control-flow directions are explicit: canonical PPC yields to
        # the arena interpreter, whose per-instruction loop immediately rejoins
        # canonical A64 after an arena->PPC return.
        interp_start = cpu.index("do_interpret:", loop_start)
        interp = cpu[interp_start:]
        self.assertIn("guest_instruction_jit_live_route_enabled() &&", interp)
        self.assertIn("!ns_m18_instruction_arena_pc((uint32)pc())", interp)
        self.assertIn("goto do_instruction_jit;", interp)
        self.assertIn(
            "!ns_m18_instruction_arena_pc((uint32)pc())) {", interp
        )

    def test_entry_fault_detail_uses_validated_pre_delivery_state(self):
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        start = cpu.index("GuestInstructionJitLiveEntryStatus::FaultAtEntry",
                          cpu.index("do_instruction_jit:"))
        block = cpu[start:cpu.index("continue;", start)]
        validate = block.index("guest_isi_fault_plan_valid(outcome, fetch_pc, fetch_pc)")
        report = block.index("guest_instruction_jit_live_report_entry_fault(")
        apply = block.index("guest_isi_apply_plan(this, outcome.delivery_plan())")
        self.assertLess(validate, report)
        self.assertLess(report, apply)
        self.assertIn("stderr, fetch_pc, regs().msr, outcome", block)

    def test_process_lane_pins_a64_polarity_and_boundary_evidence(self):
        runner = (SHEEPSHAVER / "jit-test/run-instruction-mmu.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn('a64=0', runner)
        self.assertIn(
            '[ "$mode" = jit ] && [ "$feature" = 1 ] && a64=1', runner
        )
        self.assertIn('NS_GUEST_INSTRUCTION_A64="$a64"', runner)
        self.assertIn("page-prefix-protection-isi", runner)
        self.assertIn("'38a50001 38c60001 38e70001'", runner)
        self.assertIn("pte_boundary1=00201100", runner)
        self.assertIn("gpr5=00000001 gpr6=00000001 gpr7=00000000", runner)
        self.assertIn(
            "[GUEST-IJIT] pc=10012ff8 status=AuthenticatedPrefix "
            "n=2 end=10013000 stop=BoundaryFault",
            runner,
        )
        self.assertIn(
            "[GUEST-IJIT] pc=10013000 status=ArchitecturalFaultAtEntry "
            "n=0 end=10013000 stop=None",
            runner,
        )
        self.assertIn("run_arm arena-f20-conditional jit 1", runner)
        self.assertIn("arena_producer_executed=1", runner)
        self.assertIn("physical_span_current=1 physical_span_read=1", runner)
        self.assertIn("ordinary_emu_after=3c4d5e6f", runner)
        self.assertIn("native3000_physical_after=c001d00d", runner)
        self.assertIn("s3_emu_after=99aabbcc s3_physical_after=0badf00d", runner)
        self.assertIn("expected_total=42", runner)
        self.assertIn(
            'if [ "$(uname -s)" = "Darwin" ]; then\n    expected_total=46',
            runner,
        )
        self.assertIn('[ "$total" -eq "$expected_total" ]', runner)

        glue = (SRC / "kpx_cpu/sheepshaver_glue_tests.cpp").read_text(
            encoding="utf-8"
        )
        self.assertIn('getenv("NS_GUEST_INSTRUCTION_A64")', glue)
        self.assertIn("const bool expect_a64 =", glue)
        self.assertIn("NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_EA", glue)
        self.assertIn(
            "cpu->execute(instruction_mmu_fixture.scenario == "
            "NS_TEST_INSTRUCTION_MMU_ARENA_F20 ? 0x68061474u : "
            "instruction_mmu_fixture.ea);",
            glue,
        )

    def test_real_mode_bootstrap_is_success_only_and_not_phase_authority(self):
        implementation = (SRC / "kpx_cpu/guest_isi_live.cpp").read_text(
            encoding="utf-8"
        )
        # Selection is architectural IR-off state plus a sealed production
        # family (exact v02.27 or v02.28). The lexical process-vector lease
        # cannot grant this early path.
        self.assertIn(
            "if ((first.state.msr & 0x20u) == 0) {",
            implementation,
        )
        self.assertIn(
            "const bool bootstrap_v27 = RomCompatIsV0227();",
            implementation,
        )
        self.assertIn(
            "const bool bootstrap_v28 = !bootstrap_v27 && RomCompatIsV0228();",
            implementation,
        )
        self.assertNotRegex(implementation, re.compile(r"0020f078", re.I))
        execute_start = implementation.index("GuestIsiLiveOutcome guest_isi_live_execute(")
        execute = implementation[execute_start:]
        bootstrap_if = execute.index(
            "if ((first.state.msr & 0x20u) == 0) {"
        )
        # The foreign branch reads SPRG0 only after a real architectural fault.
        bootstrap_end = execute.index("guest_instruction_mmu_execute_live(request)", bootstrap_if)
        fault = execute.index("case InstructionTransactionStatus::ArchitecturalFault:", bootstrap_end)
        realm = execute.index("ns_guest_vec::foreign_route(", fault)
        self.assertLess(realm, execute.index("capture_preflight(first,", fault))
        selector = execute[bootstrap_if:bootstrap_end]
        self.assertIn("if (bootstrap_v27 || bootstrap_v28)", selector)
        self.assertNotIn(TEST_SCOPE, selector)
        self.assertNotIn("sprg", selector.lower())
        self.assertNotIn("sdr1", selector.lower())

        helper_start = implementation.index(
            "static InstructionTransactionResult execute_real_mode_bootstrap("
        )
        helper_end = implementation.index("static bool map_fault_cause(", helper_start)
        helper = implementation[helper_start:helper_end]
        self.assertNotIn("capture_preflight", helper)
        self.assertNotIn("prepare_fault", helper)
        self.assertNotIn("GuestIsiLiveDeliveryPlan", helper)
        self.assertNotIn("vm_read_memory", helper)
        # Post-fetch closure must follow the live sealed route and the exact
        # same ROM family, not the cold-start intent bit: authenticated VM
        # shadow publication can make this canonical path live after
        # initialization.
        self.assertIn("const bool identity_ok = expect_v0228", helper)
        self.assertIn("RomCompatIsV0227()", helper)
        self.assertIn("RomCompatIsV0228()", helper)
        self.assertIn("if (!guest_isi_live_route_enabled() || !identity_ok)", helper)
        self.assertNotIn("guest_isi_live_route_requested()", helper)
        self.assertIn("TranslationRoute::RealModeIdentity", implementation)

        # A successful transaction must not require exception-vector authority.
        # Only a genuine architectural fault may capture and prepare an ISI.
        normal_transaction = execute.index(
            "guest_instruction_mmu_execute_live(request);"
        )
        fault_case = execute.index(
            "case InstructionTransactionStatus::ArchitecturalFault:",
            normal_transaction,
        )
        full_preflight = execute.index(
            "capture_preflight(first, &preflight)", fault_case
        )
        self.assertLess(normal_transaction, fault_case)
        self.assertLess(fault_case, full_preflight)

    def test_unix_build_links_live_and_pure_implementations(self):
        configure = (SRC / "Unix/configure.ac").read_text(encoding="utf-8")
        makefile = (SRC / "Unix/Makefile.in").read_text(encoding="utf-8")
        self.assertIn("../kpx_cpu/guest_instruction_mmu_live.cpp", configure)
        self.assertIn("../kpx_cpu/guest_instruction_jit_live.cpp", configure)
        self.assertIn("../kpx_cpu/guest_isi_live.cpp", configure)
        self.assertIn("../machine/guest_instruction_mmu.cpp", makefile)
        self.assertIn("$(OBJ_DIR)/guest_instruction_mmu_live.o:", makefile)
        self.assertIn("$(OBJ_DIR)/guest_instruction_jit_live.o:", makefile)
        self.assertIn("$(OBJ_DIR)/guest_isi_live.o:", makefile)
        self.assertIn("$(GUEST_INSTRUCTION_MMU_HEADERS)", makefile)

        guest_jit_live_deps = re.search(
            r"\$\(OBJ_DIR\)/guest_instruction_jit_live\.o:.*?"
            r"(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertIsNotNone(guest_jit_live_deps)
        self.assertIn(
            "../kpx_cpu/guest_instruction_jit_live.h",
            guest_jit_live_deps.group(0),
        )
        self.assertIn("$(GUEST_INSTRUCTION_MMU_HEADERS)", guest_jit_live_deps.group(0))

        guest_isi_deps = re.search(
            r"\$\(OBJ_DIR\)/guest_isi_live\.o:.*?(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertIsNotNone(guest_isi_deps)
        self.assertIn("../kpx_cpu/opcode_test_authority.h", guest_isi_deps.group(0))
        self.assertIn("$(GUEST_INSTRUCTION_MMU_HEADERS)", guest_isi_deps.group(0))

        ppc_cpu_deps = re.search(
            r"\$\(OBJ_DIR\)/ppc-cpu\.o:.*?(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertIsNotNone(ppc_cpu_deps)
        self.assertIn("../kpx_cpu/guest_isi_live.h", ppc_cpu_deps.group(0))
        self.assertIn(
            "../kpx_cpu/guest_instruction_jit_live.h", ppc_cpu_deps.group(0)
        )
        self.assertIn("$(GUEST_INSTRUCTION_MMU_HEADERS)", ppc_cpu_deps.group(0))

        ppc_jit_deps = re.findall(
            r"\$\(OBJ_DIR\)/ppc-jit\.o:.*?(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertTrue(ppc_jit_deps)
        self.assertTrue(
            any(
                "../kpx_cpu/guest_instruction_jit_live.h" in block
                for block in ppc_jit_deps
            )
        )

        ppc_execute_deps = re.findall(
            r"\$\(OBJ_DIR\)/ppc-execute\.o:.*?(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertTrue(ppc_execute_deps)
        self.assertTrue(
            any(
                "../kpx_cpu/guest_isi_live.h" in block
                and "$(GUEST_INSTRUCTION_MMU_HEADERS)" in block
                for block in ppc_execute_deps
            )
        )

        glue_deps = re.findall(
            r"\$\(OBJ_DIR\)/sheepshaver_glue\.o:.*?(?=\n\$\(OBJ_DIR\)/|\Z)",
            makefile,
            re.S,
        )
        self.assertTrue(glue_deps)
        self.assertTrue(
            any(
                "../kpx_cpu/opcode_test_authority.h" in block
                and "../kpx_cpu/guest_isi_live.h" in block
                for block in glue_deps
            )
        )


if __name__ == "__main__":
    unittest.main()
