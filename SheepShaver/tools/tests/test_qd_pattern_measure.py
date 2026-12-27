"""Offline unit tests, mutant kills, and portability contracts for Issue #205 S4
QuickDraw patterned-fill measurement (`qd_pattern_measure.py` and `QdPatternMeasure`).
"""
from __future__ import annotations

import copy
from pathlib import Path
import re
import sys
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import qd_pattern_measure as qpm  # noqa: E402


def _make_snapshot_log(
    *,
    startup_color_cnt: int = 30,
    startup_color_px: int = 12000,
    startup_color_ns: int = 30000,
    inter_mono_cnt: int = 100,
    inter_mono_px: int = 409600,
    inter_mono_ns: int = 95000,
    inter_color_cnt: int = 40,
    inter_color_px: int = 1966080,
    inter_color_ns: int = 45000,
    corrupt_header_count: int = 0,
    corrupt_header_px: int = 0,
    corrupt_header_ns: int = 0,
) -> str:
    end_color_cnt = startup_color_cnt + inter_color_cnt
    end_color_px = startup_color_px + inter_color_px
    end_color_ns = startup_color_ns + inter_color_ns
    end_total_cnt = end_color_cnt + inter_mono_cnt + corrupt_header_count
    end_total_px = end_color_px + inter_mono_px + corrupt_header_px
    end_total_ns = end_color_ns + inter_mono_ns + corrupt_header_ns
    lines = [
        (
            f"[SHEEPSTATION-QD2D] pattern_snapshot phase=start epoch=1 "
            f"attempts_fillrect=200 admitted_fillrect=150 completed_fillrect=150 "
            f"pixels_fillrect=500000 attempts_bitblt=10 completed_bitblt=10 pixels_bitblt=40000 "
            f"shape_fill_count={startup_color_cnt} shape_fill_pixels={startup_color_px} "
            f"shape_fill_ns={startup_color_ns} "
            f"solid_admitted={{0,50,70,30}} solid_admitted_px={{0,10000,190000,300000}} "
            f"solid_declined={{20,0,0,0}} solid_declined_px={{400,0,0,0}}"
        ),
        (
            f"[SHEEPSTATION-QD2D] pattern_bucket phase=start epoch=1 "
            f"pat=color_pixpat mode=patCopy size=small "
            f"count={startup_color_cnt} pixels={startup_color_px} reject_ns={startup_color_ns}"
        ),
        (
            f"[SHEEPSTATION-QD2D] pattern_snapshot phase=stop epoch=2 "
            f"attempts_fillrect=540 admitted_fillrect=350 completed_fillrect=350 "
            f"pixels_fillrect=1500000 attempts_bitblt=25 completed_bitblt=25 pixels_bitblt=90000 "
            f"shape_fill_count={end_total_cnt} shape_fill_pixels={end_total_px} "
            f"shape_fill_ns={end_total_ns} "
            f"solid_admitted={{0,100,170,80}} solid_admitted_px={{0,20000,480000,1000000}} "
            f"solid_declined={{25,0,0,0}} solid_declined_px={{500,0,0,0}}"
        ),
        (
            f"[SHEEPSTATION-QD2D] pattern_bucket phase=stop epoch=2 "
            f"pat=color_pixpat mode=patCopy size=small "
            f"count={startup_color_cnt} pixels={startup_color_px} reject_ns={startup_color_ns}"
        ),
        (
            f"[SHEEPSTATION-QD2D] pattern_bucket phase=stop epoch=2 "
            f"pat=color_pixpat mode=patCopy size=large "
            f"count={inter_color_cnt} pixels={inter_color_px} reject_ns={inter_color_ns}"
        ),
        (
            f"[SHEEPSTATION-QD2D] pattern_bucket phase=stop epoch=2 "
            f"pat=mono_1bit mode=patCopy size=medium "
            f"count={inter_mono_cnt} pixels={inter_mono_px} reject_ns={inter_mono_ns}"
        ),
    ]
    return "\n".join(lines) + "\n"


