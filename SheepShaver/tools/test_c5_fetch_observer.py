"""SOURCE-SHAPE (structural) guard: the bounded Boot3 C5 fetch observer.

A green result certifies only that the observer's env gate, bounded
signature and liveness-reporting fields are still present in
`ppc-cpu.cpp`. It does NOT certify that the observer runs, that a fetch is
ever authenticated, or that any field it prints is correct -- only an
armed boot with `NS_M18_C5_FETCH=1` can say that.

NOTE (#1307): no Makefile target runs this file; it executes only via a
bare `python3 -m unittest` sweep of `SheepShaver/tools`. Reported, not
fixed here -- wiring it into a tier is a separate claim.
"""

import unittest

from ns_source_shape import SourceShapeTestCase, load

SOURCE = load("src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp")


class SourceShapeC5FetchObserverContract(SourceShapeTestCase):
    SHAPE_SOURCES = (SOURCE,)

    def test_is_default_off_and_present_at_both_dispatch_seams(self):
        self.assertShape(SOURCE, 'getenv("NS_M18_C5_FETCH")')
        self.assertShape(SOURCE, "(e && *e && *e != '0') ? 1 : 0")
        self.assertShapeCount(SOURCE, "ns_m18_c5_fetch_check(regs_ptr(),", 2)

    def test_authenticates_actual_fetch_and_bounded_signature(self):
        self.assertShape(SOURCE, "ns_m18_natmem_emu_base + 0x0b20u")
        self.assertShape(SOURCE, "(uint16_t)r->gpr[27] != prefetched")
        self.assertShape(SOURCE, "{0x0838u, 0x0005u, 0x0b20u,")
        self.assertShape(SOURCE, "pml_live_translate_arch_data(logical, &physical)")

    def test_reports_liveness_failures_and_translation_status(self):
        for field in ("live=%llu", "candidates=%llu", "r27_mismatch=%llu",
                      "sequence_mismatch=%llu", "translation_agree=%llu",
                      "translation_mismatch=%llu", "translation_unavailable=%llu"):
            self.assertShape(SOURCE, field)
        self.assertShape(SOURCE, '"UNAVAILABLE"')


if __name__ == "__main__":
    unittest.main()
