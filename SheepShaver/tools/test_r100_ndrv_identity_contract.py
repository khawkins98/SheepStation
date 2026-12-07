#!/usr/bin/env python3
"""Source contract for the default-off R100 NDRV identity diagnostic."""

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text(errors="replace")


class R100NdrvIdentityContractTest(unittest.TestCase):
    def setUp(self):
        start = CPU.index("// [R100-NDRV-IDENTITY]")
        end = CPU.index("// [ATI-MODE-CENSUS]", start)
        self.probe = CPU[start:end]

    def test_pef_identity_is_exact_and_bounded(self):
        for token in ("0x4a6f7921u", "0x70656666u", "0x70777063u",
                      "8u * 1024u * 1024u", "ns_r100_ndrv_hash"):
            self.assertIn(token, self.probe)

    def test_runtime_identity_comes_from_returned_refnum(self):
        for token in ("refnum_ptr", "0x011cu", "dctl_flags", "0xaafe0700u",
                      "routine_descriptor", "tvector", "entry_hits"):
            self.assertIn(token, self.probe)

    def test_mapping_requires_unique_raw_code_signature(self):
        self.assertIn("mappings == 1", self.probe)
        self.assertIn("words <= 8", self.probe)
        for token in ("prepared_base", "prepared_end", "section_offset",
                      "signature_words", "mapping_matches"):
            self.assertIn(token, self.probe)

    def test_active_result_is_scoped_to_the_measured_r100_fragment(self):
        self.assertIn('strcmp(s_r100_ndrv[i].fragment_name, "ATY,Rage6ag")', self.probe)
        self.assertIn("target != 1", self.probe)

    def test_independent_quickdraw_controls_fail_loud(self):
        for token in ("0x501104b4u", "0x501104ecu", "active != 1",
                      "INVALID missing or ambiguous", "no producer identity is licensed"):
            self.assertIn(token, self.probe)

    def test_diagnostic_is_default_off_and_read_only(self):
        self.assertIn('getenv("NS_M18_R100_NDRV_IDENTITY")', self.probe)
        self.assertIn("accepts only 0 or 1", self.probe)
        for forbidden in ("vm_write_memory", "WriteMac", "invalidate_cache"):
            self.assertNotIn(forbidden, self.probe)


if __name__ == "__main__":
    unittest.main()
