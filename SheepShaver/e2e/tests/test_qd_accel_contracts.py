"""Offline unit tests and negative controls for QuickDraw 2D timing/MAD spread,
split shape-decline profiling, 63/64/65-pixel threshold parity, and colored
srcXor/notSrcXor fallback receipts.
"""
from __future__ import annotations

import copy
from pathlib import Path
import sys

import pytest

E2E_DIR = Path(__file__).resolve().parents[1]
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

import run_display_baseline as base  # noqa: E402
import run_qd_accel_suite as qd_suite  # noqa: E402


def _synthetic_baseline_journal(
    *,
    fill_ticks: tuple[int, int, int, int] = (10, 11, 12, 11),
    copy_ticks: tuple[int, int, int, int] = (6, 7, 6, 8),
    fill_pixels: tuple[str, str, str, str] = ("pass", "pass", "pass", "pass"),
    copy_pixels: tuple[str, str, str, str] = ("pass", "pass", "pass", "pass"),
    summary_fill_ticks: int | None = None,
    summary_copy_ticks: int | None = None,
    summary_fill_ops: int = 4096,
    summary_copy_ops: int = 1024,
) -> str:
    ft = sum(fill_ticks) if summary_fill_ticks is None else summary_fill_ticks
    ct = sum(copy_ticks) if summary_copy_ticks is None else summary_copy_ticks
    lines = [
        "INFO MODE depth=32 mode=640x480 rowBytes=2560 baseAddr=0x81000000 gdRefNum=-49",
        "PASS NEG_CONTROL mismatch_rejected=1 exact_accepted=1",
    ]
    for i, (t, px) in enumerate(zip(fill_ticks, fill_pixels), 1):
        lines.append(f"PASS FILL_BATCH_{i} pairs=512 fills=1024 ticks={t} pixels={px}")
    for i, (t, px) in enumerate(zip(copy_ticks, copy_pixels), 1):
        lines.append(f"PASS COPYBITS_BATCH_{i} ops=256 ticks={t} pixels={px}")
    lines.append(
        f"SUMMARY probe=pass depth=32 mode=640x480 fill_ops={summary_fill_ops} "
        f"fill_ticks={ft} copy_ops={summary_copy_ops} copy_ticks={ct}"
    )
    lines.append("PASS HANDSHAKE start=g done=title quit=q")
    return "\n".join(lines) + "\n"


