#!/usr/bin/env python3
"""Offline unit & red-first tests for run-multi-family-fuzz.py and run_isa_conformance.py.

Covers:
  1. Multi-family sequence generation across GPR/CR/XER, FP, VMX, memory, branch.
  2. Generic binary-split shrink() reducing a multi-instruction sequence with an
     injected 1-instruction mutant down to the exact divergent word while
     preserving the first divergent REGDUMP field and branch bounds.
  3. Live shrink() isolation against SheepShaver (when built on this machine).
  4. Offline verification of run_isa_conformance.py CODE_RANGE parsing,
     NS_JIT_INTERP_RANGE formatting, pre-commit interrupted journal rejection,
     and --inject-mismatch digest mismatch detection.
"""
from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1]
SHEEPSHAVER = TOOLS.parent
E2E = SHEEPSHAVER / "e2e"
FUZZ_PATH = SHEEPSHAVER / "jit-test" / "run-multi-family-fuzz.py"
CONFORMANCE_PATH = E2E / "run_isa_conformance.py"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
if str(E2E) not in sys.path:
    sys.path.insert(0, str(E2E))

fuzz = _load_module("run_multi_family_fuzz", FUZZ_PATH)
conf = _load_module("run_isa_conformance", CONFORMANCE_PATH)


def _sample_journal(*, corrupt: bool = False, interrupt_tag: str | None = None) -> str:
    lines = [
        "BEGIN isa_conformance count=6 host_present=1 ticks=100 main_pc=0x01234000",
        "CODE_RANGE lo=0x01235000 hi=0x01237000 min_pc=0x01235080 max_pc=0x01235ec0",
    ]
    samples = [
        ("CAP_GPR", "aabbccdd11223344", 128, "0x00000001"),
        ("CAP_CR_XER", "1122334455667788", 64, "0x20000000"),
        ("CAP_FP_FPSCR", "9988776655443322", 24, "0x00002003"),
        ("CAP_ALTIVEC_VRSAVE", "0102030405060708", 6, "0x78000000"),
        ("CAP_LLSC", "fedcba9876543210", 384, "0xdeadc0de"),
        ("CAP_BRANCH", "123456789abcdef0", 64, "0x00000120"),
    ]
    for tag, dig, cnt, aux in samples:
        if interrupt_tag == tag:
            lines.append(f"FAIL {tag} interrupted")
            continue
        if corrupt and tag == "CAP_FP_FPSCR":
            dig = "0" + dig[1:]
        lines.append(f"PASS {tag} digest={dig} cases={cnt} aux={aux}")
    lines.append("END passed=6 failed=0")
    return "\n".join(lines) + "\n"


class MultiFamilyFuzzUnitTests(unittest.TestCase):
    def test_generate_covers_all_five_families_and_bounds(self):
        for seed in range(10):
            case = fuzz.generate_case(seed, length=25)
            self.assertEqual(len(case["body"]), 25)
            self.assertEqual(case["families"], list(fuzz.FAMILIES))
            self.assertTrue(fuzz.branch_target_in_bounds(case["body"]))
            hx = fuzz.assemble_hex(case)
            self.assertTrue(hx)

    def test_shrink_isolates_single_injected_mutant_word(self):
        case = fuzz.generate_case(3, families=("gpr_cr_xer", "fp", "vmx", "memory"), length=24)
        mutant = 0x7CE53214  # add r7, r5, r6
        seq = case["body"][:11] + [mutant] + case["body"][11:]

        def sim_test(candidate: list[int]) -> tuple[bool, str | None]:
            if mutant in candidate:
                return True, "GPR7"
            return False, None

        reduced, stats = fuzz.shrink(seq, sim_test)
        self.assertEqual(reduced, [mutant])
        self.assertTrue(stats["shrunk"])
        self.assertEqual(stats["final_len"], 1)
        self.assertEqual(stats["first_field"], "GPR7")
        self.assertLess(stats["evals"], len(seq))

    def test_shrink_preserves_first_divergent_field_and_branch_bounds(self):
        # Forward branch skipping 1 word; mutant sits after branch.
        branch_skip = fuzz._b_rel(2)
        filler_a = fuzz._addi(4, 3, 1)
        filler_b = fuzz._addi(5, 3, 2)
        mutant = 0x7CE53214
        seq = [branch_skip, filler_a, filler_b, mutant]
        observed_candidates: list[list[int]] = []

        def sim_test(candidate: list[int]) -> tuple[bool, str | None]:
            observed_candidates.append(list(candidate))
            self.assertTrue(fuzz.branch_target_in_bounds(candidate))
            if mutant in candidate:
                return True, "FPR1"
            return False, None

        reduced, stats = fuzz.shrink(seq, sim_test)
        self.assertEqual(reduced, [mutant])
        self.assertEqual(stats["first_field"], "FPR1")
        self.assertTrue(observed_candidates)

    def test_isa_fp_oracle_smoke(self):
        self.assertTrue(fuzz.verify_isa_fp_oracle_smoke())

    def test_live_binary_shrink_isolates_mutant_when_built(self):
        binary = fuzz.DEFAULT_BINARY
        if not binary.is_file():
            self.skipTest(f"SheepShaver binary not built at {binary}")
        case = fuzz.generate_case(0, length=16)
        mutant = 0x7CE53214
        seq = case["body"][:8] + [mutant] + case["body"][8:]
        pred = fuzz.make_live_shrink_predicate(binary, case, interp_mode="interp", mutant_word=mutant)
        reduced, stats = fuzz.shrink(seq, pred)
        self.assertEqual(reduced, [mutant])
        self.assertEqual(stats["first_field"], "GPR3")


class IsaConformancePolicyTests(unittest.TestCase):
    def test_code_bounds_parsing_and_range_containment(self):
        j_a = _sample_journal()
        bounds = conf.parse_code_bounds(j_a)
        self.assertEqual(bounds.lo, 0x01235000)
        self.assertEqual(bounds.hi, 0x01237000)
        self.assertEqual(bounds.range_arg, "01235000-01237000")
        self.assertTrue(bounds.contains_pcs(bounds))

        outside = conf.CodeBounds(lo=0x01238000, hi=0x0123A000, min_pc=0x01238040, max_pc=0x01238F00)
        self.assertFalse(bounds.contains_pcs(outside))

    def test_conformance_comparator_accepts_identical_and_rejects_mismatch(self):
        j_a = _sample_journal()
        j_b = _sample_journal()
        ok, errs, digests_a, _ = conf.compare_conformance_journals(j_a, j_b)
        self.assertTrue(ok, errs)
        self.assertEqual(len(digests_a), len(conf.REQUIRED_CAPSULES))

        mutated = conf.mutate_journal_digest(j_b, tag="CAP_GPR")
        ok_bad, errs_bad, _, _ = conf.compare_conformance_journals(j_a, mutated)
        self.assertFalse(ok_bad)
        self.assertTrue(any("digest mismatch for CAP_GPR" in e for e in errs_bad))

    def test_conformance_rejects_precommit_interrupted_journal(self):
        j_a = _sample_journal()
        j_crashed = _sample_journal(interrupt_tag="CAP_LLSC")
        ok, errs, _, _ = conf.compare_conformance_journals(j_a, j_crashed)
        self.assertFalse(ok)
        self.assertTrue(any("interrupted" in e for e in errs))


if __name__ == "__main__":
    unittest.main()
