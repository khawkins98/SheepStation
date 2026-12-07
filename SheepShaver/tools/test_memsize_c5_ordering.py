#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: relocated-memory conversion before C5.

A green result certifies only that the fail-closed rebase/restore seams
are still present, and still ordered, in `sheepshaver_glue.cpp` and
`rsrc_patches.cpp`. It does NOT certify that the rebase runs, that ptch
420 is ever loaded, or that `[0x1ef4]`/`[0x1ef8]` end up holding correct
values on any arm -- only an armed boot can say that. See
`ns_source_shape` and `docs/DIAGNOSTICS.md`, "Source-shape (structural)
tests".
"""

import unittest

from ns_source_shape import SourceShapeTestCase, load

SOURCE = load("src/kpx_cpu/sheepshaver_glue.cpp")
RSRC = load("src/rsrc_patches.cpp")


class SourceShapeMemsizeC5OrderingTest(SourceShapeTestCase):
    SHAPE_SOURCES = (SOURCE, RSRC)

    def test_rebase_is_at_authenticated_ptch420_load_not_early_nk_seam(self):
        # ANCHOR NOTE (#1307): the skip marker was renamed
        # "VM-disable mutations SKIPPED" -> "NS_M18_CLASSIC_VM_DISABLE mutations
        # SKIPPED" by 071362afc (#1206). The pre-#1307 form of this test still
        # named the old literal and had been RED on main with a bare
        # `ValueError: substring not found` ever since -- an unread red, not a
        # caught regression. The seam itself never moved.
        RSRC.require_order(
            "id == 420",
            "if (MachineProfileIsNewWorld())",
            "ns_m18_memsize_legacy_c5_rebase();",
            "NS_M18_CLASSIC_VM_DISABLE mutations SKIPPED",
            why="the rebase must sit inside the authenticated ptch-420 load, "
                "ahead of the VM-disable skip report")
        publish = SOURCE.between("ns_m18_sysinfo_publish(sdr1);",
                                 "ns_m18_processor_info_publish();")
        publish.forbid("memsize_legacy_c5_rebase",
                       "rebasing at NK publication is too early for startup")

    def test_startup_and_idle_share_fail_closed_idempotent_core(self):
        self.assertShape(
            SOURCE, "static void ns_m18_memsize_legacy_rebase(bool confirm_idle)")
        self.assertShape(SOURCE, "if (ns_m18_memsize_legacy_rebased) return;")
        self.assertShape(SOURCE, "NewWorldLegacyMemorySizesFor(")
        self.assertShape(SOURCE, "if (!sizes.valid) return;")
        self.assertShape(
            SOURCE, 'extern "C" void ns_m18_memsize_legacy_c5_rebase(void)')
        self.assertShape(SOURCE, "ns_m18_memsize_legacy_rebase(false);")
        self.assertShape(SOURCE, "ns_m18_memsize_legacy_rebase(true);")

    def test_c5_restores_exact_tops_after_descriptor_consumer(self):
        self.assertShape(
            SOURCE, 'extern "C" bool ns_m18_memsize_legacy_c5_restore(void)')
        self.assertShape(
            SOURCE, "ReadMacInt32(0x1ef4u) != ns_m18_memsize_legacy_logical_size")
        self.assertShape(
            SOURCE, "ReadMacInt32(0x1ef8u) != ns_m18_memsize_legacy_physical_size")
        self.assertShape(
            SOURCE, "WriteMacInt32(0x1ef4u, ns_m18_memsize_legacy_logical_top);")
        self.assertShape(
            SOURCE, "WriteMacInt32(0x1ef8u, ns_m18_memsize_legacy_physical_top);")
        rollback = SOURCE.after("ns_m18_memsize_legacy_c5_restore").after(
            "if (!verified) {")
        self.assertShape(
            rollback,
            "WriteMacInt32(0x1ef4u, ns_m18_memsize_legacy_logical_size);")
        self.assertShape(
            rollback,
            "WriteMacInt32(0x1ef8u, ns_m18_memsize_legacy_physical_size);")


if __name__ == "__main__":
    unittest.main()