def _synthetic_accel_journal() -> str:
    lines = [
        "BEGIN qd_accel_probe expect=sheepstation_on ticks=1000",
        "INFO MODE depth=32 mode=640x480 rowBytes=2560 baseAddr=0x81000000 gdRefNum=-49",
        "PASS DRIVER_STATUS err=0 mode_id=0x00000080 depth_mode=0x0082",
        "PASS DISPLAY_CAPS expect=sheepstation_on",
        "PASS PIXMAP_AUTH win_origin=(48,52) sentinel=0x3478bc",
        "PASS SUITE_1_SOLID_FILLS rgb24=0x1111111111111111 raw32=0x1111111111111112 guard_bad=0",
        "PASS SUITE_2_CLIPPED_EDGES rgb24=0x2222222222222221 raw32=0x2222222222222222 guard_bad=0",
        "PASS SUITE_3_ODD_STRIDES rgb24=0x3333333333333331 raw32=0x3333333333333332 guard_bad=0",
        "PASS SUITE_4_OVERLAP_BIDIR rgb24=0x4444444444444441 raw32=0x4444444444444442 guard_bad=0",
        "PASS SUITE_5_MASKS_PATTERNS rgb24=0x5555555555555551 raw32=0x5555555555555552 guard_bad=0",
        "PASS SUITE_6_TRANSFER_MODES_SCALE rgb24=0x6666666666666661 raw32=0x6666666666666662 guard_bad=0",
        "PASS SUITE_7_OFFSCREEN_GWORLDS rgb24=0x7777777777777771 raw32=0x7777777777777772 guard_bad=0",
        "PASS SUITE_8_BOUNDARY_GEOMETRY rgb24=0x8888888888888881 raw32=0x8888888888888882 guard_bad=0",
        "PASS SUITE_9_THRESHOLD_63_64_65 rgb24=0x9999999999999991 raw32=0x9999999999999992 guard_bad=0",
        "PASS XOR32_SRCXOR first_rgb24=0xaaaa000000000001 first_raw32=0xaaaa000000000002 restored=1 clipped_ok=1 border_ok=1",
        "PASS XOR32_NOTSRCXOR first_rgb24=0xbbbb000000000001 first_raw32=0xbbbb000000000002 restored=1 clipped_ok=1 border_ok=1",
        "PASS XOR16_SRCXOR first_fnv16=0xcccc000000000001 restored=1 clipped_ok=1 border_ok=1",
        "PASS XOR16_NOTSRCXOR first_fnv16=0xdddd000000000001 restored=1 clipped_ok=1 border_ok=1",
        "PASS SUITE_10_COLORED_XOR_FALLBACK rgb24=0xaaaaaaaaaaaaaaaa raw32=0xaaaaaaaaaaaaaaab guard_bad=0",
        "PASS NEG_CONTROL clean_rgb24=0x1111 mutated_rgb24=0x2222 clean_raw32=0x3333 mutated_pad_raw32=0x4444",
        "PASS GUARD_RING_16PX guard_pixels=26240 bad=0 sentinel=0xd91e85",
        "ODD_STRIDE_DIGEST rgb24=0x1234567890abcdef raw32=0xfedcba0987654321",
        "THRESHOLD_63_64_65_DIGEST px63_rgb24=0x6300000000000001 px63_raw32=0x6300000000000002 "
        "px64_rgb24=0x6400000000000001 px64_raw32=0x6400000000000002 "
        "px65_rgb24=0x6500000000000001 px65_raw32=0x6500000000000002",
        "DEPTH16_STEP fills raw16=0x1600000000000001",
        "DEPTH16_STEP overlap raw16=0x1600000000000002",
        "DEPTH16_STEP offscreen raw16=0x1600000000000003",
        "DEPTH16_STEP colorized raw16=0x1600000000000004",
        "DEPTH16_STEP other_modes raw16=0x1600000000000005",
        "DEPTH16_STEP gworld raw16=0x1600000000000006",
        "PASS DEPTH16_DIGEST all=0x1600000000000007 guard_bad=0 neg_control=1",
        "OFFSCREEN_BIG32_DIGEST rgb24=0x0102030405060708 raw32=0x0807060504030201 baseAddr=0x02000000 bytes=332800",
        "PIXEL_DIGEST rgb24=0xabcdef0123456789 raw32=0x9876543210fedcba samples=d91e85,112233,445566,778899,aabbcc,ddeeff,010203,d91e85",
        "SUMMARY probe=pass depth=32 mode=640x480",
        "PASS HANDSHAKE start=g done=title quit=q",
        "END qd_accel_probe rc=0",
    ]
    return "\n".join(lines) + "\n"


def _synthetic_boot_log_sheepstation_on(
    *,
    shape_total: int = 35,
    shape_fill_cnt: int = 20,
    shape_fill_px: int = 12800,
    shape_fill_ns: int = 4500,
    shape_blit_cnt: int = 15,
    shape_blit_px: int = 9600,
    shape_blit_ns: int = 3100,
    shape_other_cnt: int = 0,
    include_shape_line: bool = True,
) -> str:
    lines = [
        "[M11-FB] aperture mapped: BAR0=0x81000000+0x1000000 scanout=0x81000000 (NewSheep display, quiet)",
        "[SHEEPSTATION-DISPLAY] policy latched: identity=SheepStation,Display accel=on",
        "[SHEEPSTATION-DISPLAY] authored OF identity on video@e: model=SheepStation,Display caps_version=1.0 features=0x0000001b control_abi=0x00010000 accel=on",
        "[SHEEPSTATION-QD2D] ndrv_armed table=0x01000000 bridge=0x68ffe000 trigger_cmd=6 trigger_kind=0 generation=1 ops=[bitblt32,fillrect32] min_pixels=64 fallback_test=off",
        (
            f"[SHEEPSTATION-QD2D] summary accel=on fallback_test=off generation=1 arms=1 disarms=1(guest=1) restarts=0 "
            f"attempts={{total:1200,fillrect:800,bitblt:400,other:0}} "
            f"admitted={{total:1000,fillrect:700,bitblt:300}} "
            f"completed={{total:1000,fillrect:700,bitblt:300}} "
            f"pixels={{total:500000,fillrect:350000,bitblt:150000}} "
            f"draw_fallbacks=0 invalid_requests=0 "
            f"fallbacks={{inactive:0,mode:0,depth:12,transfer:28,shape:{shape_total},small:40,geometry:0,xlate:0,forced:0}} "
            f"sync={{host:5,resident:12}} resident_inactive=0"
        ),
    ]
    if include_shape_line:
        lines.append(
            f"[SHEEPSTATION-QD2D] shape_declines "
            f"fillrect={{count:{shape_fill_cnt},pixels:{shape_fill_px},ns:{shape_fill_ns}}} "
            f"bitblt={{count:{shape_blit_cnt},pixels:{shape_blit_px},ns:{shape_blit_ns}}} "
            f"other={{count:{shape_other_cnt},pixels:0,ns:0}}"
        )
    return "\n".join(lines) + "\n"


