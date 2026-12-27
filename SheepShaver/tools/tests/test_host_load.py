#!/usr/bin/env python3
"""Unit tests for dynamic IODeviceTree P-core resolution and Mach/RUSAGE_INFO_V4 telemetry."""
from __future__ import annotations

import math
import os
import plistlib
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

from sheeplib import host_load  # noqa: E402


def _plist_cpus(entries: list[tuple[str, int, bytes | str]]) -> bytes:
    children = [
        {
            "IORegistryEntryName": name,
            "logical-cpu-id": cpu_id,
            "cluster-type": cluster,
        }
        for name, cpu_id, cluster in entries
    ]
    return plistlib.dumps([{"IORegistryEntryName": "cpus", "IORegistryEntryChildren": children}])


class IoregTopologyTests(unittest.TestCase):
    def setUp(self) -> None:
        host_load.clear_topology_cache()

    def test_parses_m5_4p_6e_plist_layout(self) -> None:
        raw = _plist_cpus(
            [(f"cpu{i}", i, b"E\x00") for i in range(6)]
            + [(f"cpu{i}", i, b"P\x00") for i in range(6, 10)]
        )
        topo = host_load.parse_ioreg_cpus(raw)
        self.assertEqual(topo.e_cores, (0, 1, 2, 3, 4, 5))
        self.assertEqual(topo.p_cores, (6, 7, 8, 9))
        self.assertEqual(topo.all_cores, tuple(range(10)))
        self.assertEqual(topo.source, "ioreg-plist")

    def test_parses_non_contiguous_arbitrary_indices_plist(self) -> None:
        raw = _plist_cpus([
            ("cpu0", 0, "P"),
            ("cpu1", 1, b"E\x00"),
            ("cpu2", 2, b"P\x00"),
            ("cpu3", 4, "E"),
            ("cpu4", 7, b"P"),
            ("cpu5", 11, b"P\x00\x00\x00"),
            ("cpu6", 12, "E"),
        ])
        topo = host_load.parse_ioreg_cpus(raw)
        self.assertEqual(topo.p_cores, (0, 2, 7, 11))
        self.assertEqual(topo.e_cores, (1, 4, 12))
        self.assertEqual(topo.all_cores, (0, 1, 2, 4, 7, 11, 12))

    def test_parses_text_ioreg_with_both_property_orders(self) -> None:
        text = """
        +-o cpus  <class IOPlatformDevice>
          +-o cpu0@0  <class IOPlatformDevice>
          |     "cluster-type" = <"E">
          |     "logical-cpu-id" = 0
          +-o cpu6@100  <class IOPlatformDevice>
          |     "logical-cpu-id" = 6
          |     "cluster-type" = <"P">
          +-o cpu9@103  <class IOPlatformDevice>
                "cluster-type" = <"P">
                "logical-cpu-id" = 9
        """
        topo = host_load.parse_ioreg_cpus(text)
        self.assertEqual(topo.e_cores, (0,))
        self.assertEqual(topo.p_cores, (6, 9))
        self.assertEqual(topo.source, "ioreg-text")

    def test_parses_non_contiguous_text_ioreg(self) -> None:
        text = """
        +-o cpu0@0
        |     "logical-cpu-id" = 1
        |     "cluster-type" = <"P">
        +-o cpu1@1
        |     "logical-cpu-id" = 3
        |     "cluster-type" = <"E">
        +-o cpu2@2
              "cluster-type" = <"P">
              "logical-cpu-id" = 8
        """
        topo = host_load.parse_ioreg_cpus(text)
        self.assertEqual(topo.p_cores, (1, 8))
        self.assertEqual(topo.e_cores, (3,))

    def test_missing_or_empty_pcores_fails_closed(self) -> None:
        with self.assertRaises(host_load.HostLoadError):
            host_load.parse_ioreg_cpus(b"")
        with self.assertRaises(host_load.HostLoadError):
            host_load.parse_ioreg_cpus(_plist_cpus([("cpu0", 0, b"E\x00")]))


