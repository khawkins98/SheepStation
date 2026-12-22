#!/usr/bin/env python3
"""Guard the structural residue of #374's invalidation observer.

Range accounting and report semantics are behavioral native tests now. This file
retains only whole-call-site properties a state unit cannot prove: eager arming,
no environment parsing in the hot recorder, the single authoritative funnel,
and effect-before-ledger ordering.
"""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
OBSERVERS_SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp"


class JitInvalidationProfileCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text()
        cls.observers = OBSERVERS_SOURCE.read_text()

    def find(self, needle, start=0, end=None):
        """Fail as a missing subject, never as an apparent behavior regression."""
        try:
            return self.source.index(needle, start, len(self.source) if end is None else end)
        except ValueError:
            self.fail(f"could not find code under test: {needle!r}")

    def require(self, haystack, needle):
        if needle not in haystack:
            self.fail(f"could not find code under test: {needle!r}")
        return haystack.index(needle)

    def invalidate_body(self):
        """Return exactly the body of powerpc_cpu::invalidate_cache_range.

        ANCHOR NOTE (#1334). The two tests below used to slice a FIXED byte
        window (1400 / 1800) from the function's opening line. That is a
        distance assumption, not a structural one, and b154abee3 (#1208's
        NS_M18_RANGE_WATCH reporter, merged as #1215) prepended ~1352 bytes of
        instrument to the top of this function: every anchor moved past the
        window and both tests failed with "could not find code under test" --
        an anchor rot that reads exactly like a deleted observer. The calls
        themselves never left `main` (`git log -S` finds one add and no
        removal for each), so this was verdict (a), a wrong test.

        Slicing to the closing brace instead makes the window track the
        function: adding or removing code inside it can no longer move an
        anchor out of scope, so a future failure here means the call really is
        gone. The terminator is a `}` in column 0, which in this file can only
        be a top-level function close (every nested brace is indented).
        """
        start = self.find(
            "void powerpc_cpu::invalidate_cache_range(uintptr start, uintptr end,"
        )
        try:
            end = self.source.index("\n}\n", start) + len("\n}\n")
        except ValueError:
            self.fail("could not find code under test: end of invalidate_cache_range")
        return self.source[start:end]

    def test_environment_parse_is_not_in_record_path(self):
        init_start = self.find("static void ns_jit_invalidation_profile_init_once(")
        record_name = self.find(
            "ns_jit_invalidation_profile_record(uintptr start_value", init_start)
        try:
            record_start = self.source.rindex(
                "static inline __attribute__((always_inline)) void", init_start, record_name)
        except ValueError:
            self.fail("could not find code under test: inline invalidation recorder declaration")
        bench_start = self.find("/* ★B8 interp-path microbench", record_start)
        init = self.source[init_start:record_start]
        record = self.source[record_start:bench_start]
        self.require(init, 'getenv("NS_JIT_INVALIDATION_PROFILE")')
        self.assertNotIn("getenv", record)
        self.require(record, "always_inline")

    def test_production_wrappers_delegate_to_callable_state(self):
        dump_start = self.find("static void ns_jit_invalidation_profile_dump(")
        init_start = self.find("static void ns_jit_invalidation_profile_init_once(", dump_start)
        dump = self.source[dump_start:init_start]
        self.require(dump, "s_jit_inv_profile.format_report(")

        record_start = self.find(
            "ns_jit_invalidation_profile_record(uintptr start_value", init_start)
        bench_start = self.find("/* ★B8 interp-path microbench", record_start)
        record = self.source[record_start:bench_start]
        self.require(
            record,
            "s_jit_inv_profile.record((uint64_t)start_value, (uint64_t)end_value,",
        )
        self.assertEqual(
            self.source.count("s_jit_inv_profile.format_report("), 1,
            "could not find code under test exactly once: production report delegate",
        )
        self.assertEqual(
            self.source.count("s_jit_inv_profile.record("), 1,
            "could not find code under test exactly once: production record delegate",
        )

    def test_observer_sits_at_authoritative_range_funnel(self):
        invalidate = self.invalidate_body()
        record = self.require(invalidate, "ns_jit_invalidation_profile_record(start, end);")
        decode = self.require(invalidate, "my_block_cache.clear_range(start, end);")
        jit = self.require(invalidate, "ppc_jit_aarch64_invalidate_range_profiled(")
        self.assertLess(record, decode)
        self.assertLess(record, jit)
        self.assertEqual(
            self.source.count("ns_jit_invalidation_profile_record(start, end);"), 1,
            "could not find code under test exactly once: authoritative invalidation recorder",
        )

    def test_phase_profile_binds_source_range_and_jit_effect(self):
        invalidate = self.invalidate_body()
        call = self.require(invalidate, "ppc_jit_aarch64_invalidate_range_profiled(")
        record = self.require(invalidate, "jit_phase_record_invalidation(")
        self.assertLess(call, record)
        self.require(invalidate, "requested_start, requested_end, effect")
        self.require(self.observers, '\\"invalidation\\":{')
        for field in (
            "patchPages",
            "patchPageRuns",
            "projectedPageFlushBytes",
            "ownerLiveReverted",
            "ownerStaleReverted",
            "ownerLiveAtPatchReverted",
            "ownerStaleAtPatchReverted",
            "ownerPatchAttemptsLive",
            "ownerPatchAttemptsStale",
            "ownerPatchesStaleSkipped",
            "ownerRegisteredLiveAtStop",
            "ownerRegisteredStaleAtStop",
        ):
            self.require(self.observers, field)

    def test_eager_arm_prevents_silent_zero(self):
        self.assertEqual(
            self.source.count("ns_jit_invalidation_profile_init_once();"), 1,
            "could not find code under test exactly once: eager invalidation-profile arm",
        )


if __name__ == "__main__":
    unittest.main()