def test_summarize_metric_reports_mad_and_retains_raw_samples() -> None:
    vals = [10.0, 11.0, 12.0, 11.0, 100.0]
    s = base.summarize_metric(vals)
    assert s is not None
    # Median of [10, 11, 11, 12, 100] is 11.0; abs deviations are [1, 0, 0, 1, 89] -> MAD = 1.0.
    assert s["n"] == 5
    assert s["values"] == vals
    assert s["median"] == 11.0
    assert s["mad"] == 1.0
    assert s["mad_pct"] == round(1.0 / 11.0 * 100.0, 3)
    # Negative control: single outlier blows up stdev while MAD stays robust at 1.0.
    assert s["stdev"] > 35.0
    assert s["mad"] < s["stdev"]
    # Single sample has zero MAD.
    single = base.summarize_metric([42.0])
    assert single is not None and single["mad"] == 0.0 and single["mad_pct"] == 0.0
    assert base.summarize_metric([]) is None


def test_parse_qd_journal_retains_raw_samples_work_counts_pixel_checks_and_mad() -> None:
    journal = _synthetic_baseline_journal(
        fill_ticks=(10, 12, 11, 13),
        copy_ticks=(5, 5, 7, 7),
    )
    parsed = base.parse_qd_journal(journal, expected_w=640, expected_h=480, arm="standard")
    assert parsed["fill_ops"] == 4096
    assert parsed["copy_ops"] == 1024
    assert parsed["fill_batch_ticks"] == [10, 12, 11, 13]
    assert parsed["copy_batch_ticks"] == [5, 5, 7, 7]
    assert parsed["fill_batch_ops"] == [1024, 1024, 1024, 1024]
    assert parsed["copy_batch_ops"] == [256, 256, 256, 256]
    assert parsed["fill_batch_timing"]["median"] == 11.5
    assert parsed["fill_batch_timing"]["mad"] == 1.0
    assert parsed["copy_batch_timing"]["median"] == 6.0
    assert parsed["copy_batch_timing"]["mad"] == 1.0
    assert parsed["pixel_checks"] == {
        "neg_control": True,
        "fill_batches_passed": 4,
        "copy_batches_passed": 4,
        "all_passed": True,
    }


@pytest.mark.parametrize(
    "kwargs,match",
    [
        ({"fill_pixels": ("pass", "fail", "pass", "pass")}, "FILL_BATCH_2"),
        ({"copy_pixels": ("pass", "pass", "pass", "fail")}, "COPYBITS_BATCH_4"),
        ({"summary_fill_ticks": 999}, "disagree with SUMMARY"),
        ({"summary_copy_ticks": 999}, "disagree with SUMMARY"),
        ({"summary_fill_ops": 4095}, "disagree with SUMMARY"),
        ({"summary_copy_ops": 1025}, "disagree with SUMMARY"),
    ],
)
def test_parse_qd_journal_negative_controls_reject_corruption(kwargs: dict, match: str) -> None:
    journal = _synthetic_baseline_journal(**kwargs)
    with pytest.raises(RuntimeError, match=match):
        base.parse_qd_journal(journal, expected_w=640, expected_h=480, arm="standard")


