import importlib.util
import unittest
from pathlib import Path


MODULE_PATH = Path(__file__).resolve().parents[1] / "diagnostics" / "ss-sfx-postmortem.py"
SPEC = importlib.util.spec_from_file_location("ss_sfx_postmortem", MODULE_PATH)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


def capsule(records=None, **overrides):
    value = {
        "state": "frozen",
        "queue_valid": True,
        "queue_base": "0x12340000",
        "probe": {"captured": 1, "r4": "0x20", "ea": "0x12340020"},
        "queue_records": records if records is not None else [
            {"index": i, "hex": "00" * 0x20} for i in range(350)
        ],
    }
    value.update(overrides)
    return value


class SfxPostmortemTest(unittest.TestCase):
    def test_opcode_cells_are_exact_and_payload_residue_is_separate(self):
        records = capsule()["queue_records"]
        records[1]["hex"] = "01" + "00" * 31
        records[349]["hex"] = "08" + "00" * 30 + "7f"
        records[7]["hex"] = "00ff" + "00" * 30

        summary = MODULE.decode_capsule(capsule(records))

        self.assertEqual(summary["candidate_count"], 2)
        self.assertEqual(
            [item["opcode_ea"] for item in summary["candidates"]],
            ["0x12340020", "0x12342ba0"],
        )
        self.assertEqual(
            [item["opcode_name"] for item in summary["candidates"]],
            ["PlaySFX", "SetSFXAll"],
        )
        self.assertEqual(summary["payload_only_count"], 1)
        self.assertEqual(summary["payload_only_records"][0]["index"], 7)
        self.assertEqual(
            summary["trace_region_batches"],
            ["0x12340020:0x1,0x12342ba0:0x1"],
        )

    def test_trace_regions_are_batched_at_the_shipped_four_region_limit(self):
        records = capsule()["queue_records"]
        for index in range(5):
            records[index]["hex"] = "02" + "00" * 31
        summary = MODULE.decode_capsule(capsule(
            records, probe={"captured": 1, "r4": "0x0", "ea": "0x12340000"}))
        self.assertEqual(len(summary["trace_region_batches"]), 2)
        self.assertEqual(summary["trace_region_batches"][1], "0x12340080:0x1")

    def test_incomplete_or_untrusted_queue_fails_closed(self):
        with self.assertRaisesRegex(MODULE.CapsuleError, "queue_valid"):
            MODULE.decode_capsule(capsule(queue_valid=False))
        with self.assertRaisesRegex(MODULE.CapsuleError, "exactly 350"):
            MODULE.decode_capsule(capsule(records=[]))
        with self.assertRaisesRegex(MODULE.CapsuleError, "duplicate"):
            records = capsule()["queue_records"]
            records[1]["index"] = 0
            MODULE.decode_capsule(capsule(records))

    def test_probe_base_disagreement_fails_closed(self):
        with self.assertRaisesRegex(MODULE.CapsuleError, "does not agree"):
            MODULE.decode_capsule(capsule(
                probe={"captured": 1, "r4": "0x20", "ea": "0x12340024"}))

    def test_empty_predicate_is_not_called_an_empty_record_array(self):
        summary = MODULE.decode_capsule(capsule())
        self.assertEqual(summary["verdict"], "no-retained-opcode")
        self.assertEqual(summary["candidate_count"], 0)
        self.assertEqual(summary["all_zero_count"], 350)


if __name__ == "__main__":
    unittest.main()
