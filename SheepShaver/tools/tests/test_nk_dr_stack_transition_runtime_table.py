#!/usr/bin/env python3
"""Keep the production #1092 exact-opcode table equal to its evidence fixture."""

import json
from pathlib import Path
import re
import unittest


TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parent
FIXTURE = TOOLS / "nk-dr-seams/v1/v02.27-r1-writers.json"
TABLE = ROOT / "src/machine/nk_dr_stack_transition_table.inc"
OBSERVER = ROOT / "src/machine/nk_dr_boundary_observer.cpp"

ROW = re.compile(
    r"\{ 0x([0-9a-f]{8})u, 0x([0-9a-f]{8})u, "
    r"0x([0-9a-f]{8})u, 0x([0-9a-f]{8})u, "
    r"([0-3]), ([0-3]), (-?\d+), (-?\d+), (-?\d+) \},")


class RuntimeTableTests(unittest.TestCase):
    def expected(self):
        fixture = json.loads(FIXTURE.read_text(encoding="utf-8"))
        rows = []
        seen = set()
        for kind, key in enumerate((
                "candidates", "dependent_candidates", "companion_candidates",
                "supplementary_adapters")):
            for item in fixture[key]:
                identity = (item["pc"], item["opcode_be"])
                if identity in seen:
                    continue
                seen.add(identity)
                operands = (item["operand_gprs"] + [-1, -1, -1])[:3]
                rows.append((
                    int(item["pc"], 16), int(item["opcode_be"], 16),
                    int(item["successor"]["pc"], 16),
                    int(item["successor"]["opcode_be"], 16), kind,
                    (2 if item["semantic_role"].startswith("conditional.movec-")
                     else 3 if item["evidence_disposition"] == "conditional-event"
                     else 1 if item["evidence_disposition"] == "semantic-event"
                     else 0),
                    *operands,
                ))
        return sorted(rows)

    def actual(self):
        rows = []
        for match in ROW.finditer(TABLE.read_text(encoding="utf-8")):
            values = match.groups()
            rows.append(tuple(int(value, 16) if index < 4 else int(value)
                              for index, value in enumerate(values)))
        return rows

    def test_runtime_table_is_the_complete_exact_fixture_projection(self):
        actual = self.actual()
        self.assertEqual(len(actual), 202)
        self.assertEqual(actual, self.expected())
        self.assertEqual(len(actual), len({row[:2] for row in actual}))

    def test_production_table_contains_no_authority_fields(self):
        text = TABLE.read_text(encoding="utf-8")
        for forbidden in ("StackRef", "TypedRef", "realm", "owner", "epoch"):
            self.assertNotIn(forbidden, text)

    def test_every_reject_has_an_explicit_authority_effect(self):
        reject_pcs = {row[0] for row in self.actual() if row[5] != 1}
        source = OBSERVER.read_text(encoding="utf-8")
        body = source.split(
            "StackTransitionAuthorityEffect stack_transition_authority_effect", 1
        )[1].split("const char *target_disposition_name", 1)[0]
        classified = {int(pc, 16) for pc in re.findall(r"case 0x([0-9a-f]{8})u", body)}
        self.assertEqual(classified, reject_pcs)
        self.assertIn("return STACK_EFFECT_UNCLASSIFIED", body)

    def test_census_only_vector_rejects_do_not_invalidate_bank_authority(self):
        source = OBSERVER.read_text(encoding="utf-8")
        body = source.split(
            "StackTransitionAuthorityEffect stack_transition_authority_effect", 1
        )[1].split("const char *target_disposition_name", 1)[0]
        census = body.split("return STACK_EFFECT_CENSUS_ONLY", 1)[0]
        expected = {
            0x68067BC4,
            0x6806A9BC, 0x6806A9C0, 0x6806AA1C, 0x6806AA24,
            0x6806AA64, 0x6806AA68, 0x6806AA84, 0x6806AA8C,
            0x6806AAD0, 0x6806AAD4, 0x6806AB2C, 0x6806AB30,
            0x6806AB70, 0x6806AB78, 0x6806ABD4, 0x6806ABD8,
            0x6806ABFC, 0x6806AC04,
            0x68068A18, 0x68068C88, 0x68068CA4,
            0x6806C78C, 0x6806C790, 0x6806C81C, 0x6806C820,
            0x6806C82C, 0x6806C838, 0x6806EA04,
            0x6806E9D8, 0x6806E9DC, 0x6806E9E0, 0x6806E9E4,
        }
        self.assertEqual(
            {int(pc, 16) for pc in re.findall(r"case 0x([0-9a-f]{8})u", census)},
            expected,
        )
        reject = source.split("void stack_transition_reject", 1)[1].split(
            "bool stack_transition_movec", 1
        )[0]
        self.assertIn("STACK_EFFECT_INVALIDATE_CURSOR_CORRELATIONS", reject)

    def test_cursor_only_reject_group_is_exact_and_separate(self):
        source = OBSERVER.read_text(encoding="utf-8")
        body = source.split(
            "StackTransitionAuthorityEffect stack_transition_authority_effect", 1
        )[1].split("const char *target_disposition_name", 1)[0]
        cursor = body.split("return STACK_EFFECT_CENSUS_ONLY", 1)[1].split(
            "return STACK_EFFECT_INVALIDATE_CURSOR_CORRELATIONS", 1
        )[0]
        self.assertEqual(
            {int(pc, 16) for pc in re.findall(r"case 0x([0-9a-f]{8})u", cursor)},
            {
                0x680633EC, 0x680657F8,
                0x680658D0, 0x680658F0, 0x68065910, 0x68065930,
                0x68065950, 0x68065970, 0x68068694, 0x68068788,
                0x680687C4, 0x68068BD0, 0x68068E08, 0x680697E0,
                0x680698B0, 0x6806C1F4, 0x6806C2F0,
                0x6806C7E4, 0x6806C7F0,
            },
        )

    def test_capacity_loss_is_report_only_not_authority_invalidation(self):
        source = OBSERVER.read_text(encoding="utf-8")
        tuple_full = source.split(
            "g_stack_census.tuple_count == kStackTransitionTupleCapacity", 1
        )[1].split("}", 1)[0]
        self.assertNotIn("stack_epoch_invalidate", tuple_full)
        for capacity in (
            "g_ordinary_epoch.receipt_count == kOrdinaryReceiptCapacity",
            "g_ordinary_epoch.count == kOrdinaryEpochCapacity",
            "g_ordinary_epoch.target_count == kTargetLifecycleCapacity",
            "g_ordinary_epoch.mismatch_count == kTargetMismatchCapacity",
            "g_exception_census.count == kExceptionEpochCapacity",
        ):
            block = source.split(capacity, 1)[1].split("}", 1)[0]
            self.assertNotIn("stack_epoch_invalidate", block, capacity)


if __name__ == "__main__":
    unittest.main()
