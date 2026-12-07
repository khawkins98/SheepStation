import json
from pathlib import Path

import pytest

import run_photoshop_ab as photoshop_ab
from run_photoshop_ab import (
    _apply_host_exclusive_evidence,
    _known_retryable,
    _paired_comparison,
    _summary,
)
from sse2e.makefile_text import read_makefile_text


def test_summary_reports_median_and_population_cv():
    result = _summary([2.0, 3.0, 4.0])
    assert result["n"] == 3
    assert result["median"] == 3.0
    assert 27.2 < result["cv_pct"] < 27.3


def test_paired_comparison_reports_arm_medians_and_pair_direction():
    records = [
        {"arm": "A", "seconds": 10.0},
        {"arm": "B", "seconds": 8.0},
        {"arm": "B", "seconds": 9.0},
        {"arm": "A", "seconds": 12.0},
    ]

    result = _paired_comparison(records, lambda record: record["seconds"])

    assert result["arms"]["A"]["median"] == 11.0
    assert result["arms"]["B"]["median"] == 8.5
    assert result["comparison"]["pair_deltas_pct"] == [-20.0, -25.0]
    assert result["comparison"]["all_pairs_favor_b"] is True


def test_only_pre_filter_known_failures_are_retryable():
    assert _known_retryable({"sigsegv": True, "error": "launch failed"})
    assert _known_retryable({
        "error": "Photoshop did not reach its default-color dialog",
    })
    assert not _known_retryable({
        "sigsegv": True,
        "filter_workload": {"filter_s": 2.5},
    })
    assert not _known_retryable({"error": "filter output mismatch"})


def test_clean_host_exclusive_evidence_preserves_timing_verdict():
    summary = {"timing_qualified": True, "qualification_reasons": []}
    evidence = {"admitted_at": "2026-08-02T08:00:00Z", "foreign_emulators": []}

    assert _apply_host_exclusive_evidence(summary, evidence) == ""
    assert summary["timing_qualified"] is True
    assert summary["host_exclusive_qualified"] is True
    assert summary["host_exclusive"] == evidence


def test_host_exclusive_runtime_contention_rejects_timing():
    summary = {"timing_qualified": True, "qualification_reasons": []}
    evidence = {
        "admitted_at": "2026-08-02T08:00:00Z",
        "foreign_emulators": [],
        "sustained_other_cpu": True,
    }

    problem = _apply_host_exclusive_evidence(summary, evidence)
    assert problem == "machine-wide benchmark lease observed sustained unrelated CPU load"
    assert summary["timing_qualified"] is False
    assert summary["host_exclusive_qualified"] is False
    assert summary["qualification_reasons"] == [problem]


def test_missing_host_exclusive_admission_rejects_timing():
    summary = {"timing_qualified": True, "qualification_reasons": []}

    problem = _apply_host_exclusive_evidence(summary, {"foreign_emulators": []})
    assert problem == "host did not reach the required exclusive idle window"
    assert summary["timing_qualified"] is False


def test_run_owns_and_persists_default_host_exclusive_lease(tmp_path, monkeypatch):
    experiment_id = "lease-unit"
    monkeypatch.setattr(photoshop_ab, "HERE", tmp_path)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", experiment_id)
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_TEST_TREATMENT")
    monkeypatch.setenv("NS_E2E_AB_A", "off")
    monkeypatch.setenv("NS_E2E_AB_B", "on")

    class FakeLease:
        evidence = {
            "admitted_at": "2026-08-02T08:00:00Z",
            "foreign_emulators": [],
        }

        def __init__(self, **_kwargs):
            pass

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            self.evidence["released_at"] = "2026-08-02T08:01:00Z"

    def fake_main():
        batch = tmp_path / "artifacts" / f"photoshop-filter-{experiment_id}"
        batch.mkdir(parents=True)
        (batch / "summary.json").write_text(json.dumps({
            "timing_qualified": True,
            "qualification_reasons": [],
        }))
        return 0

    monkeypatch.setattr(photoshop_ab, "HostExclusiveLease", FakeLease)
    monkeypatch.setattr(photoshop_ab, "main", fake_main)

    assert photoshop_ab.run() == 0
    batch = tmp_path / "artifacts" / f"photoshop-filter-{experiment_id}"
    summary = json.loads((batch / "summary.json").read_text())
    evidence = json.loads((batch / "host-exclusive.json").read_text())
    assert summary["host_exclusive_qualified"] is True
    assert summary["host_exclusive"] == evidence
    assert evidence["released_at"] == "2026-08-02T08:01:00Z"