def _make_journal(
    *,
    route: str = "sheepstation-accelerated",
    solid_large_us: tuple[int, ...] = (1500, 1400, 1600, 1450, 1550),
    pat1_large_us: tuple[int, ...] = (20000, 19500, 21000, 20500, 19800),
    pixpat_large_us: tuple[int, ...] = (19000, 18500, 19500, 19200, 18800),
    mutate_rgb24: bool = False,
    guard_bad: int = 0,
    corrupt_total_pixels: int = 0,
) -> str:
    def _csv(vals: tuple[int, ...]) -> str:
        return ",".join(str(v) for v in vals)

    solid_rgb = "0x1111111111111111"
    pat1_rgb = "0x2222222222222229" if mutate_rgb24 else "0x2222222222222222"
    pix_rgb = "0x3333333333333333"
    lines = [
        "BEGIN qd_pattern_measure repeats=5 cases=3",
        f"INFO ROUTE route={route} model=SheepStation,Display features=0x0000001b",
        "INFO MODE depth=32 mode=640x480 rowBytes=2560 baseAddr=0x81000000 win_origin=(32,44)",
        "PASS NEG_CONTROL mismatch_rejected=1 exact_accepted=1 guard_pixels=28928 guard_bad=0",
        (
            f"PASS CASE solid_patcopy_large pat_class=solid mode=patCopy size=large w=256 h=192 "
            f"ops_per_rep=64 reps=5 total_ops=320 total_pixels={320 * 256 * 192} "
            f"rep_us={_csv(solid_large_us)} rep_ticks=0,0,0,0,0 "
            f"rgb24={solid_rgb} raw32={solid_rgb} guard_bad=0"
        ),
        (
            f"PASS CASE pat1_patcopy_large pat_class=pat1 mode=patCopy size=large w=256 h=192 "
            f"ops_per_rep=64 reps=5 total_ops=320 total_pixels={320 * 256 * 192 + corrupt_total_pixels} "
            f"rep_us={_csv(pat1_large_us)} rep_ticks=1,1,1,1,1 "
            f"rgb24={pat1_rgb} raw32={pat1_rgb} guard_bad={guard_bad}"
        ),
        (
            f"PASS CASE pixpat_color_patcopy_large pat_class=pixpat_color mode=patCopy size=large "
            f"w=256 h=192 ops_per_rep=64 reps=5 total_ops=320 total_pixels={320 * 256 * 192} "
            f"rep_us={_csv(pixpat_large_us)} rep_ticks=1,1,1,1,1 "
            f"rgb24={pix_rgb} raw32={pix_rgb} guard_bad=0"
        ),
        "SUMMARY probe=pass depth=32 mode=640x480 cases=3 repeats=5",
        "PASS HANDSHAKE start=g done=title quit=q",
        "END qd_pattern_measure rc=0",
    ]
    return "\n".join(lines) + "\n"