def test_score_benchmark_cell_adds_mad_without_changing_gate1_thresholds() -> None:
    def _run(phase_ri: int, fill_t: int, copy_t: int) -> dict:
        return {
            "phase_rusage": {
                "ri_instructions": phase_ri,
                "ri_cycles": phase_ri,
                "ri_cpu_s": 1.0,
                "wall_s": 1.0,
            },
            "pre_shutdown_rusage": {"ri_instructions": phase_ri * 2},
            "counters": {
                "ready_work": {"blocks": 1000},
                "ilookup_post_ready_delta": {"total_hits": 10000},
            },
            "quickdraw_probe": {
                "fill_ticks": fill_t,
                "copy_ticks": copy_t,
                "total_ticks": fill_t + copy_t,
            },
        }

    runs = {
        "standard": [_run(40_000_000_000, 40, 20), _run(42_000_000_000, 44, 22)],
        "sheepstation_on": [_run(12_000_000_000, 10, 5), _run(14_000_000_000, 12, 7)],
        "sheepstation_off": [_run(40_200_000_000, 40, 20), _run(41_800_000_000, 44, 22)],
    }
    scored = qd_suite.score_benchmark_cell(workload="quickdraw", vm_mode="on", runs_by_arm=runs)
    assert scored["gate1_cell_pass"] is True
    on_comp = scored["comparisons"]["sheepstation_on_vs_standard"]["phase_ri_instructions"]
    assert on_comp["standard_mad"] == 1_000_000_000.0
    assert on_comp["target_mad"] == 1_000_000_000.0
    assert on_comp["max_arm_mad_pct"] > 0.0
    # Negative control: missing the -50.0% phase_ri threshold still fails Gate 1 identically.
    runs_fail = copy.deepcopy(runs)
    runs_fail["sheepstation_on"] = [_run(22_000_000_000, 10, 5), _run(23_000_000_000, 12, 7)]
    scored_fail = qd_suite.score_benchmark_cell(workload="quickdraw", vm_mode="on", runs_by_arm=runs_fail)
    assert scored_fail["gate1_cell_pass"] is False
    assert scored_fail["gate1_checks"]["qd_mean_phase_ri_saving"]["pass"] is False


def test_parse_qd2d_shape_declines_split_and_conservation_controls() -> None:
    log_ok = _synthetic_boot_log_sheepstation_on()
    qd2d = qd_suite.parse_qd2d_counters(log_ok)
    assert qd2d["shape_declines"] == {
        "fillrect": {"count": 20, "pixels": 12800, "ns": 4500},
        "bitblt": {"count": 15, "pixels": 9600, "ns": 3100},
        "other": {"count": 0, "pixels": 0, "ns": 0},
        "total_count": 35,
        "total_pixels": 22400,
        "total_ns": 7600,
    }
    witness = qd_suite.verify_arm_adapter_witness(
        "sheepstation_on", log_ok, {}, qd2d, "equivalence"
    )
    assert witness["shape_declines"]["total_count"] == 35

    # Negative control 1: conservation mismatch between fallbacks.shape and split total fails.
    log_bad_sum = _synthetic_boot_log_sheepstation_on(shape_total=36)
    qd2d_bad = qd_suite.parse_qd2d_counters(log_bad_sum)
    with pytest.raises(RuntimeError, match="shape_declines total_count=35 != fallbacks.shape=36"):
        qd_suite.verify_arm_adapter_witness(
            "sheepstation_on", log_bad_sum, {}, qd2d_bad, "equivalence"
        )

    # Negative control 2: missing shape_declines line fails equivalence witness.
    log_missing = _synthetic_boot_log_sheepstation_on(include_shape_line=False)
    qd2d_missing = qd_suite.parse_qd2d_counters(log_missing)
    with pytest.raises(RuntimeError, match="missing \\[SHEEPSTATION-QD2D\\] shape_declines"):
        qd_suite.verify_arm_adapter_witness(
            "sheepstation_on", log_missing, {}, qd2d_missing, "equivalence"
        )

    # Negative control 3: zero fillrect shape declines fails equivalence witness.
    log_zero_fill = _synthetic_boot_log_sheepstation_on(
        shape_total=15, shape_fill_cnt=0, shape_fill_px=0
    )
    qd2d_zero_fill = qd_suite.parse_qd2d_counters(log_zero_fill)
    with pytest.raises(RuntimeError, match="missing fillrect shape declines"):
        qd_suite.verify_arm_adapter_witness(
            "sheepstation_on", log_zero_fill, {}, qd2d_zero_fill, "equivalence"
        )


