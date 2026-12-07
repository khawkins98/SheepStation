import json
from pathlib import Path

import run_appleworks_ab as appleworks_ab
from run_appleworks_ab import _apply_host_exclusive_evidence, _summary
from sse2e.makefile_text import read_makefile_text


def test_summary_reports_population_cv_for_arm_values():
    summary = _summary([4.147, 4.147, 4.142])

    assert summary["median"] == 4.147
    assert summary["cv_pct"] < 0.1


def test_scheduler_forwards_named_treatment_into_child():
    here = Path(__file__).resolve().parent.parent
    text = (here / "run_appleworks_ab.py").read_text()
    child = (here / "run_appleworks_smoke.py").read_text()

    assert '"NS_E2E_TREATMENT_ENV": treatment_env' in text
    assert '"NS_E2E_TREATMENT_VALUE": values[arm]' in text
    assert "treatment = treatment_from_environment()" in child
    assert '"NS_E2E_EXPECTED_BINARY_SHA256": expected["binary_sha256"]' in text


def test_scheduler_forcibly_disables_attribution_observers():
    text = Path(__import__("run_appleworks_ab").__file__).read_text()

    assert '"NS_E2E_APPLEWORKS_PROFILE": "0"' in text
    assert '"NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS": "0"' in text
    assert '"NS_E2E_JIT_NATIVE_MAP": "0"' in text
    assert 'result.get("timing_observer_free") is not True' in text
    assert "not verified_heartbeat_quiet(result)" in text


def test_host_exclusive_runtime_contention_rejects_timing():
    summary = {"timing_qualified": True, "qualification_reasons": []}
    evidence = {
        "admitted_at": "2026-08-02T12:00:00Z",
        "foreign_emulators": [],
        "sustained_other_cpu": True,
    }

    problem = _apply_host_exclusive_evidence(summary, evidence)
    assert problem == "machine-wide benchmark lease observed sustained unrelated CPU load"
    assert summary["timing_qualified"] is False
    assert summary["host_exclusive_qualified"] is False
    assert summary["qualification_reasons"] == [problem]


def test_run_owns_and_persists_default_host_exclusive_lease(tmp_path, monkeypatch):
    experiment_id = "appleworks-lease-unit"
    monkeypatch.setattr(appleworks_ab, "HERE", tmp_path)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", experiment_id)
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_TEST_TREATMENT")
    monkeypatch.setenv("NS_E2E_AB_A", "off")
    monkeypatch.setenv("NS_E2E_AB_B", "on")

    class FakeLease:
        evidence = {
            "admitted_at": "2026-08-02T12:00:00Z",
            "foreign_emulators": [],
        }

        def __init__(self, **_kwargs):
            pass

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            self.evidence["released_at"] = "2026-08-02T12:01:00Z"

    def fake_main():
        batch = tmp_path / "artifacts" / f"appleworks-{experiment_id}"
        batch.mkdir(parents=True)
        (batch / "summary.json").write_text(json.dumps({
            "timing_qualified": True,
            "qualification_reasons": [],
        }))
        return 0

    monkeypatch.setattr(appleworks_ab, "HostExclusiveLease", FakeLease)
    monkeypatch.setattr(appleworks_ab, "main", fake_main)

    assert appleworks_ab.run() == 0
    batch = tmp_path / "artifacts" / f"appleworks-{experiment_id}"
    summary = json.loads((batch / "summary.json").read_text())
    evidence = json.loads((batch / "host-exclusive.json").read_text())
    assert summary["host_exclusive_qualified"] is True
    assert summary["host_exclusive"] == evidence
    assert evidence["released_at"] == "2026-08-02T12:01:00Z"


def test_make_target_exposes_unset_equal_arm_calibration():
    makefile = read_makefile_text(appleworks_ab.HERE.parent / "Makefile")

    assert "e2e-newworld-appleworks-aa:" in makefile
    assert "NS_E2E_AA=1 NS_E2E_AB_ENV=NS_E2E_CALIBRATION_CONTROL" in makefile
    assert "NS_E2E_AB_A=__UNSET__ NS_E2E_AB_B=__UNSET__" in makefile
