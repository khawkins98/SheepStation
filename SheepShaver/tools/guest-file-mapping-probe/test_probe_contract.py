#!/usr/bin/env python3
"""Static fail-closed contracts for the guest File Mapping probe."""

import pathlib
import unittest


SOURCE = (pathlib.Path(__file__).parent / "file_mapping_probe.c").read_text()


class ProbeContract(unittest.TestCase):
    def test_capabilities_are_checked_before_fixture_and_mapping_imports(self):
        gate = SOURCE.index('r.stage = "flmp_gestalt"')
        fixture = SOURCE.index("err = writeFixture(")
        mapped_open = SOURCE.index("r.mappedOpenErr = FSpOpenMappedFile(")
        self.assertLess(gate, fixture)
        self.assertLess(gate, mapped_open)

    def test_each_required_capability_fails_to_a_stable_receipt_stage(self):
        self.assertIn("r.flmpErr != noErr", SOURCE)
        self.assertIn("(r.flmpRaw & FILE_MAPPING_API_PRESENT) == 0", SOURCE)
        self.assertIn('r.stage = "file_mapping_api_absent"', SOURCE)
        self.assertIn("r.vmErr != noErr", SOURCE)
        self.assertIn("(r.vmRaw & VM_PRESENT) == 0", SOURCE)
        self.assertIn('r.stage = "vm_absent"', SOURCE)
        self.assertIn("(r.vmRaw & VM_FILE_MAPPING_ENABLED) == 0", SOURCE)
        self.assertIn('r.stage = "file_mapping_off"', SOURCE)
        self.assertIn("goto receipt", SOURCE)

    def test_capability_masks_match_the_independent_observer_contract(self):
        self.assertIn("#define FILE_MAPPING_API_PRESENT 0x00000001L", SOURCE)
        self.assertIn("#define VM_PRESENT               0x00000001L", SOURCE)
        self.assertIn("#define VM_FILE_MAPPING_ENABLED  0x00000008L", SOURCE)

    def test_absence_does_not_become_a_pass_or_synthesized_result(self):
        capability_region = SOURCE[
            SOURCE.index("if (r.flmpErr != noErr)") : SOURCE.index("if (r.pageErr != noErr")
        ]
        self.assertNotIn("r.pass =", capability_region)
        self.assertNotIn("r.flmpRaw =", capability_region)
        self.assertNotIn("r.vmRaw =", capability_region)


if __name__ == "__main__":
    unittest.main()
