"""Field-only controls for the actual fixed PRE_ACCESS snippet; no guest/LLDB.

Compile the source insertion verbatim into a stub CPU, not a second implementation
of its selector. Each child has fresh one-shot statics and no emulator memory.
Also run directly with python3; no external Python packages are required.
"""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


SOURCE = Path(__file__).resolve().parents[2] / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"


class InterpF20ContextTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text()
        start = cls.source.index("void powerpc_cpu::execute_loadstore(uint32 opcode)")
        end = cls.source.index("void powerpc_cpu::execute_loadstore_multiple", start)
        cls.scalar = cls.source[start:end]
        begin = cls.scalar.index("\t/* PRE_ACCESS only:")
        finish = cls.scalar.index("\t/* Once the authenticated VM shadow", begin)
        cls.snippet = cls.scalar[begin:finish]
        compiler = shutil.which("c++")
        if not compiler:
            raise RuntimeError("C++ compiler required for actual field-only controls")
        cls.scratch = tempfile.TemporaryDirectory(prefix="ss-interp-f20-fields-")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.binary = Path(cls.scratch.name) / "fields"
        program = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "namespace_admission.h"
using uint32 = uint32_t;
using newsheep::admission::EvaluationStatus;
using newsheep::admission::SpanEvaluation;
static SpanEvaluation seeded;
static unsigned calls, arch_reads;
namespace newsheep { namespace nkdr {
SpanEvaluation guest_data_mmu_live_evaluate_span(uint32 ea, uint32 width,
                                               VmDataAccessKind access) {
    if (ea != 0xf20 || width != 4 || access != VM_DATA_WRITE || arch_reads != 9)
        std::abort();
    ++calls;
    return seeded;
}
} }
struct ArchArray {
    uint32 values[16];
    uint32 operator[](unsigned i) const { ++arch_reads; return values[i]; }
};
struct rS_field { static uint32 extract(uint32 op) { return (op >> 21) & 31; } };
struct Registers { uint32 msr, sdr1; ArchArray sr, bat; };
struct CPU {
    uint32 ip;
    Registers state;
    uint32 registers[32];
    uint32 pc() const { return ip; }
    Registers &regs() { return state; }
    uint32 gpr(uint32 n) const { return registers[n]; }
    template<bool LD, int SZ, bool UP, bool RX>
    void observe(uint32 opcode, uint32 ea) {
''' + cls.snippet + r'''
    }
};
int main(int argc, char **argv) {
    if (argc != 26) return 2;
    // Seed actual public types; only EvaluationStatus has a fixed underlying type.
    if (!std::strcmp(argv[9], "identity")) seeded.status = EvaluationStatus::PermittedIdentity;
    else if (!std::strcmp(argv[9], "translation")) seeded.status = EvaluationStatus::PermittedTranslation;
    else if (!std::strcmp(argv[9], "fault")) seeded.status = EvaluationStatus::ArchitecturalFault;
    else if (!std::strcmp(argv[9], "invalid")) seeded.status = EvaluationStatus::InvalidInput;
    else if (!std::strcmp(argv[9], "reader")) seeded.status = EvaluationStatus::ReaderFailure;
    else if (!std::strcmp(argv[9], "budget")) seeded.status = EvaluationStatus::ReaderBudgetFailure;
    else if (!std::strcmp(argv[9], "unknown")) seeded.status = static_cast<EvaluationStatus>(99);
    else return 2;
    auto &range = seeded.ranges[0];
    auto &walk = range.walk;
    if (!std::strcmp(argv[10], "invalid")) walk.status = PAGED_MMU_DATA_INVALID_ARGUMENT;
    else if (!std::strcmp(argv[10], "real")) walk.status = PAGED_MMU_DATA_RESOLVED_REAL;
    else if (!std::strcmp(argv[10], "bat")) walk.status = PAGED_MMU_DATA_RESOLVED_BAT;
    else if (!std::strcmp(argv[10], "pte")) walk.status = PAGED_MMU_DATA_RESOLVED_PTE;
    else if (!std::strcmp(argv[10], "direct")) walk.status = PAGED_MMU_DATA_DIRECT_STORE;
    else if (!std::strcmp(argv[10], "miss")) walk.status = PAGED_MMU_DATA_TRANSLATION_MISS;
    else if (!std::strcmp(argv[10], "protection")) walk.status = PAGED_MMU_DATA_PROTECTION;
    else if (!std::strcmp(argv[10], "backend")) walk.status = PAGED_MMU_DATA_BACKEND_FAILURE;
    else return 2;
    range.ea = std::strtoul(argv[11], nullptr, 16);
    range.width = std::strtoul(argv[12], nullptr, 16);
    walk.ea = std::strtoul(argv[13], nullptr, 16);
    walk.pa = std::strtoul(argv[14], nullptr, 16);
    walk.bat_pair = std::strtoul(argv[15], nullptr, 16);
    walk.pte_slot = std::strtoul(argv[16], nullptr, 16);
    seeded.range_count = std::strtoul(argv[17], nullptr, 16);
    seeded.first_failure = std::strtoul(argv[18], nullptr, 16);
    seeded.attempted_reads = std::strtoul(argv[19], nullptr, 16);
    walk.bat_upper = 0x12340001; walk.bat_lower = 0x56780002;
    walk.pte0_address = 0x0fe01000; walk.pte1_address = 0x0fe01004;
    walk.pte0 = 0x80000180; walk.pte1 = 0x00004002;
    walk.pte_secondary = true; walk.relevant_sr = 0x20000003;
    walk.selected_key = 1; walk.pp = 2;
    if (!std::strcmp(argv[8], "zero-arch")) {
        walk.bat_upper = walk.bat_lower = walk.pte0 = walk.pte1 = 0;
        walk.relevant_sr = walk.selected_key = walk.pp = 0;
    }
    if (!std::strcmp(argv[8], "max-fields")) {
        walk.bat_upper = walk.bat_lower = walk.pte0 = walk.pte1 = 0xffffffffu;
        walk.pte0_address = walk.pte1_address = walk.relevant_sr = 0xffffffffu;
        walk.selected_key = walk.pp = 255;
    }
    CPU cpu = {};
    cpu.ip = std::strtoul(argv[2], nullptr, 16);
    cpu.state.msr = std::strtoul(argv[5], nullptr, 16);
    cpu.state.sdr1 = std::strtoul(argv[6], nullptr, 16);
    cpu.registers[4] = std::strtoul(argv[7], nullptr, 16);
    cpu.registers[5] = 0x2468ace0u;
    const unsigned table_regs[] = {17, 24, 27, 18, 19};
    for (unsigned i = 0; i != 5; ++i)
        cpu.registers[table_regs[i]] = std::strtoul(argv[21 + i], nullptr, 16);
    if (std::strcmp(argv[8], "zero-arch")) {
        for (unsigned i = 0; i < 16; ++i) {
            cpu.state.sr.values[i] = 0x10000000u + i;
            cpu.state.bat.values[i] = 0x20000000u + i;
        }
    }
    const uint32 op = std::strtoul(argv[3], nullptr, 16);
    const uint32 ea = std::strtoul(argv[4], nullptr, 16);
    if (std::strcmp(argv[8], "warmup") == 0) {
        const uint32 original = cpu.ip;
        cpu.ip = 0;
        cpu.observe<false, 4, false, false>(op, ea);
        cpu.ip = original;
    }
    const CPU before = cpu;
    for (unsigned i = 0; i != 3; ++i) {
        if (!std::strcmp(argv[8], "table-first") || !std::strcmp(argv[8], "fill-first")) {
            for (unsigned j = 0; j != 2; ++j) {
                const bool table = j == unsigned(!std::strcmp(argv[8], "fill-first"));
                cpu.ip = table ? 0x68061474u : 0x68061414u;
                const CPU attempt_before = cpu;
                cpu.observe<false, 4, false, false>(table ? 0x90910000u : 0x90900000u, ea);
                if (std::memcmp(&cpu, &attempt_before, sizeof(cpu))) return 3;
            }
            cpu.ip = before.ip;
            continue;
        }
        // A wrong fullword must not consume the independent table one-shot.
        if (!std::strcmp(argv[8], "table-after-nonmatch")) {
            cpu.observe<false, 4, false, false>(i ? 0x90910000u : op, ea);
            continue;
        }
        const uint32 actual_op = i && std::strcmp(argv[8], "unexpected-first") == 0
            ? 0x90900000u : op;
        if (std::strcmp(argv[1], "load") == 0)
            cpu.observe<true, 4, false, false>(actual_op, ea);
        else if (std::strcmp(argv[1], "word2") == 0)
            cpu.observe<false, 2, false, false>(actual_op, ea);
        else if (std::strcmp(argv[1], "word8") == 0)
            cpu.observe<false, 8, false, false>(actual_op, ea);
        else if (std::strcmp(argv[1], "update") == 0)
            cpu.observe<false, 4, true, false>(actual_op, ea);
        else if (std::strcmp(argv[1], "reversed") == 0)
            cpu.observe<false, 4, false, true>(actual_op, ea);
        else
            cpu.observe<false, 4, false, false>(actual_op, ea);
    }
    if (std::memcmp(&cpu, &before, sizeof(cpu))) return 3;
    const unsigned expected_calls = std::strtoul(argv[20], nullptr, 16);
    return calls == expected_calls && arch_reads == expected_calls * 9 ? 0 : 4;
}
'''
        subprocess.run([compiler, "-std=c++14", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(SOURCE.parents[4] / "include"),
                        "-x", "c++", "-", "-o", str(cls.binary)],
                       input=program, text=True, capture_output=True, check=True, timeout=60)

    def observe(self, *, gate="1", engine="0", kind="store", pc="68061414",
                opcode="90900000", ea="f20", msr="d032", sdr1="1f80003f",
                source="13579bdf", sequence="repeat", query=None, expected_calls=None,
                evaluation="identity", walk="real", range_ea="f20", width="4",
                walk_ea="f20", pa="f20", bat_pair="ff", pte_slot="ff",
                range_count="1", first_failure=None, reads="0", table=None,
                r17="f20", r24="12345678", r27="89abcdef", r18="76543210",
                r19="fedcba98"):
        env = dict(os.environ)
        env.pop("NS_M18_INTERP_F20_CONTEXT", None)
        env.pop("NS_USE_JIT", None)
        env.pop("NS_M18_INTERP_F20_WRITE_QUERY", None)
        env.pop("NS_M18_INTERP_F20_TABLE_CONTEXT", None)
        if gate is not None:
            env["NS_M18_INTERP_F20_CONTEXT"] = gate
        if engine is not None:
            env["NS_USE_JIT"] = engine
        if query is not None:
            env["NS_M18_INTERP_F20_WRITE_QUERY"] = query
        if table is not None:
            env["NS_M18_INTERP_F20_TABLE_CONTEXT"] = table
        if expected_calls is None:
            expected_calls = int(query == "1")
        if first_failure is None:
            first_failure = "ff" if evaluation in ("identity", "translation", "invalid") else "0"
        result = subprocess.run([str(self.binary), kind, pc, opcode, ea, msr, sdr1,
                                 source, sequence, evaluation, walk, range_ea, width,
                                 walk_ea, pa, bat_pair, pte_slot, range_count,
                                 first_failure, reads, str(expected_calls),
                                 r17, r24, r27, r18, r19], env=env, text=True,
                                capture_output=True, check=True, timeout=5)
        self.assertEqual(result.stdout, "")
        self.assertLess(len(result.stderr.encode()), (1024 if expected_calls else 256) +
                        (256 if table == "1" else 0))
        self.assertLessEqual(len(result.stderr.splitlines()), 7 if table == "1" else 6)
        for line in result.stderr.splitlines():
            self.assertLess(len(line.encode()), 384)
        if expected_calls:
            without_table = "".join(line for line in result.stderr.splitlines(keepends=True)
                                    if not line.startswith("[INTERP-F20-TABLE]"))
            self.assertTrue(without_table.endswith(
                "[INTERP-F20-WRITE-END] evaluation_returned=1\n"))
        return result.stderr

    def table_observe(self, **changes):
        args = dict(table="1", gate=None, pc="68061474", opcode="90910000",
                    expected_calls=0)
        args.update(changes)
        return self.observe(**args)

    def test_table_exact_raw_row_once_without_query_or_arch_reads(self):
        self.assertEqual(self.table_observe(),
            "[INTERP-F20-TABLE] boundary=PRE_ACCESS pc=68061474 op=90910000 "
            "ea=00000f20 r4=13579bdf r17=00000f20 r24=12345678 r27=89abcdef "
            "r18=76543210 r19=fedcba98\n")
        # Query alone neither enables table nor runs at this different PPC PC.
        self.assertEqual(self.table_observe(table=None, query="1", gate="1"), "")
        self.assertEqual(self.table_observe(query="1", gate="1"), self.table_observe())

    def test_table_strict_gates_and_inherited_environment_sanitized(self):
        for table in (None, "", "0", "true", "01", "1 ", " 1", "1x"):
            with self.subTest(table=table):
                self.assertEqual(self.table_observe(table=table), "")
        for engine in (None, "", "1", "00", "0 ", " 0", "0x"):
            with self.subTest(engine=engine):
                self.assertEqual(self.table_observe(engine=engine), "")
        previous = os.environ.get("NS_M18_INTERP_F20_TABLE_CONTEXT")
        try:
            os.environ["NS_M18_INTERP_F20_TABLE_CONTEXT"] = "1"
            self.assertEqual(self.table_observe(table=None), "")
            self.assertNotIn("TABLE", self.observe())
        finally:
            if previous is None:
                os.environ.pop("NS_M18_INTERP_F20_TABLE_CONTEXT", None)
            else:
                os.environ["NS_M18_INTERP_F20_TABLE_CONTEXT"] = previous

    def test_table_fullword_and_scalar_selector_negatives(self):
        for change in ({"pc": "68061470"}, {"pc": "68061478"}, {"pc": "68061414"},
                       {"ea": "f1f"}, {"ea": "f21"}, {"ea": "f24"},
                       {"opcode": "90b10000"}, {"opcode": "90900000"},
                       {"opcode": "90910001"}, {"opcode": "80910000"},
                       {"kind": "load"}, {"kind": "word2"}, {"kind": "word8"},
                       {"kind": "update"}, {"kind": "reversed"}):
            with self.subTest(change=change):
                self.assertEqual(self.table_observe(**change), "")
        self.assertEqual(self.table_observe(sequence="warmup"), self.table_observe())
        self.assertEqual(self.table_observe(opcode="90b10000",
                         sequence="table-after-nonmatch"), self.table_observe())

    def test_table_independent_one_shots_in_both_orders(self):
        for sequence in ("table-first", "fill-first"):
            for query in (None, "1"):
                with self.subTest(sequence=sequence, query=query):
                    output = self.table_observe(gate="1", sequence=sequence,
                                               query=query, expected_calls=int(query == "1"))
                    self.assertEqual(output.count("[INTERP-F20-TABLE]"), 1)
                    self.assertEqual(output.count("[INTERP-F20-CONTEXT]"), 1)
                    self.assertEqual(output.count("[INTERP-F20-WRITE]"), int(query == "1"))
                    self.assertEqual(output.index("[INTERP-F20-TABLE]") <
                                     output.index("[INTERP-F20-CONTEXT]"), sequence == "table-first")
            self.assertEqual(self.table_observe(sequence=sequence), self.table_observe())

    def test_table_independent_raw_seeds_and_full_r27(self):
        for field in ("source", "r17", "r24", "r27", "r18", "r19"):
            for value in ("0", "ffffffff", "13572468"):
                with self.subTest(field=field, value=value):
                    output = self.table_observe(**{field: value})
                    expected = self.table_observe()
                    label = "r4" if field == "source" else field
                    expected = re.sub(rf"\b{label}=[0-9a-f]{{8}}",
                                      f"{label}={int(value, 16):08x}", expected)
                    self.assertEqual(output, expected)
        for value in ("0000fff2", "fffffff2"):
            self.assertIn(f"r27={value}", self.table_observe(r27=value))
        zeros = dict(source="0", r17="0", r24="0", r27="0", r18="0", r19="0")
        output = self.table_observe(**zeros)
        self.assertEqual(output.count("=00000000"), 6)
        self.assertEqual(self.table_observe(**dict.fromkeys(zeros, "ffffffff")).count(
                         "=ffffffff"), 6)

    def test_table_source_contract_and_original_observer_unchanged(self):
        marker = "\t/* Table caller context only:"
        original, table = self.snippet.split(marker, 1)
        self.assertEqual(hashlib.sha256(original.encode()).hexdigest(),
                         "247a5849c2504352b33799912e86a954e08136f50eead4323024cfeb562ac458")
        self.assertEqual(self.source.count('getenv("NS_M18_INTERP_F20_TABLE_CONTEXT")'), 1)
        for selector in ("!LD && SZ == 4 && !UP && !RX", "opcode == 0x90910000u",
                         "pc() == 0x68061474u", "ea == 0x00000f20u"):
            self.assertIn(selector, table)
        for field in ("table_pc = pc()", "table_op = opcode", "table_ea = ea",
                      "table_r4 = gpr(4)", "table_r17 = gpr(17)", "table_r24 = gpr(24)",
                      "table_r27 = gpr(27)", "table_r18 = gpr(18)", "table_r19 = gpr(19)"):
            self.assertLess(table.index(field), table.index("fprintf("))
        self.assertIn("static bool table_emitted = false;", table)
        self.assertIn("static bool emitted = false;", original)
        self.assertNotIn("table_emitted", original)
        self.assertNotIn("query_enabled", table)
        self.assertLess(table.index("table_emitted = true;"), table.index("fprintf("))
        self.assertLess(self.scalar.index(marker), self.scalar.index("ppc_data_needs_canonical_dr1("))
        calls = set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", table))
        self.assertEqual(calls, {"if", "getenv", "strcmp", "pc", "gpr", "fprintf", "fflush"})
        self.assertNotRegex(table, r"gpr\([^)]*\)\s*=(?!=)")
        self.assertNotRegex(table, r"(?:5000e0fa|500a8ff4|5002d808|fff2)")
        # The stub compares architectural fields; production gpr() may increment
        # host register-use profiling counters, besides ordinary stdio effects.

    def test_exact_positive_is_one_raw_pre_access_row(self):
        self.assertEqual(self.observe(),
            "[INTERP-F20-CONTEXT] boundary=PRE_ACCESS pc=68061414 op=90900000 "
            "ea=00000f20 rs=4 source=13579bdf msr=0000d032 sdr1=1f80003f\n")

    def test_default_off_and_strict_gate(self):
        for gate in (None, "", "0", "true", "01", "1 "):
            with self.subTest(gate=gate):
                self.assertEqual(self.observe(gate=gate), "")

    def test_requires_exact_interpreter_override(self):
        for engine in (None, "", "1", "00", "0 "):
            with self.subTest(engine=engine):
                self.assertEqual(self.observe(engine=engine), "")

    def test_exact_instruction_and_scalar_selectors(self):
        for change in ({"pc": "68061410"}, {"pc": "68061418"}, {"ea": "f24"},
                       {"opcode": "80900000"}, {"kind": "load"}, {"kind": "word2"},
                       {"kind": "word8"}, {"kind": "update"}, {"kind": "reversed"}):
            with self.subTest(change=change):
                self.assertEqual(self.observe(**change), "")

    def test_same_primary_unexpected_word_is_literal_and_consumes_once(self):
        self.assertEqual(self.observe(opcode="90b00000", sequence="unexpected-first"),
            "[INTERP-F20-CONTEXT] boundary=PRE_ACCESS pc=68061414 op=90b00000 "
            "ea=00000f20 rs=5 source=2468ace0 msr=0000d032 sdr1=1f80003f\n")

    def test_zero_and_dr_off_fields_are_not_unavailable_substitutes(self):
        self.assertIn("source=00000000 msr=00000000 sdr1=00000000\n",
                      self.observe(msr="0", sdr1="0", source="0"))
        self.assertIn("msr=00003000 sdr1=1fe00000\n",
                      self.observe(msr="3000", sdr1="1fe00000"))

    def test_nonmatching_attempt_does_not_consume_one_shot(self):
        self.assertEqual(self.observe(sequence="warmup"), self.observe())

    def test_actual_position_and_read_only_field_contract(self):
        self.assertEqual(self.source.count('getenv("NS_M18_INTERP_F20_CONTEXT")'), 1)
        self.assertLess(self.scalar.index("const uint32 ea = a + b;"),
                        self.scalar.index("/* PRE_ACCESS only:"))
        self.assertLess(self.scalar.index("fflush(stderr);"),
                        self.scalar.index("ppc_data_needs_canonical_dr1("))
        for forbidden in ("ppc_data_", "memory_helper", "g_pml", "ReadMemory",
                          "set_msr", "increment_pc", "vm_", "POST_STORE",
                          "guest_data_mmu_execute_live(",
                          "guest_data_mmu_execute_composite_live(",
                          "guest_dsi_live_execute("):
            self.assertNotIn(forbidden, self.snippet)
        for field in ("const uint32 observed_msr = regs().msr;",
                      "const uint32 observed_sdr1 = regs().sdr1;",
                      "const uint32 source = gpr(rs);"):
            self.assertIn(field, self.snippet)
            self.assertLess(self.snippet.index(field), self.snippet.index("fprintf("))

    def test_query_gate_is_strict_optional_and_sanitized(self):
        baseline = self.observe()
        for query in (None, "", "0", "true", "01", "1 "):
            with self.subTest(query=query):
                self.assertEqual(self.observe(query=query), baseline)
        previous = os.environ.get("NS_M18_INTERP_F20_WRITE_QUERY")
        try:
            os.environ["NS_M18_INTERP_F20_WRITE_QUERY"] = "1"
            self.assertEqual(self.observe(), baseline)
        finally:
            if previous is None:
                os.environ.pop("NS_M18_INTERP_F20_WRITE_QUERY", None)
            else:
                os.environ["NS_M18_INTERP_F20_WRITE_QUERY"] = previous
        for change in ({"gate": None}, {"gate": "0"}, {"engine": None},
                       {"engine": "1"}, {"pc": "68061418"}, {"ea": "f24"},
                       {"kind": "load"}, {"kind": "update"}, {"kind": "word2"},
                       {"kind": "word8"}, {"kind": "reversed"}):
            with self.subTest(change=change):
                self.assertEqual(self.observe(query="1", expected_calls=0, **change), "")

    def test_query_exact_word_one_shot_and_architecture_copies(self):
        output = self.observe(query="1", sequence="warmup")
        self.assertEqual(output.count("[INTERP-F20-WRITE]"), 1)
        self.assertIn("[INTERP-F20-ARCH] sr0=10000000 dbat0u=20000008 "
                      "dbat0l=20000009 dbat1u=2000000a dbat1l=2000000b "
                      "dbat2u=2000000c dbat2l=2000000d dbat3u=2000000e "
                      "dbat3l=2000000f\n", output)
        self.assertEqual(self.observe(query="1", expected_calls=0, opcode="90b00000",
                                      sequence="unexpected-first"),
                         self.observe(opcode="90b00000", sequence="unexpected-first"))
        self.assertEqual(self.snippet.count("guest_data_mmu_live_evaluate_span("), 1)
        self.assertIn("0x00000f20u, 4, VM_DATA_WRITE", self.snippet)
        self.assertIn("query_enabled && opcode == 0x90900000u && rs == 4", self.snippet)
        for copy in ("observed_sr0 = regs().sr[0]", "observed_dbat[i] = regs().bat[8 + i]"):
            self.assertLess(self.snippet.index(copy), self.snippet.index("fprintf("))
        self.assertLess(self.snippet.index("emitted = true;"),
                        self.snippet.index("guest_data_mmu_live_evaluate_span("))
        self.assertLess(self.scalar.index("evaluation_returned=1"),
                        self.scalar.index("ppc_data_needs_canonical_dr1("))

    def test_real_requires_identity_equal_pa_and_absent_entries(self):
        output = self.observe(query="1")
        self.assertIn("status=PermittedIdentity status_id=0", output)
        self.assertIn("candidate_valid=1 write_permitted=1", output)
        self.assertIn("[INTERP-F20-CANDIDATE] kind=REAL pa=00000f20\n", output)
        for change in ({"evaluation": "translation", "pa": "4f20"}, {"pa": "4f20"},
                       {"bat_pair": "0"}, {"pte_slot": "0"}, {"evaluation": "fault"}):
            with self.subTest(change=change):
                output = self.observe(query="1", **change)
                self.assertIn("candidate_valid=0 write_permitted=0", output)
                self.assertNotIn("[INTERP-F20-CANDIDATE]", output)

    def test_bat_pte_permitted_and_denied_offset_discriminators(self):
        for kind, selection in (("bat", {"bat_pair": "3"}), ("pte", {"pte_slot": "7"})):
            # BAT4f20 tests only the approved necessary low12 formatter check:
            # actual BAT preserves low17; 2000f20 is the realizable BAT-offset case.
            for pa in ("f20", "4f20", "2000f20", "0", "4f24"):
                for denied in (False, True):
                    with self.subTest(kind=kind, pa=pa, denied=denied):
                        valid = pa in ("f20", "4f20", "2000f20")
                        evaluation = "fault" if denied else (
                            "identity" if pa == "f20" else "translation")
                        output = self.observe(query="1", evaluation=evaluation,
                            walk="protection" if denied else kind, pa=pa, **selection)
                        self.assertIn(f"candidate_valid={int(valid)} "
                                      f"write_permitted={int(valid and not denied)}", output)
                        self.assertEqual("[INTERP-F20-CANDIDATE]" in output, valid)
                        self.assertNotIn("kind=REAL", output)
                        if valid:
                            self.assertIn(f"kind={kind.upper()} pa={int(pa, 16):08x}", output)
                        if not denied:
                            self.assertIn("status=PermittedIdentity status_id=0" if pa == "f20"
                                          else "status=PermittedTranslation status_id=1", output)
            for selection in ({"bat_pair": "4"}, {"pte_slot": "8"},
                              {"bat_pair": "0", "pte_slot": "0"}, {}):
                for denied in (False, True):
                    with self.subTest(kind=kind, selection=selection, denied=denied):
                        self.assertNotIn("[INTERP-F20-CANDIDATE]", self.observe(
                            query="1", walk="protection" if denied else kind,
                            evaluation="fault" if denied else "identity", **selection))
            for evaluation, pa in (("identity", "4f20"), ("translation", "f20")):
                selection = {"bat_pair": "0"} if kind == "bat" else {"pte_slot": "0"}
                self.assertNotIn("[INTERP-F20-CANDIDATE]", self.observe(
                    query="1", evaluation=evaluation, pa=pa, walk=kind, **selection))

    def test_selected_members_and_raw_zero_fields(self):
        bat = self.observe(query="1", walk="bat", bat_pair="0")
        self.assertIn("pair=0 upper=12340001 lower=56780002 pp=2\n", bat)
        pte = self.observe(query="1", walk="pte", pte_slot="7", reads="11")
        self.assertIn("slot=7 secondary=1 pte0_address=0fe01000 pte1_address=0fe01004 "
                      "pte0=80000180 pte1=00004002 sr=20000003 key=1 pp=2\n", pte)
        self.assertIn("returned_attempted_reads=17", pte)
        zeros = self.observe(query="1", walk="pte", pte_slot="0", sequence="zero-arch",
                             msr="0", sdr1="0", source="0")
        self.assertIn("source=00000000 msr=00000000 sdr1=00000000", zeros)
        self.assertIn("sr0=00000000 dbat0u=00000000 dbat0l=00000000", zeros)
        self.assertIn("pte0=00000000 pte1=00000000 sr=00000000 key=0 pp=0", zeros)
        # A seeded formatter case checks raw fields, not whether this PTE maps the EA.

    def test_bounded_group_and_missing_end_is_not_complete(self):
        output = self.observe(query="1", evaluation="translation", pa="ffffff20",
                              walk="pte", pte_slot="7", sequence="max-fields",
                              reads="ffffffff", msr="ffffffff", sdr1="ffffffff",
                              source="ffffffff")
        self.assertEqual(len(output.splitlines()), 6)
        self.assertIn("returned_attempted_reads=4294967295", output)
        self.assertIn("key=255 pp=255", output)
        marker = "[INTERP-F20-WRITE-END] evaluation_returned=1\n"
        for partial in (output[:-1], output[:output.index(marker)], output[:100]):
            self.assertFalse(partial.endswith(marker))
        # No parser or retry is installed: retained partial output is not a full group.

    def test_failure_names_counts_and_no_stale_candidate(self):
        for evaluation, name, status in (("fault", "ArchitecturalFault", 2),
                ("reader", "ReaderFailure", 4), ("budget", "ReaderBudgetFailure", 5)):
            for walk in ("invalid", "direct", "miss", "backend"):
                with self.subTest(evaluation=evaluation, walk=walk):
                    output = self.observe(query="1", evaluation=evaluation, walk=walk,
                                          pte_slot="0", reads="10")
                    self.assertIn(f"status={name} status_id={status}", output)
                    self.assertIn("first_failure=0 returned_attempted_reads=16 range_valid=1", output)
                    self.assertIn(f"[INTERP-F20-WALK] status_id="
                                  f"{dict(invalid=0, direct=4, miss=5, backend=7)[walk]}", output)
                    self.assertNotIn("[INTERP-F20-CANDIDATE]", output)
        for evaluation in ("reader", "budget"):
            for walk in ("real", "bat", "pte", "protection"):
                self.assertNotIn("[INTERP-F20-CANDIDATE]", self.observe(
                    query="1", evaluation=evaluation, walk=walk, pte_slot="0"))

    def test_invalid_or_malformed_range_never_publishes_details(self):
        cases = ({"evaluation": "invalid", "range_count": "0"},
                 {"evaluation": "invalid", "range_count": "1", "reads": "11"},
                 {"evaluation": "unknown"}, {"range_count": "0"}, {"range_count": "2"},
                 {"range_ea": "f24"}, {"width": "8"}, {"walk_ea": "f24"},
                 {"first_failure": "0"}, {"evaluation": "reader", "first_failure": "ff"})
        for change in cases:
            with self.subTest(change=change):
                output = self.observe(query="1", **change)
                self.assertIn("range_valid=0", output)
                self.assertIn("[INTERP-F20-ARCH]", output)
                self.assertNotIn("[INTERP-F20-WALK]", output)
                self.assertNotIn("[INTERP-F20-CANDIDATE]", output)
        invalid = self.observe(query="1", evaluation="invalid", range_count="0")
        self.assertIn("status=InvalidInput status_id=3", invalid)
        self.assertIn("returned_attempted_reads=0", invalid)
        self.assertIn("status=Unknown status_id=99", self.observe(query="1", evaluation="unknown"))
        # A returned zero cannot expose discarded provisional live-reader activity.


if __name__ == "__main__":
    unittest.main(verbosity=2)