def test_parse_qd_accel_journal_threshold_and_colored_xor_controls() -> None:
    journal = _synthetic_accel_journal()
    parsed = qd_suite.parse_qd_accel_journal(journal, expected_w=640, expected_h=480)
    assert "SUITE_9_THRESHOLD_63_64_65" in parsed["stages"]
    assert "SUITE_10_COLORED_XOR_FALLBACK" in parsed["stages"]
    assert set(parsed["threshold_63_64_65_digest"].keys()) == {"px63", "px64", "px65"}
    assert set(parsed["colored_xor_fallback"].keys()) == {
        "XOR32_SRCXOR",
        "XOR32_NOTSRCXOR",
        "XOR16_SRCXOR",
        "XOR16_NOTSRCXOR",
    }

    oracle = {"accel_probe": parsed}
    cand = {"accel_probe": copy.deepcopy(parsed)}
    qd_suite._assert_digests_equal(oracle, cand, "identical")

    # Mutant kill 1: 1-bit divergence in 63px raw32 threshold digest fails parity.
    cand_bad_63 = {"accel_probe": copy.deepcopy(parsed)}
    cand_bad_63["accel_probe"]["threshold_63_64_65_digest"]["px63"]["raw32"] = "0x6300000000000003"
    with pytest.raises(RuntimeError, match="THRESHOLD 63/64/65 PARITY FAILURE"):
        qd_suite._assert_digests_equal(oracle, cand_bad_63, "mutated-63")

    # Mutant kill 2: wrong 1st XOR color (even with restoration=1) fails parity.
    cand_bad_xor = {"accel_probe": copy.deepcopy(parsed)}
    cand_bad_xor["accel_probe"]["colored_xor_fallback"]["XOR32_SRCXOR"]["first_rgb24"] = "0xaaaa0000000000ff"
    with pytest.raises(RuntimeError, match="COLORED XOR PARITY FAILURE"):
        qd_suite._assert_digests_equal(oracle, cand_bad_xor, "mutated-xor32")

    # Mutant kill 3: 16-bit notSrcXor first-draw divergence fails parity.
    cand_bad_xor16 = {"accel_probe": copy.deepcopy(parsed)}
    cand_bad_xor16["accel_probe"]["colored_xor_fallback"]["XOR16_NOTSRCXOR"]["first_fnv16"] = "0xdddd0000000000ff"
    with pytest.raises(RuntimeError, match="COLORED XOR PARITY FAILURE"):
        qd_suite._assert_digests_equal(oracle, cand_bad_xor16, "mutated-xor16")

    # Mutant kill 4: failed restoration / clipped edge / border check rejected on parse.
    for bad_token in ("restored=0", "clipped_ok=0", "border_ok=0"):
        broken = journal.replace(
            "XOR32_SRCXOR first_rgb24=0xaaaa000000000001 first_raw32=0xaaaa000000000002 restored=1 clipped_ok=1 border_ok=1",
            f"XOR32_SRCXOR first_rgb24=0xaaaa000000000001 first_raw32=0xaaaa000000000002 "
            + ("restored=1 clipped_ok=1 border_ok=1".replace(bad_token[:-1] + "1", bad_token)),
        )
        with pytest.raises(RuntimeError, match="XOR32_SRCXOR"):
            qd_suite.parse_qd_accel_journal(broken, expected_w=640, expected_h=480)


def test_depth16_digests_are_required_and_compared_with_the_oracle() -> None:
    journal = _synthetic_accel_journal()
    oracle = {"accel_probe": qd_suite.parse_qd_accel_journal(journal, expected_w=640, expected_h=480)}

    # The probe still says PASS when a 16-bit step draws the wrong pixels.
    wrong = journal.replace("colorized raw16=0x1600000000000004", "colorized raw16=0x16000000000000ff")
    parsed = qd_suite.parse_qd_accel_journal(wrong, expected_w=640, expected_h=480)
    with pytest.raises(RuntimeError, match="16-BIT DIGEST PARITY FAILURE"):
        qd_suite._assert_digests_equal(oracle, {"accel_probe": parsed}, "wrong-16-bit")

    for line in (
        "DEPTH16_STEP gworld raw16=0x1600000000000006\n",
        "PASS DEPTH16_DIGEST all=0x1600000000000007 guard_bad=0 neg_control=1\n",
    ):
        with pytest.raises(RuntimeError, match="missing 16-bit screen digests"):
            qd_suite.parse_qd_accel_journal(
                journal.replace(line, ""), expected_w=640, expected_h=480
            )


def test_run_display_baseline_defers_darwin_libsystem_load(monkeypatch: pytest.MonkeyPatch) -> None:
    """Offline tests on Linux CI must import run_display_baseline without loading libSystem.B.dylib."""
    assert base._LIBC is None
    monkeypatch.setattr(base, "_LIBC", None)
    monkeypatch.setattr(base, "_TB_INFO", None)
    monkeypatch.setattr(base.sys, "platform", "linux")
    with pytest.raises(RuntimeError, match="proc_pid_rusage requires macOS"):
        base.sample_pid_rusage(1)
