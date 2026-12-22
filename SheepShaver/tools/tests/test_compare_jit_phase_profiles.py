import importlib.util
from pathlib import Path

import pytest


MODULE_PATH = Path(__file__).resolve().parents[1] / "diagnostics" / "compare_jit_phase_profiles.py"
SPEC = importlib.util.spec_from_file_location("compare_jit_phase_profiles", MODULE_PATH)
assert SPEC and SPEC.loader
subject = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(subject)


def profile(elapsed=10.0, generation=3):
    return {
        "enabled": True,
        "state": "frozen",
        "coverage": "jit-chain-entry",
        "elapsedSeconds": elapsed,
        "generationStable": True,
        "generationStart": generation,
        "generationEnd": generation,
        "boundary": {"mode": "rpc", "interval": "[start,stop)"},
        "requestedBlocks": [{"pc": "0x6000", "count": 50}],
        "total": 10_000,
        "guestInsns": 20_000,
        "dispatchTotal": 4_000,
        "chainedTotal": 6_000,
        "blocks": [
            {"pc": "0x1000", "count": 1_000},
            {"pc": "0x2000", "count": 100},
        ],
        "cpu": {
            "qualified": True,
            "coverage": "cpu-exact-entry",
            "overflow": {"inline": 0, "interpreter": 0, "invalidation": 0, "uncached": 0},
            "interpreterBlockTotal": 200,
            "inlineFallbackTotal": 300,
            "jitToInterpreter": 400,
            "interpreterToJit": 500,
            "interpreterBlocks": [{"pc": "0x3000", "count": 100}],
            "inlineFallbacks": [
                {"pc": "0x4000", "opcode": "0x4e800420", "count": 100}
            ],
        },
    }


def test_compares_rates_and_labels_top_list_absence_without_zero_claim():
    control = profile(10.0)
    exit_phase = profile(10.4)
    exit_phase["blocks"] = [
        {"pc": "0x1000", "count": 3_120},
        {"pc": "0x5000", "count": 2_080},
    ]
    report = subject.compare_profiles(
        control, exit_phase, min_rate=1.0, min_ratio=2.0)

    assert report["qualification"] == "PASS"
    generated = report["categories"]["generatedBlocks"]
    change = generated["sharedRateChanges"][0]
    assert change["exitOverControlRate"] == pytest.approx(3.0)
    assert generated["exitTopOnly"][0]["pc"] == "0x5000"
    assert "unknown" in generated["absenceMeaning"]
    assert "controlCount" not in generated["exitTopOnly"][0]
    assert report["totals"]["generatedEntries"]["exitOverControlRate"] == pytest.approx(
        10.0 / 10.4)
    assert report["categories"]["requestedBlocks"]["sharedCaptured"] == 1


def test_requested_blocks_compare_exact_counts_not_whole_rows():
    control = profile(10.0)
    exit_phase = profile(10.0)
    exit_phase["requestedBlocks"][0]["count"] = 1_000
    report = subject.compare_profiles(
        control, exit_phase, min_rate=1.0, min_ratio=2.0)
    requested = report["categories"]["requestedBlocks"]
    assert requested["sharedRateChanges"][0]["pc"] == "0x6000"
    assert requested["sharedRateChanges"][0]["exitOverControlRate"] == 20.0


def test_rejects_elapsed_mismatch_as_inconclusive():
    with pytest.raises(subject.InconclusiveError, match="elapsed intervals differ"):
        subject.compare_profiles(profile(10.0), profile(12.0))


def test_rejects_cache_generation_change_as_inconclusive():
    exit_phase = profile()
    exit_phase["generationEnd"] = 4
    with pytest.raises(subject.InconclusiveError, match="cache generation changed"):
        subject.compare_profiles(profile(), exit_phase)


def test_rejects_cpu_overflow_as_inconclusive():
    exit_phase = profile()
    exit_phase["cpu"]["overflow"]["inline"] = 1
    with pytest.raises(subject.InconclusiveError, match="overflowed"):
        subject.compare_profiles(profile(), exit_phase)


def test_rejects_different_boundary_contracts_as_inconclusive():
    exit_phase = profile()
    exit_phase["boundary"] = {"mode": "pc", "interval": "[start,stop)"}
    with pytest.raises(subject.InconclusiveError, match="boundary contracts differ"):
        subject.compare_profiles(profile(), exit_phase)
