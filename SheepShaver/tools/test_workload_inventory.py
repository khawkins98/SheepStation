import copy
import json
import unittest

import workload_inventory


class WorkloadInventoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = json.loads(workload_inventory.INVENTORY.read_text())
        cls.schema = json.loads(workload_inventory.SCHEMA.read_text())

    def validate(self, data):
        return workload_inventory.validate(data, self.schema)

    def test_committed_inventory_is_valid(self):
        self.assertEqual([], self.validate(self.data))

    def test_duplicate_ids_are_rejected(self):
        data = copy.deepcopy(self.data)
        data["workloads"][1]["id"] = data["workloads"][0]["id"]
        self.assertIn(
            f"duplicate workload id: {data['workloads'][0]['id']}",
            self.validate(data))

    def test_category_coverage_is_required(self):
        data = copy.deepcopy(self.data)
        for item in data["workloads"]:
            if item["category"] == "productivity":
                item["category"] = "game"
        self.assertTrue(any("productivity" in error for error in self.validate(data)))

    def test_entrypoint_must_exist(self):
        data = copy.deepcopy(self.data)
        data["workloads"][0]["entrypoint"]["script"] = "e2e/absent.py"
        self.assertTrue(any("absent entry script" in error for error in self.validate(data)))

    def test_private_media_boundary_is_required(self):
        data = copy.deepcopy(self.data)
        data["workloads"][0]["media"][0]["redistributable"] = True
        self.assertTrue(any("private-media boundary" in error for error in self.validate(data)))

    def test_schema_rejects_untracked_fields(self):
        data = copy.deepcopy(self.data)
        data["workloads"][0]["performance_claim"] = "fast"
        self.assertTrue(any("unknown fields: performance_claim" in error
                            for error in self.validate(data)))

    def _entry(self, data, workload_id):
        return next(item for item in data["workloads"] if item["id"] == workload_id)

    def test_blocked_status_with_tracker_is_accepted(self):
        data = copy.deepcopy(self.data)
        entry = self._entry(data, "pinball-smoke")
        entry["status"] = "blocked"
        entry["tracker"] = "#1234"
        self.assertEqual([], self.validate(data))

    def test_blocked_status_requires_tracker(self):
        data = copy.deepcopy(self.data)
        entry = self._entry(data, "pinball-smoke")
        entry["status"] = "blocked"
        entry.pop("tracker", None)
        self.assertTrue(any("blocked status requires a tracker" in error
                            for error in self.validate(data)))

    def test_blocked_tracker_must_be_an_issue_reference(self):
        data = copy.deepcopy(self.data)
        entry = self._entry(data, "pinball-smoke")
        entry["status"] = "blocked"
        entry["tracker"] = "soon"
        self.assertTrue(any("tracker must be an issue reference" in error
                            for error in self.validate(data)))

    def test_tracker_is_rejected_on_a_qualified_status(self):
        data = copy.deepcopy(self.data)
        entry = self._entry(data, "pinball-smoke")
        entry["tracker"] = "#1234"
        self.assertTrue(any("tracker is only valid with blocked status" in error
                            for error in self.validate(data)))

    def test_schema_declares_blocked_status_and_tracker(self):
        item = self.schema["properties"]["workloads"]["items"]
        self.assertEqual(
            workload_inventory.VALID_STATUSES, set(item["properties"]["status"]["enum"]))
        self.assertIn("tracker", item["properties"])

    def test_photoshop_is_blocked_on_1898(self):
        entry = self._entry(self.data, "photoshop701-unsharp")
        self.assertEqual("blocked", entry["status"])
        self.assertEqual("#1898", entry["tracker"])

    def test_summary_labels_blocked_workloads(self):
        data = copy.deepcopy(self.data)
        entry = self._entry(data, "pinball-smoke")
        entry["status"] = "blocked"
        entry["tracker"] = "#1234"
        summary = workload_inventory.summary(data)
        self.assertIn("pinball-smoke blocked on #1234", summary)
        self.assertNotIn("appleworks62-change-all blocked", summary)


if __name__ == "__main__":
    unittest.main()
