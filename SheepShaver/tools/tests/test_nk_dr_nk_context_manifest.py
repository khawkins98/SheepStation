#!/usr/bin/env python3
"""Static contract for the separate exact NK context-transfer evidence table."""

import json
from pathlib import Path
import re
import unittest


TOOLS = Path(__file__).resolve().parents[1]
MANIFEST = TOOLS / "nk-dr-seams/v1/v02.27-nk-context-transfer.json"
OBSERVER = (TOOLS.parent / "src/machine/nk_dr_boundary_observer.cpp").read_text()


class NkContextTransferManifestTests(unittest.TestCase):
    def test_exact_v0227_bytes_and_relocation_are_pinned(self):
        data = json.loads(MANIFEST.read_text())
        self.assertEqual(data["manifest_kind"], "nk-context-transfer-adapters")
        self.assertEqual(data["runtime_admission"]["rom_family"], "v02.27")
        self.assertEqual(data["runtime_admission"]["relocation_delta"], "0x4f400000")
        expected = [
            (0x50312B68, 0x00F12B68, "81010004"),
            (0x50312B6C, 0x00F12B6C, "9106010c"),
            (0x50312B70, 0x00F12B70, "90460114"),
            (0x50312C38, 0x00F12C38, "8106010c"),
            (0x50312C40, 0x00F12C40, "91010004"),
            (0x50312C44, 0x00F12C44, "839d0210"),
        ]
        actual = []
        for event in data["events"]:
            static = int(event["static_pc"], 16)
            relocated = int(event["relocated_pc"], 16)
            self.assertEqual(static - relocated, 0x4F400000)
            actual.append((static, relocated, event["opcode_be"]))
            self.assertRegex(OBSERVER, rf"0x{relocated:08x}u")
            self.assertRegex(OBSERVER, rf"0x{int(event['opcode_be'], 16):08x}u")
        self.assertEqual(actual, expected)

    def test_relationships_are_two_bounded_three_word_compounds(self):
        data = json.loads(MANIFEST.read_text())
        event_ids = {event["id"] for event in data["events"]}
        self.assertEqual(len(data["relationships"]), 2)
        for relation in data["relationships"]:
            self.assertEqual(len(relation["ordered_events"]), 3)
            self.assertTrue(set(relation["ordered_events"]) <= event_ids)
        self.assertIn("ContextSwitch save", data["relationships"][0]["effect"])
        self.assertIn("committed generation", data["relationships"][0]["effect"])
        self.assertIn("same-key typed snapshot", data["relationships"][1]["effect"])
        self.assertIn("ContextSwitch restore", data["relationships"][1]["effect"])
        self.assertIn("never establish StackRef", data["claim_limit"])

    def test_scoped_child_lineage_cross_manifest_contract_is_fail_closed(self):
        data = json.loads(MANIFEST.read_text())
        lineage = data["scoped_child_lineage"]
        self.assertEqual(lineage["external_manifest"], "v02.27.json")
        self.assertEqual(
            lineage["ordered_nk_relationships"],
            [
                "runalternatecontext-save-r1",
                "runalternatecontext-restore-r1",
                "runalternatecontext-save-r1",
                "runalternatecontext-restore-r1",
            ],
        )
        self.assertIn("context.save-r1", lineage["ordered_external_events"])
        self.assertIn("context.restore-r1-successor", lineage["ordered_external_events"])
        self.assertIn("conditional linked native call", " ".join(
            lineage["ordered_external_events"]
        ))
        self.assertIn("never enters the canonical NK receipt table", lineage["claim_limit"])
        self.assertIn("never grants general exception authority", lineage["claim_limit"])
        self.assertEqual(lineage["evidence"]["portable_oracle"], "unavailable")
        self.assertIn("20260824-113855.21315", lineage["live_join_ref"])
        self.assertIn("3343 terminal envelopes", lineage["live_join_ref"])
        self.assertIn("frame identity", data["claim_limit"])
        self.assertIn("never establish StackRef", data["claim_limit"])


if __name__ == "__main__":
    unittest.main()
