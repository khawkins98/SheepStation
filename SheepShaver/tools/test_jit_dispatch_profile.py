#!/usr/bin/env python3
"""Guard dispatch-profiler topology that native behavior cannot isolate.

The native chain gate owns counter/report semantics. This residual audit keeps
the phase-auto exclusion and cold environment ownership, which prevent a phase
observer from double-counting or putting getenv on generated entry paths.
"""

from pathlib import Path
import unittest


SOURCE = (
    Path(__file__).resolve().parents[1]
    / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
)
REQUESTED_STATE = SOURCE.with_name("jit_phase_requested_state.h")


class JitDispatchProfileCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text()
        cls.requested_state = REQUESTED_STATE.read_text()

    def find(self, needle, start=0):
        try:
            return self.source.index(needle, start)
        except ValueError:
            self.fail(f"could not find code under test: {needle!r}")

    def require(self, haystack, needle):
        if needle not in haystack:
            self.fail(f"could not find code under test: {needle!r}")
        return haystack.index(needle)

    def test_counter_is_part_of_default_off_profile_slot(self):
        # #913 moved the shared slot layout beside the callable requested-row
        # seam. The declaration lives there, while the default-off ownership
        # remains in ppc-jit.cpp; requiring both prevents either half drifting.
        self.require(self.requested_state, "uint64_t dispatch_count;")
        init_start = self.find("bool ppc_jit_aarch64_init(")
        init_end = self.find("static void jit_profile_dump(", init_start)
        init = self.source[init_start:init_end]
        self.require(init, 'getenv("NS_JIT_PROFILE")')
        self.require(init, "jit_profile_enabled =")

    def test_phase_auto_site_does_not_double_count_full_dispatch(self):
        compile_start = self.find("bool ppc_jit_aarch64_compile(")
        body = self.source[compile_start:]
        dispatch_increment = self.require(body, "&prof_slot->dispatch_count")
        self.require(body[:dispatch_increment], "if (prof_slot && !phase_auto_site)")
        self.require(body, "Boundary transition happened first")


if __name__ == "__main__":
    unittest.main()
