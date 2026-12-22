#!/usr/bin/env python3
"""Exact-v02.27 projection for the scoped RAC scheduler-save compound."""

import copy
import json
from pathlib import Path
import unittest


TOOLS = Path(__file__).resolve().parents[1]
MANIFEST = TOOLS / "nk-dr-seams/v1/v02.27-rac-scheduler-save.json"
OBSERVER = (TOOLS.parent / "src/machine/nk_dr_boundary_observer.cpp").read_text()

EXPECTED = [
    ("nk.rac.scheduler-save-ewa-r1-read", 0x503245A0, 0x00F245A0,
     "810e0004", [14]),
    ("nk.rac.scheduler-save-cb-r1-store", 0x503245A4, 0x00F245A4,
     "9106010c", [6, 8]),
    ("nk.rac.scheduler-save-successor", 0x503245A8, 0x00F245A8,
     "90460114", [6]),
]


def validate_projection(data):
    if data.get("manifest_kind") != "rac-scheduler-save-adapters":
        raise ValueError("manifest kind drift")
    events = data.get("events", [])
    actual = []
    for event in events:
        static = int(event["static_pc"], 16)
        relocated = int(event["relocated_pc"], 16)
        if static - relocated != 0x4F400000:
            raise ValueError("relocation drift")
        actual.append((event["id"], static, relocated,
                       event["opcode_be"], event["operands"]))
    if actual != EXPECTED:
        raise ValueError("exact scheduler projection drift")
    ordered = data["relationships"][0]["ordered_events"]
    if ordered != [item[0] for item in EXPECTED]:
        raise ValueError("scheduler order drift")


class RacSchedulerSaveManifestTests(unittest.TestCase):
    def test_exact_v0227_projection_matches_runtime_sites(self):
        data = json.loads(MANIFEST.read_text())
        validate_projection(data)
        self.assertEqual(data["runtime_admission"]["rom_family"], "v02.27")
        self.assertEqual(data["external_manifest"],
                         "v02.27-nk-context-transfer.json")
        for _, _, relocated, opcode, _ in EXPECTED:
            self.assertIn(f"0x{relocated:08x}u", OBSERVER)
            self.assertIn(f"0x{int(opcode, 16):08x}u", OBSERVER)

    def test_claim_is_scoped_and_non_minting(self):
        data = json.loads(MANIFEST.read_text())
        limit = data["claim_limit"]
        self.assertIn("does not stage or commit BoundaryState", limit)
        self.assertIn("mint numeric authority", limit)
        self.assertIn("replay drift rejects", limit)
        self.assertIn("unique active RunAlternateContext child",
                      data["required_scoped_state"])
        self.assertEqual(data["evidence"]["portable_oracle"], "unavailable")

    def test_opcode_or_address_drift_fails_closed(self):
        data = json.loads(MANIFEST.read_text())
        for field, value, message in (
            ("opcode_be", "60000000", "exact scheduler projection drift"),
            ("relocated_pc", "0x00f245ac", "relocation drift"),
        ):
            mutated = copy.deepcopy(data)
            mutated["events"][1][field] = value
            with self.assertRaisesRegex(ValueError, message):
                validate_projection(mutated)


if __name__ == "__main__":
    unittest.main()
