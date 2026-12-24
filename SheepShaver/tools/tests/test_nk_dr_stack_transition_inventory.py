#!/usr/bin/env python3
"""Executable contract tests for the exact-v02.27 r1-writer census."""

import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import re
import unittest


TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER = TOOLS_DIR.parent
for _sub in (TOOLS_DIR, TOOLS_DIR / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import nk_dr_stack_transition_inventory as subject


class NkDrStackTransitionInventoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fixture = subject.load_json_strict(subject.DEFAULT_FIXTURE)
        cls.manifest = subject.load_json_strict(subject.DEFAULT_SEAM_MANIFEST)

    def fixture_copy(self):
        return copy.deepcopy(self.fixture)

    def test_committed_inventory_is_exact_and_non_vacuous(self):
        self.assertEqual(subject.validate_fixture(self.fixture, self.manifest), {
            "candidates": 53,
            "dependents": 93,
            "companions": 24,
            "supplementary": 39,
            "tables": 2,
            "semantic": 116,
            "explicit_reject": 78,
            "conditional": 17,
        })
        candidates = self.fixture["candidates"]
        self.assertEqual(candidates[0]["pc"], "0x680633cc")
        self.assertEqual(candidates[-1]["pc"], "0x6806fd10")
        self.assertEqual(
            [candidate["pc"] for candidate in candidates
             if candidate["write_shape"] == "string-load-dynamic"],
            [
                "0x6806a9bc", "0x6806aa1c", "0x6806aa64",
                "0x6806aa84", "0x6806aad0", "0x6806ab2c",
                "0x6806ab70", "0x6806abd4", "0x6806abfc",
            ],
            "dynamic lswx is the conservative population a first-destination scan misses",
        )

    def test_versioned_semantic_events_are_narrow_and_exact(self):
        semantic = {
            (candidate["pc"], candidate["opcode_be"], candidate["semantic_role"])
            for candidate in (self.fixture["candidates"] +
                              self.fixture["companion_candidates"])
            if candidate["evidence_disposition"] == subject.DISPOSITION_SEMANTIC
        }
        self.assertEqual(semantic, {
            ("0x680688c0", "38360008", "activation-stack-replacement"),
            ("0x6806c4b8", "7c3f312e", "generic-bank-save"),
            ("0x6806c4c0", "7c3f382e", "generic-bank-load"),
            ("0x6806d29c", "903f0050", "fixed-bank-save-msp"),
            ("0x6806d2a4", "803f004c", "fixed-bank-load-isp"),
            ("0x6806d7b0", "903f0048", "exception-bank-save-usp"),
            ("0x6806d7b4", "803f004c", "exception-bank-load-isp"),
            ("0x6806d7c4", "803f0050", "exception-bank-load-msp"),
            ("0x680633cc", "7c812378", "same-bank.decoded-handler-a7-assignment"),
            ("0x680661ec", "38360004", "dependent-update.a6-generic-unlk"),
            ("0x68068868", "38360004", "dependent-update.a6-optimized-unlk"),
            ("0x68068994", "90230004", "non-transition.movem-a7-register-store"),
            ("0x680689a8", "7c611b78", "same-bank.movem-predecrement-a7-writeback"),
            ("0x68068ae4", "38230004", "same-bank.movem-postincrement-a7-writeback"),
            ("0x6806e8b0", "38231000", "cold-entry.init-stack-seed"),
			("0x6806e190", "9023010c", "context.save-r1-keyed-typed"),
			("0x6806e1a0", "8023010c", "context.restore-r1-keyed-typed"),
        })
        for candidate in self.fixture["candidates"] + self.fixture[
                "companion_candidates"]:
            self.assertNotIn("realm", candidate)
            self.assertNotIn("owner", candidate)
            self.assertLessEqual(len(candidate["operand_gprs"]), 3)
            self.assertEqual(int(candidate["successor"]["pc"], 16),
                             int(candidate["pc"], 16) + 4)

    def test_movec_vbr_rows_are_explicitly_conditional(self):
        conditional = [
            (row["pc"], row["semantic_role"])
            for row in self.fixture["supplementary_adapters"]
            if (row["evidence_disposition"] == subject.DISPOSITION_CONDITIONAL and
                row["semantic_role"].startswith("conditional.movec-"))
        ]
        self.assertEqual(conditional, [
            ("0x6806c81c", "conditional.movec-vbr-indexed-write"),
            ("0x6806c820", "conditional.movec-vbr-write-successor"),
        ])

    def test_raw_and_post_plan_provenance_are_distinct(self):
        sources = self.fixture["source_artifacts"]
        self.assertEqual(sources["raw_decoded_rom"]["md5"],
                         subject.RAW_ARTIFACT_MD5)
        self.assertEqual(sources["post_plan_runtime_image"]["md5"],
                         subject.POST_PLAN_ARTIFACT_MD5)
        self.assertNotEqual(sources["raw_decoded_rom"]["sha256"],
                            sources["post_plan_runtime_image"]["sha256"])
        self.assertEqual(self.fixture["scan"]["raw_candidate_count"], 43)
        self.assertEqual(self.fixture["scan"]["raw_dependent_count"], 88)
        self.assertEqual(self.fixture["scan"]["candidate_count"], 53)
        self.assertEqual(self.fixture["scan"]["dependent_count"], 93)
        all_records = (self.fixture["candidates"] +
                       self.fixture["companion_candidates"] +
                       self.fixture["supplementary_adapters"])
        post_plan = [row for row in all_records
                     if row["source_phase"] == subject.SOURCE_POST_PLAN]
        self.assertEqual(
            {row["pc"] for row in post_plan},
            {"0x6806%02x%02x" % (page, offset)
             for page in range(0xf9, 0xfe)
             for offset in (0x00, 0x04, 0x0c, 0x10)},
        )

        wrong_manifest = copy.deepcopy(self.manifest)
        wrong_manifest["runtime_admission"]["decoded_rom_sha256"] = "0" * 64
        with self.assertRaisesRegex(subject.InventoryError,
                                    "raw decoded-ROM identity mismatch"):
            subject.validate_fixture(self.fixture, wrong_manifest)
        wrong_manifest = copy.deepcopy(self.manifest)
        wrong_manifest["evidence_artifact"]["sha256"] = "0" * 64
        with self.assertRaisesRegex(subject.InventoryError,
                                    "post-plan evidence identity mismatch"):
            subject.validate_fixture(self.fixture, wrong_manifest)

    def test_companion_census_keeps_save_halves_separate(self):
        companions = self.fixture["companion_candidates"]
        self.assertEqual(len(companions), 24)
        generic = next(item for item in companions
                       if item["pc"] == "0x6806c4b8")
        self.assertEqual(generic["operand_gprs"], [1, 31, 6])
        self.assertEqual(generic["successor"], {
            "pc": "0x6806c4bc", "opcode_be": "4d08cb82"})
        dynamic = [item for item in companions
                   if item["write_shape"] == "string-r1-store-dynamic"]
        self.assertEqual(len(dynamic), 10)
        self.assertTrue(all(item["operand_gprs"][0] in {3, 7}
                            for item in dynamic),
                        "stswx names its source-start register, not forged r1")

    def test_cli_validates_without_a_private_asset(self):
        result = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "diagnostics" /
                                  "nk_dr_stack_transition_inventory.py")],
            text=True, capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            result.stdout.strip(),
            "PASS nk-dr-r1-writer-inventory candidates=53 dependents=93 "
            "companions=24 supplementary=39 tables=2 semantic=116 "
            "explicit_reject=78 conditional=17 "
            "artifacts=not-requested",
        )

    def test_exact_retained_artifacts_rescan_to_the_fixture_when_available(self):
        raw_configured = os.environ.get("NS_NK_DR_R1_RAW_ARTIFACT")
        post_configured = os.environ.get("NS_NK_DR_R1_POST_PLAN_ARTIFACT")
        if not raw_configured and not post_configured:
            self.skipTest("set both NS_NK_DR_R1_*_ARTIFACT variables for the private-asset gate")
        self.assertTrue(raw_configured and post_configured,
                        "raw and post-plan artifact variables are an exact pair")
        raw_artifact = Path(raw_configured)
        post_artifact = Path(post_configured)
        self.assertTrue(raw_artifact.is_file(), "configured raw artifact is missing")
        self.assertTrue(post_artifact.is_file(),
                        "configured post-plan artifact is missing")
        result = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "diagnostics" /
                                  "nk_dr_stack_transition_inventory.py"),
             "--raw-artifact", str(raw_artifact),
             "--post-plan-artifact", str(post_artifact)],
            text=True, capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("artifacts=verified", result.stdout)

    def test_wrong_or_truncated_artifact_fails_closed(self):
        with tempfile.TemporaryDirectory(prefix="nk-dr-r1-artifact-") as tmp:
            bad = Path(tmp) / "bad.bin"
            bad.write_bytes(b"\0" * subject.ARTIFACT_SIZE)
            with self.assertRaisesRegex(subject.InventoryError,
                                        "raw artifact MD5 mismatch"):
                subject.verify_artifacts(bad, bad, self.fixture)
            bad.write_bytes(b"\0" * 4)
            with self.assertRaisesRegex(subject.InventoryError,
                                        "raw artifact size mismatch"):
                subject.verify_artifacts(bad, bad, self.fixture)

    def test_artifact_cli_requires_an_exact_pair(self):
        result = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "diagnostics" /
                                  "nk_dr_stack_transition_inventory.py"),
             "--raw-artifact", "/does/not/matter"],
            text=True, capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 1)
        self.assertIn("requires both", result.stderr)

    def test_direct_replacement_and_old_r1_dependency_are_distinct(self):
        # addi r1,r3,4 replaces r1; addi r1,r1,4 is ordinary stack-relative
        # arithmetic and is deliberately outside this inventory.
        self.assertEqual(subject.classify_word(0x38230004), {
            "encoding": "addi", "write_shape": "direct-gpr"})
        self.assertIsNone(subject.classify_word(0x38210004))
        self.assertEqual(subject.classify_dependent_word(0x38210004), {
            "encoding": "addi", "write_shape": "old-r1-arithmetic"})
        # mr r1,r3 is the architectural or r1,r3,r3 encoding.
        self.assertEqual(subject.classify_word(0x7c611b78), {
            "encoding": "or", "write_shape": "direct-gpr"})

    def test_dependent_update_population_is_exact_and_disjoint(self):
        rows = self.fixture["dependent_candidates"]
        self.assertEqual(len(rows), 93)
        self.assertEqual(rows[0]["pc"], "0x68060b88")
        self.assertEqual(rows[-1]["pc"], "0x6806fd08")
        self.assertEqual(
            {row["pc"] for row in rows
             if row["source_phase"] == subject.SOURCE_POST_PLAN},
            {"0x6806%02x08" % page for page in range(0xf9, 0xfe)},
        )
        self.assertTrue(all(subject.classify_word(int(row["opcode_be"], 16))
                            is None for row in rows))
        self.assertEqual(
            {row["write_shape"] for row in rows},
            {"old-r1-arithmetic", "update-address-r1"},
        )
        self.assertEqual(
            sum(row["evidence_disposition"] == subject.DISPOSITION_REJECT
                for row in rows),
            5,
            "only the five post-plan veneer updates remain fail-closed",
        )

    def test_update_forms_write_r1_even_when_the_data_register_is_not_r1(self):
        self.assertEqual(subject.classify_dependent_word(0x9701fffc), {
            "encoding": "stwu", "write_shape": "update-address-r1"})
        self.assertEqual(subject.dependent_source_gprs(
            0x9701fffc, subject.classify_dependent_word(0x9701fffc)), [24, 1])
        self.assertEqual(subject.classify_dependent_word(0x84c1fffc), {
            "encoding": "lwzu", "write_shape": "update-address-r1"})
        self.assertEqual(subject.dependent_source_gprs(
            0x84c1fffc, subject.classify_dependent_word(0x84c1fffc)), [1])

    def test_r1_source_and_update_base_are_not_false_destinations(self):
        self.assertIsNone(subject.classify_word(0x90230004))  # stw r1,4(r3)
        self.assertIsNone(subject.classify_word(0x9701fffc))  # stwu r24,-4(r1)
        self.assertIsNone(subject.classify_word(0x7c2903a6))  # mtctr r1

    def test_multiple_and_string_loads_are_conservative(self):
        def d_form(primary, rt, ra, imm=0):
            return (primary << 26) | (rt << 21) | (ra << 16) | (imm & 0xffff)

        def x_form(rt, ra, rb, xo):
            return ((31 << 26) | (rt << 21) | (ra << 16) |
                    (rb << 11) | (xo << 1))

        # lmw r0,... writes r0..r31, including r1; r2 starts above it.
        self.assertEqual(subject.classify_word(d_form(46, 0, 3)), {
            "encoding": "lmw", "write_shape": "multiple-load"})
        self.assertIsNone(subject.classify_word(d_form(46, 2, 3)))
        # lswi r31,...,12 wraps r31,r0,r1; 8 bytes stops at r0.
        self.assertEqual(subject.classify_word(x_form(31, 3, 12, 597)), {
            "encoding": "lswi", "write_shape": "string-load"})
        self.assertIsNone(subject.classify_word(x_form(31, 3, 8, 597)))
        # lswx has a runtime XER count, so any independent instance may reach r1.
        self.assertEqual(subject.classify_word(x_form(7, 3, 16, 533)), {
            "encoding": "lswx", "write_shape": "string-load-dynamic"})
        self.assertIsNone(subject.classify_word(x_form(7, 1, 16, 533)))

    def test_xo_overflow_bit_is_not_folded_into_the_opcode(self):
        def xo_form(rt, ra, rb, xo, oe):
            return ((31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) |
                    (oe << 10) | (xo << 1))

        plain = xo_form(1, 3, 4, 266, 0)  # add r1,r3,r4
        overflow = xo_form(1, 3, 4, 266, 1)  # addo r1,r3,r4
        self.assertEqual(subject.classify_word(plain), {
            "encoding": "add", "write_shape": "direct-gpr"})
        self.assertEqual(subject.classify_word(overflow), {
            "encoding": "addo", "write_shape": "direct-gpr"})
        self.assertEqual(subject.source_gprs(
            overflow, subject.classify_word(overflow)), [3, 4])
        self.assertIsNone(subject.classify_word(xo_form(1, 1, 4, 266, 1)))

    def test_supplementary_bank_context_rows_and_tables_are_exact(self):
        rows = {row["id"]: row
                for row in self.fixture["supplementary_adapters"]}
        self.assertEqual(len(rows), 39)
        self.assertEqual(
            {row["id"] for row in rows.values()
             if row["evidence_disposition"] == subject.DISPOSITION_SEMANTIC},
            {
                "generic-selector.sr-copy", "generic-selector.old-mode",
                "generic-selector.new-mode", "generic-selector.successor",
                "move-usp.write", "move-usp.write-successor",
                "move-usp.read", "move-usp.read-successor",
				"context.save-r1", "context.restore-r1",
            },
        )
        self.assertEqual(rows["move-usp.write"]["operand_gprs"], [4, 31])
        self.assertEqual(rows["move-usp.read"]["operand_gprs"], [31])
        self.assertEqual(rows["movec.indexed-read"]["operand_gprs"], [31, 6])
        self.assertEqual(rows["movec.indexed-write"]["operand_gprs"],
                         [7, 31, 6])
        self.assertEqual(rows["context.restore-r1"]["operand_gprs"], [3])
        self.assertEqual(rows["reset.load-pc"]["successor"], {
            "pc": "0x6806e9bc", "opcode_be": "3b800000"})
        for page in range(0xf9, 0xfe):
            veneer = rows["patched-veneer.%x" % (0x68060000 + page * 0x100)]
            self.assertEqual(veneer["source_phase"], subject.SOURCE_POST_PLAN)
            self.assertEqual(veneer["evidence_disposition"],
                             subject.DISPOSITION_REJECT)

        tables = {row["id"]: row
                  for row in self.fixture["supplementary_tables"]}
        self.assertEqual(tables["generic-stack-selector"]["bytes"],
                         "48484c50")
        self.assertEqual(tables["movec-control-index"]["length_bytes"], 16)
        self.assertEqual(tables["movec-control-index"]["bytes"],
                         "585c600000000000485464504c000000")
        self.assertIn("c7c0+ is distinct data",
                      tables["movec-control-index"]["claim_limit"])

    def test_inventory_mutations_fail_closed(self):
        missing = self.fixture_copy()
        missing["candidates"].pop()
        with self.assertRaisesRegex(subject.InventoryError,
                                    "exact tuple census mismatch"):
            subject.validate_fixture(missing, self.manifest)

        changed = self.fixture_copy()
        changed["candidates"][0]["opcode_be"] = "7c611b78"
        with self.assertRaisesRegex(subject.InventoryError,
                                    "operand_gprs.*mismatch|duplicate candidate tuple|"
                                    "exact tuple census mismatch"):
            subject.validate_fixture(changed, self.manifest)

        authority = self.fixture_copy()
        authority["candidates"][0]["realm"] = "physical"
        with self.assertRaisesRegex(subject.InventoryError, "unknown=.*realm"):
            subject.validate_fixture(authority, self.manifest)

        forged_disposition = self.fixture_copy()
        forged_disposition["candidates"][0]["evidence_disposition"] = (
            subject.DISPOSITION_REJECT)
        with self.assertRaisesRegex(subject.InventoryError,
                                    "versioned evidence mismatch"):
            subject.validate_fixture(forged_disposition, self.manifest)

        forged_successor = self.fixture_copy()
        forged_successor["candidates"][0]["successor"]["opcode_be"] = "00000000"
        with self.assertRaisesRegex(subject.InventoryError,
                                    "exact evidence record digest mismatch"):
            subject.validate_fixture(forged_successor, self.manifest)

        forged_phase = self.fixture_copy()
        forged_phase["candidates"][0]["source_phase"] = (
            subject.SOURCE_POST_PLAN)
        with self.assertRaisesRegex(subject.InventoryError,
                                    "source_phase.*provenance mismatch"):
            subject.validate_fixture(forged_phase, self.manifest)

        forged_supplementary = self.fixture_copy()
        forged_supplementary["supplementary_adapters"][0][
            "operand_gprs"] = [31]
        with self.assertRaisesRegex(subject.InventoryError,
                                    "exact versioned adapter mismatch"):
            subject.validate_fixture(forged_supplementary, self.manifest)

        widened_table = self.fixture_copy()
        widened_table["supplementary_tables"][1]["length_bytes"] = 48
        with self.assertRaisesRegex(subject.InventoryError,
                                    "exact versioned table mismatch"):
            subject.validate_fixture(widened_table, self.manifest)

    def test_duplicate_json_keys_are_rejected(self):
        with tempfile.TemporaryDirectory(prefix="nk-dr-r1-json-") as tmp:
            path = Path(tmp) / "duplicate.json"
            path.write_text('{"schema_version":1,"schema_version":1}',
                            encoding="utf-8")
            with self.assertRaisesRegex(subject.InventoryError,
                                        "duplicate JSON key"):
                subject.load_json_strict(path)

    def test_source_firewall_keeps_inventory_out_of_production(self):
        tokens = ("nk_dr_stack_transition_inventory",
                  "v02.27-r1-writers")
        suffixes = {".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm"}
        offenders = []
        for path in (SHEEPSHAVER / "src").rglob("*"):
            if path.is_file() and path.suffix in suffixes:
                text = path.read_text(encoding="utf-8", errors="replace")
                if any(token in text for token in tokens):
                    offenders.append(str(path.relative_to(SHEEPSHAVER)))
        self.assertEqual(offenders, [],
                         "a static inventory must not become runtime authority")

        tool = (TOOLS_DIR / "diagnostics/nk_dr_stack_transition_inventory.py").read_text(
            encoding="utf-8")
        for forbidden in (
                "import capstone", "from capstone", "ReadMacInt", "WriteMacInt",
                "StackRef", "TypedRef.known", "guest_data_mmu", "paged_mmu"):
            self.assertNotIn(forbidden, tool)

        # WAS an exact occurrence COUNT of 2 in the Makefile. A count is a
        # proxy, not the property: it says nothing about WHICH targets run the
        # inventory, it passes if both mentions land in one target, and it goes
        # red for an unrelated target that merely adds a third mention -- which
        # is what #1326's `test-tools-ci` did. Assert the named targets instead,
        # so the test breaks only when a gate actually stops running it.
        makefile = (SHEEPSHAVER / "Makefile").read_text(encoding="utf-8")
        seam_recipe = re.search(r"^test-nk-dr-seam-manifest:.*?(?=\n[^\t\n#])",
                                makefile, re.S | re.M)
        self.assertIsNotNone(
            seam_recipe, "Makefile target 'test-nk-dr-seam-manifest' is gone -- this "
                         "gate lost its runner rather than its assertion")
        self.assertIn("test_nk_dr_stack_transition_inventory", seam_recipe.group(0),
                      "'test-nk-dr-seam-manifest' no longer runs the inventory gate")

        sheep_recipe = re.search(r"^test-sheep:.*?(?=\n[^\t\n#])",
                                 makefile, re.S | re.M)
        self.assertIsNotNone(
            sheep_recipe, "Makefile target 'test-sheep' is gone -- this gate lost its "
                          "runner rather than its assertion")
        self.assertIn("TEST_SHEEP_MANIFEST := mk/test-sheep.txt", makefile,
                      "Makefile no longer binds TEST_SHEEP_MANIFEST to mk/test-sheep.txt")
        self.assertIn("$(TEST_SHEEP_MODULES)", sheep_recipe.group(0),
                      "'test-sheep' no longer consumes $(TEST_SHEEP_MODULES)")
        manifest = (SHEEPSHAVER / "mk/test-sheep.txt").read_text(encoding="utf-8")
        sheep_modules = [
            tok
            for line in manifest.splitlines()
            for tok in line.split("#", 1)[0].split()
        ]
        self.assertIn("test_nk_dr_stack_transition_inventory", sheep_modules,
                      "'test-sheep' (mk/test-sheep.txt) no longer runs the inventory gate")


if __name__ == "__main__":
    unittest.main()