class PcoreOccupancyAndRusageTests(unittest.TestCase):
    def test_ecore_saturation_does_not_inflate_pcore_occupancy(self) -> None:
        prev = host_load.CpuLoadSnapshot(
            monotonic_s=10.0,
            per_cpu={
                **{i: (100, 0, 100, 0) for i in range(6)},
                **{i: (100, 0, 100, 0) for i in range(6, 10)},
            },
        )
        # E-cores (0..5) 100% busy, P-cores (6..9) only 10% busy (one core at 40% = 10% of 4P).
        curr = host_load.CpuLoadSnapshot(
            monotonic_s=11.0,
            per_cpu={
                **{i: (200, 0, 100, 0) for i in range(6)},
                6: (140, 0, 160, 0),
                7: (100, 0, 200, 0),
                8: (100, 0, 200, 0),
                9: (100, 0, 200, 0),
            },
        )
        occ = host_load.compute_pcore_occupancy(prev, curr, (6, 7, 8, 9), self_cpu_s=0.0)
        self.assertEqual(occ.pcore_busy_pct, 10.0)
        self.assertEqual(occ.pcore_non_self_busy, 10.0)
        self.assertEqual(occ.overall_idle_pct, 36.0)

    def test_self_cpu_subtraction_across_dynamic_pcores(self) -> None:
        prev = host_load.CpuLoadSnapshot(
            monotonic_s=0.0,
            per_cpu={2: (0, 0, 0, 0), 7: (0, 0, 0, 0)},
        )
        # Two non-contiguous P-cores (2, 7): 50% busy total (e.g. emulator used 1.0 core-sec).
        curr = host_load.CpuLoadSnapshot(
            monotonic_s=1.0,
            per_cpu={2: (100, 0, 0, 0), 7: (0, 0, 100, 0)},
        )
        occ = host_load.compute_pcore_occupancy(prev, curr, (2, 7), self_cpu_s=1.0)
        self.assertEqual(occ.pcore_busy_pct, 50.0)
        self.assertEqual(occ.pcore_non_self_busy, 0.0)

    def test_rusage_delta_and_fail_closed_checks(self) -> None:
        r0 = host_load.PidRusageSnapshot(
            pid=42, monotonic_s=10.0, user_s=1.0, system_s=0.5, cpu_s=1.5, runnable_s=1.6, instructions=1000
        )
        r1 = host_load.PidRusageSnapshot(
            pid=42, monotonic_s=12.0, user_s=1.5, system_s=0.6, cpu_s=2.1, runnable_s=3.0, instructions=5000
        )
        delta = host_load.compute_rusage_delta(r0, r1)
        self.assertAlmostEqual(delta.d_wall, 2.0)
        self.assertAlmostEqual(delta.d_cpu, 0.6)
        self.assertAlmostEqual(delta.d_runnable, 1.4)
        self.assertAlmostEqual(delta.cpu_share, 0.30)
        self.assertAlmostEqual(delta.starvation, 0.40)
        self.assertEqual(delta.d_instructions, 4000)

        with self.assertRaises(host_load.HostLoadError):
            host_load.compute_rusage_delta(
                r1,
                host_load.PidRusageSnapshot(
                    pid=42, monotonic_s=13.0, user_s=1.0, system_s=0.0, cpu_s=1.0, runnable_s=1.0, instructions=100
                ),
            )


class ConfoundBoundaryTests(unittest.TestCase):
    def test_exact_thresholds_040_030_and_75pct(self) -> None:
        # cpu_share == 0.40 is NOT < 0.40 -> not confounded even under high starvation/pcore.
        at_cpu_edge = host_load.assess_load_confound(
            d_wall=10.0, d_cpu=4.0, d_runnable=9.0, pcore_non_self_busy=95.0,
        )
        self.assertTrue(at_cpu_edge.readable)
        self.assertFalse(at_cpu_edge.confounded)

        # cpu_share < 0.40, but starvation == 0.30 (not > 0.30) and pcore == 75.0 (not > 75.0).
        at_starv_pcore_edge = host_load.assess_load_confound(
            d_wall=10.0, d_cpu=3.0, d_runnable=6.0, pcore_non_self_busy=75.0,
        )
        self.assertTrue(at_starv_pcore_edge.readable)
        self.assertFalse(at_starv_pcore_edge.confounded)

        # cpu_share < 0.40 and starvation > 0.30 (even with low P-core busy) -> confounded.
        starved = host_load.assess_load_confound(
            d_wall=10.0, d_cpu=3.9, d_runnable=7.0, pcore_non_self_busy=20.0,
        )
        self.assertTrue(starved.readable)
        self.assertTrue(starved.confounded)

        # cpu_share < 0.40 and pcore > 75.0 (even with low starvation) -> confounded.
        pcore_saturated = host_load.assess_load_confound(
            d_wall=10.0, d_cpu=3.9, d_runnable=4.0, pcore_non_self_busy=75.1,
        )
        self.assertTrue(pcore_saturated.readable)
        self.assertTrue(pcore_saturated.confounded)

    def test_missing_or_invalid_metrics_fail_closed(self) -> None:
        cases = (
            dict(d_wall=None, d_cpu=1.0, d_runnable=5.0, pcore_non_self_busy=90.0),
            dict(d_wall=0.0, d_cpu=1.0, d_runnable=5.0, pcore_non_self_busy=90.0),
            dict(d_wall=10.0, d_cpu=None, d_runnable=5.0, pcore_non_self_busy=90.0),
            dict(d_wall=10.0, d_cpu=1.0, d_runnable=None, pcore_non_self_busy=90.0),
            dict(d_wall=10.0, d_cpu=1.0, d_runnable=5.0, pcore_non_self_busy=None),
            dict(d_wall=10.0, d_cpu=math.nan, d_runnable=5.0, pcore_non_self_busy=90.0),
            dict(d_wall=10.0, d_cpu=1.0, d_runnable=-0.1, pcore_non_self_busy=90.0),
        )
        for kwargs in cases:
            res = host_load.assess_load_confound(**kwargs)
            self.assertFalse(res.readable, kwargs)
            self.assertFalse(res.confounded, kwargs)


class LiveDarwinTelemetryTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "darwin", "Mach/IODeviceTree telemetry is macOS-only")
    def test_live_ioreg_and_sample_window(self) -> None:
        host_load.clear_topology_cache()
        topo = host_load.resolve_cpu_topology(use_cache=False)
        self.assertTrue(topo.p_cores)
        sample = host_load.sample_window(interval_s=0.05, pid=os.getpid())
        self.assertEqual(sample["p_cores"], list(topo.p_cores))
        self.assertGreaterEqual(sample["pcore_busy_pct"], 0.0)
        self.assertLessEqual(sample["pcore_busy_pct"], 100.0)
        self.assertGreaterEqual(sample["pcore_non_self_busy"], 0.0)
        self.assertGreaterEqual(sample["d_instructions"], 0)


if __name__ == "__main__":
    unittest.main()