class TestQdPatternMeasure(unittest.TestCase):
    def test_summarize_spread_median_iqr_mad(self) -> None:
        s = qpm.summarize_spread([10.0, 12.0, 14.0, 16.0, 100.0])
        self.assertEqual(s["n"], 5)
        self.assertEqual(s["median"], 14.0)
        self.assertEqual(s["q1"], 12.0)
        self.assertEqual(s["q3"], 16.0)
        self.assertEqual(s["iqr"], 4.0)
        self.assertEqual(s["mad"], 2.0)
        self.assertEqual(s["min"], 10.0)
        self.assertEqual(s["max"], 100.0)
        with self.assertRaises(ValueError):
            qpm.summarize_spread([])

    def test_startup_vs_interaction_delta_and_conservation_mutant_kills(self) -> None:
        log = _make_snapshot_log()
        startup, windows = qpm.extract_phase_windows(log)
        self.assertIsNotNone(startup)
        self.assertEqual(len(windows), 1)
        win = windows[0]
        # Startup color_pixpat|patCopy|small (30 ops) is cleanly subtracted to absent.
        self.assertNotIn("color_pixpat|patCopy|small", win["buckets"])
        self.assertEqual(win["shape_fill_count"], 140)
        self.assertEqual(win["shape_fill_pixels"], 409600 + 1966080)
        self.assertEqual(win["shape_fill_ns"], 95000 + 45000)
        self.assertEqual(win["buckets"]["mono_1bit|patCopy|medium"]["count"], 100)
        self.assertEqual(win["buckets"]["color_pixpat|patCopy|large"]["count"], 40)
        self.assertEqual(win["completed_fillrect"], 200)
        self.assertEqual(win["pixels_fillrect"], 1000000)

        # Mutant kill 1: header count mismatch rejected.
        with self.assertRaisesRegex(ValueError, "conservation failure \\(count\\)"):
            qpm.extract_phase_windows(_make_snapshot_log(corrupt_header_count=1))
        # Mutant kill 2: header pixel mismatch rejected.
        with self.assertRaisesRegex(ValueError, "conservation failure \\(pixels\\)"):
            qpm.extract_phase_windows(_make_snapshot_log(corrupt_header_px=1))
        # Mutant kill 3: header reject_ns mismatch rejected.
        with self.assertRaisesRegex(ValueError, "conservation failure \\(reject_ns\\)"):
            qpm.extract_phase_windows(_make_snapshot_log(corrupt_header_ns=1))
        # Mutant kill 4: non-monotonic counter regression (after < before) rejected.
        snaps = qpm.parse_pattern_snapshots(log)
        regressed = copy.deepcopy(snaps[1])
        regressed["buckets"]["color_pixpat|patCopy|small"]["count"] -= 1
        with self.assertRaisesRegex(ValueError, "non-monotonic"):
            qpm.compute_snapshot_delta(snaps[0], regressed)

    def test_journal_parse_parity_and_host_vs_guest_cost_separation(self) -> None:
        j_off = qpm.parse_pattern_measure_journal(
            _make_journal(
                route="sheepstation-guest-fallback",
                solid_large_us=(18000, 18200, 17900, 18100, 18050),
                pat1_large_us=(19800, 19600, 20400, 20100, 19900),
                pixpat_large_us=(18800, 18400, 19300, 19000, 18700),
            )
        )
        j_on = qpm.parse_pattern_measure_journal(_make_journal())
        # Phase delta covering the 320 pat1 + 320 pixpat ops with ~1 us/op host reject time.
        delta = {
            "shape_fill_count": 640,
            "shape_fill_pixels": 640 * 256 * 192,
            "shape_fill_ns": 640_000,  # 640 us total host rejection
            "buckets": {
                "mono_1bit|patCopy|large": {
                    "pat": "mono_1bit",
                    "mode": "patCopy",
                    "size": "large",
                    "count": 320,
                    "pixels": 320 * 256 * 192,
                    "reject_ns": 320_000,
                },
                "color_pixpat|patCopy|large": {
                    "pat": "color_pixpat",
                    "mode": "patCopy",
                    "size": "large",
                    "count": 320,
                    "pixels": 320 * 256 * 192,
                    "reject_ns": 320_000,
                },
            },
        }
        cost = qpm.analyze_host_vs_guest_cost(
            off_journal=j_off, on_journal=j_on, on_phase_delta=delta
        )
        self.assertEqual(cost["total_patterned_declines"], 640)
        self.assertAlmostEqual(cost["mean_host_reject_us_per_op"], 1.0, places=3)
        # Host reject time (~640 us) is tiny compared to ~195,000 us guest fallback draw!
        self.assertLess(cost["host_reject_share_of_patterned_total_pct"], 1.0)
        self.assertGreater(cost["guest_fallback_share_of_patterned_total_pct"], 99.0)
        self.assertGreater(cost["solid_accel_ceiling_by_size"]["large"]["speedup_off_over_on"], 10.0)

        # Mutant kill 1: 1-bit pixel divergence fails parity.
        j_mut = qpm.parse_pattern_measure_journal(_make_journal(mutate_rgb24=True))
        with self.assertRaisesRegex(ValueError, "PIXEL PARITY FAILURE"):
            qpm.analyze_host_vs_guest_cost(
                off_journal=j_off, on_journal=j_mut, on_phase_delta=delta
            )
        # Mutant kill 2: guard_bad != 0 fails parse.
        with self.assertRaisesRegex(ValueError, "guard_bad=1"):
            qpm.parse_pattern_measure_journal(_make_journal(guard_bad=1))
        # Mutant kill 3: mismatched total_pixels fails parse.
        with self.assertRaisesRegex(ValueError, "total_pixels"):
            qpm.parse_pattern_measure_journal(_make_journal(corrupt_total_pixels=1))

    def test_recommendation_distinguishes_defer_vs_candidate(self) -> None:
        j_off = qpm.parse_pattern_measure_journal(
            _make_journal(
                route="sheepstation-guest-fallback",
                solid_large_us=(18000, 18000, 18000, 18000, 18000),
            )
        )
        j_on = qpm.parse_pattern_measure_journal(_make_journal())
        delta = {
            "shape_fill_count": 640,
            "shape_fill_pixels": 640 * 256 * 192,
            "shape_fill_ns": 640_000,
            "buckets": {
                "mono_1bit|patCopy|large": {
                    "pat": "mono_1bit", "mode": "patCopy", "size": "large",
                    "count": 320, "pixels": 320 * 256 * 192, "reject_ns": 320_000,
                },
                "color_pixpat|patCopy|large": {
                    "pat": "color_pixpat", "mode": "patCopy", "size": "large",
                    "count": 320, "pixels": 320 * 256 * 192, "reject_ns": 320_000,
                },
            },
        }
        cost = qpm.analyze_host_vs_guest_cost(
            off_journal=j_off, on_journal=j_on, on_phase_delta=delta
        )

        # Case A: small Finder patterned share -> RECORD_AND_DEFER.
        low_finder = qpm.aggregate_pattern_deltas(
            [
                {
                    "attempts_fillrect": 500, "completed_fillrect": 450,
                    "pixels_fillrect": 2_000_000, "attempts_bitblt": 20,
                    "completed_bitblt": 20, "pixels_bitblt": 100_000,
                    "shape_fill_count": 15, "shape_fill_pixels": 6000,
                    "shape_fill_ns": 15000,
                    "solid_admitted": {"tiny": 0, "small": 100, "medium": 200, "large": 150},
                    "solid_admitted_px": {"tiny": 0, "small": 50000, "medium": 450000, "large": 1500000},
                    "solid_declined": {"tiny": 35, "small": 0, "medium": 0, "large": 0},
                    "solid_declined_px": {"tiny": 700, "small": 0, "medium": 0, "large": 0},
                    "buckets": {
                        "color_pixpat|patCopy|small": {
                            "pat": "color_pixpat", "mode": "patCopy", "size": "small",
                            "count": 15, "pixels": 6000, "reject_ns": 15000,
                        }
                    },
                }
            ]
        )
        rec_defer = qpm.recommend_prototype_decision(finder_agg=low_finder, drawing_cost=cost)
        self.assertEqual(rec_defer["decision"], "RECORD_AND_DEFER")
        self.assertFalse(rec_defer["finder_warrants_prototype"])

        # Case B: heavy Finder medium+large patCopy share -> CANDIDATE_NARROW_PATCOPY_PROTOTYPE.
        high_finder = qpm.aggregate_pattern_deltas(
            [
                {
                    "attempts_fillrect": 500, "completed_fillrect": 300,
                    "pixels_fillrect": 1_000_000, "attempts_bitblt": 20,
                    "completed_bitblt": 20, "pixels_bitblt": 100_000,
                    "shape_fill_count": 60, "shape_fill_pixels": 800_000,
                    "shape_fill_ns": 60000,
                    "solid_admitted": {"tiny": 0, "small": 100, "medium": 150, "large": 50},
                    "solid_admitted_px": {"tiny": 0, "small": 50000, "medium": 350000, "large": 600000},
                    "solid_declined": {"tiny": 140, "small": 0, "medium": 0, "large": 0},
                    "solid_declined_px": {"tiny": 1400, "small": 0, "medium": 0, "large": 0},
                    "buckets": {
                        "color_pixpat|patCopy|large": {
                            "pat": "color_pixpat", "mode": "patCopy", "size": "large",
                            "count": 60, "pixels": 800_000, "reject_ns": 60000,
                        }
                    },
                }
            ]
        )
        rec_cand = qpm.recommend_prototype_decision(finder_agg=high_finder, drawing_cost=cost)
        self.assertEqual(rec_cand["decision"], "CANDIDATE_NARROW_PATCOPY_PROTOTYPE")
        self.assertTrue(rec_cand["finder_warrants_prototype"])

    def test_probe_source_portability_contract(self) -> None:
        """QdPatternMeasure must stay trap-free: Multiverse.h + libc only, zero testbench headers."""
        src_path = REPO_ROOT / "SheepShaver/tools/qd-pattern-measure/qd_pattern_measure.c"
        cmake_path = REPO_ROOT / "SheepShaver/tools/qd-pattern-measure/CMakeLists.txt"
        src = src_path.read_text(encoding="utf-8")
        cmake = cmake_path.read_text(encoding="utf-8")
        self.assertIn("#include <Multiverse.h>", src)
        for forbidden in (
            "testbench_io.h",
            "testbench_report.h",
            "guest-tools-launcher",
            "NS_TESTBENCH",
            "__asm__",
            "asm volatile",
            "0x2800",
        ):
            self.assertNotIn(forbidden, src, f"forbidden token {forbidden!r} in probe source")
            self.assertNotIn(forbidden, cmake, f"forbidden token {forbidden!r} in probe CMake")


if __name__ == "__main__":
    unittest.main()