def test_make_target_exposes_unset_equal_arm_calibration():
    makefile = read_makefile_text(photoshop_ab.HERE.parent / "Makefile")

    assert "e2e-newworld-photoshop-aa:" in makefile
    assert "NS_E2E_AA=1 NS_E2E_AB_ENV=NS_E2E_CALIBRATION_CONTROL" in makefile
    assert "NS_E2E_AB_A=__UNSET__ NS_E2E_AB_B=__UNSET__" in makefile


def test_scheduler_requires_verified_heartbeat_quiet_launch():
    text = (photoshop_ab.HERE / "run_photoshop_ab.py").read_text()
    assert "not verified_heartbeat_quiet(result)" in text


@pytest.mark.parametrize("selector", [
    photoshop_ab.FILTER_BRIDGE_CENSUS_ENV,
    photoshop_ab.BRIDGE_COUNTS_ENV,
])
def test_census_selectors_are_rejected_as_timing_treatments(selector, monkeypatch, capsys):
    monkeypatch.setenv("NS_E2E_AB_ENV", selector)
    monkeypatch.setenv("NS_E2E_AB_A", "0")
    monkeypatch.setenv("NS_E2E_AB_B", "1")

    assert photoshop_ab.main() == 2
    assert "census observer and cannot be a timing treatment" in capsys.readouterr().out


@pytest.mark.parametrize("launch_has_census", [False, True])
def test_timing_batch_keeps_bridge_census_off(tmp_path, monkeypatch, launch_has_census):
    disk = tmp_path / "disk"
    emulator = tmp_path / "SheepShaver"
    disk.write_bytes(b"test disk")
    emulator.write_bytes(b"test binary")
    monkeypatch.setattr(photoshop_ab, "HERE", tmp_path)
    monkeypatch.setattr(photoshop_ab, "EMULATOR", emulator)
    monkeypatch.setattr(photoshop_ab, "git_revision", lambda: "test-head")
    monkeypatch.setattr(photoshop_ab, "_host_contention_snapshot", lambda: {"qualified": True})
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(disk))
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "bridge-census-unit")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_RUNS", "2")
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_TEST_TREATMENT")
    monkeypatch.setenv("NS_E2E_AB_A", "0")
    monkeypatch.setenv("NS_E2E_AB_B", "1")
    monkeypatch.setenv(photoshop_ab.FILTER_BRIDGE_CENSUS_ENV, "1")
    monkeypatch.setenv(photoshop_ab.BRIDGE_COUNTS_ENV, "1")

    def fake_child(_command, *, env):
        assert env[photoshop_ab.FILTER_BRIDGE_CENSUS_ENV] == "0"
        assert photoshop_ab.BRIDGE_COUNTS_ENV not in env
        artifact = Path(env["NS_E2E_PHOTOSHOP_ARTIFACT_DIR"])
        artifact.mkdir()
        launch_env = "NS_JIT_NO_HEARTBEAT=1"
        if launch_has_census:
            launch_env += f" {photoshop_ab.BRIDGE_COUNTS_ENV}=1"
        (artifact / "result.json").write_text(json.dumps({
            "source_sha256": photoshop_ab.file_sha256(disk),
            "launch_provenance": {
                "experiment": {
                    "binary_sha256": env["NS_E2E_EXPECTED_BINARY_SHA256"],
                    "heartbeat_quiet": True,
                },
                "launch": {"env": launch_env},
            },
            "filter_workload": {
                "fixture_sha256": photoshop_ab.FIXTURE_SHA256,
                "filter_s": 10.0,
                "host_contention": {
                    "activity_start": {"qualified": True},
                    "activity_end": {"qualified": True},
                },
            },
            "app_launch_s": 5.0,
            "clean_shutdown": True,
        }))
        return 0

    monkeypatch.setattr(photoshop_ab, "run_owned_child", fake_child)
    assert photoshop_ab.main() == int(launch_has_census)
    summary_path = tmp_path / "artifacts" / "photoshop-filter-bridge-census-unit" / "summary.json"
    summary = json.loads(summary_path.read_text())
    assert summary["timing_qualified"] is not launch_has_census
    if launch_has_census:
        assert summary["failure"] == "position 1 attempt 1: bridge census was armed during timing"
