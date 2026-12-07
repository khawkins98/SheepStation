#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: the #1148 Gestalt observer wiring.

A green result certifies only that the observer's env gate, bounded
sampling, selector reads and read-only discipline are still present in
`emul_op.cpp`. It does NOT certify any Gestalt value, that the observer
runs, or that `'flmp'`/`'vm  '` are ever published -- see
`docs/newworld-boot/I1300-PILLAR-CENSUS.md` P10, which already flags this
file as source-contract rather than pillar evidence.

NOTE (#1307): no Makefile target runs this file; it executes only via a
bare `python3 -m unittest` sweep of `SheepShaver/tools`. Reported, not
fixed here -- wiring it into a tier is a separate claim.
"""

import unittest

from ns_source_shape import SourceShapeTestCase, load

SOURCE = load("src/emul_op.cpp")


class SourceShapeFileMappingGestaltObserverTest(SourceShapeTestCase):
    SHAPE_SOURCES = (SOURCE,)

    def test_is_explicit_default_off_and_bounded(self):
        self.assertShape(SOURCE, 'getenv("NS_FILE_MAPPING_GESTALT_OBSERVER")')
        self.assertShape(SOURCE, "g_fm_gestalt_samples[2]")
        self.assertShape(SOURCE, "g_fm_gestalt_count >= 2")
        self.assertShape(SOURCE, "samples=%u")
        self.assertShape(SOURCE, "generation=%u")

    def test_reads_distinct_documented_selectors(self):
        body = SOURCE.between("static void file_mapping_gestalt_idle_service",
                              "bool EmulOpGuestDesktopReady")
        self.assertShape(body, "0x666c6d70")  # 'flmp'
        self.assertShape(body, "0x766d2020")  # 'vm  '
        self.assertShape(SOURCE, "api_present=%u")
        self.assertShape(SOURCE, "file_mapping_on=%u")
        self.assertShape(SOURCE, "s.flmp_attrs & 1u")
        self.assertShape(SOURCE, "s.vm_attrs & 8u")

    def test_reports_raw_and_signed_classic_oserr(self):
        self.assertShape(SOURCE, "flmp_err_raw=%04x flmp_oserr=%d")
        self.assertShape(SOURCE, "vm_err_raw=%04x vm_oserr=%d")
        self.assertShape(SOURCE, "(int)(int16)s.flmp_err")
        self.assertShape(SOURCE, "(int)(int16)s.vm_err")

    def test_restart_advances_generation_without_rearming(self):
        reset = SOURCE.between("void ns_reset_boot_observers",
                               "static void e2e_emit_idle_signals")
        self.assertShape(reset, "++g_fm_gestalt_generation")
        self.assertShape(reset, "g_fm_gestalt_count = 0")
        self.assertShape(reset, "g_fm_gestalt_emitted = false")
        self.assertNoShape(reset, "g_fm_gestalt_inited = false")

    def test_requires_live_system_and_two_stable_samples(self):
        self.assertShape(SOURCE, "!g_boot_idle_emitted")
        self.assertShape(SOURCE, "0x73797376")  # 'sysv'
        self.assertShape(SOURCE, "g_fm_gestalt_samples[0].flmp_err ==")
        self.assertShape(SOURCE, "g_fm_gestalt_samples[0].vm_attrs ==")
        self.assertShape(SOURCE, 'complete && stable ? "PASS" : "INCONCLUSIVE"')

    def test_observer_does_not_mutate_gestalt_or_guest_memory(self):
        observer = SOURCE.between(
            "/* Guest-independent #1148 capability observation",
            "bool EmulOpGuestDesktopReady")
        for forbidden in ("NewGestalt", "ReplaceGestalt", "WriteMac", "XPRAM["):
            self.assertNoShape(observer, forbidden,
                               "the observer must stay read-only")
        self.assertShapeCount(observer, "Execute68kTrap(0xa1ad", 3)


if __name__ == "__main__":
    unittest.main()
