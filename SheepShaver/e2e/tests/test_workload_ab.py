import json
import signal
import subprocess

import pytest

from run_newworld_benchmark import REQUIRE_HEARTBEAT_QUIET_ENV
from workload_ab import (
    apply_host_exclusive_evidence,
    run_host_exclusive_batch,
    run_owned_child,
    summarize,
    valid_experiment,
    valid_treatment,
    verified_heartbeat_quiet,
)


def test_owned_child_returns_exit_status_without_signalling(monkeypatch):
    class Child:
        pid = 41

        def wait(self, timeout=None):
            assert timeout is None
            return 7

    def fake_popen(command, **kwargs):
        assert command == ["workload"]
        assert kwargs == {
            "env": {"A": "B", REQUIRE_HEARTBEAT_QUIET_ENV: "1"},
            "start_new_session": True,
        }
        return Child()

    monkeypatch.setattr("workload_ab.subprocess.Popen", fake_popen)
    monkeypatch.setattr("workload_ab.os.killpg", lambda *_args: pytest.fail(
        "completed child was signalled"))

    assert run_owned_child(["workload"], env={"A": "B"}) == 7


def test_owned_child_interrupt_terminates_and_reaps_group(monkeypatch):
    waits = []
    signals = []

    class Child:
        pid = 42

        def wait(self, timeout=None):
            waits.append(timeout)
            if len(waits) == 1:
                raise KeyboardInterrupt
            if len(waits) == 2:
                raise subprocess.TimeoutExpired("workload", timeout)
            return -signal.SIGKILL

    monkeypatch.setattr("workload_ab.subprocess.Popen",
                        lambda *_args, **_kwargs: Child())
    monkeypatch.setattr("workload_ab.os.killpg",
                        lambda pid, sig: signals.append((pid, sig)))

    with pytest.raises(KeyboardInterrupt):
        run_owned_child(["workload"], env={})

    assert waits == [None, 5, None]
    assert signals == [(42, signal.SIGTERM), (42, signal.SIGKILL)]


def test_common_statistics_and_treatment_validation():
    result = summarize([2.0, 3.0, 4.0])

    assert result["n"] == 3
    assert result["median"] == 3.0
    assert 27.2 < result["cv_pct"] < 27.3
    assert valid_treatment("NS_FEATURE", "__UNSET__", "1")
    assert valid_experiment("NS_FEATURE", "__UNSET__", "__UNSET__",
                            calibration=True)
    assert not valid_experiment("NS_FEATURE", "0", "1", calibration=True)
    assert not valid_treatment("NS-FEATURE", "0", "1")
    assert not valid_treatment("NS_FEATURE", "same", "same")
    assert not valid_treatment("NS_FEATURE", "off value", "on")
    assert not valid_treatment("NS_JIT_NO_HEARTBEAT", "0", "1")
    assert verified_heartbeat_quiet({
        "launch_provenance": {"experiment": {"heartbeat_quiet": True}},
    })
    assert not verified_heartbeat_quiet({
        "launch_provenance": {"experiment": {"heartbeat_quiet": False}},
    })
    assert not verified_heartbeat_quiet(None)


@pytest.mark.parametrize(
    ("evidence", "problem"),
    [
        ({"evidence_error": "bad json"},
         "machine-wide benchmark isolation evidence was unreadable"),
        ({"foreign_emulators": []},
         "host did not reach the required exclusive idle window"),
        ({"admitted_at": "now", "foreign_emulators": [{"pid": 7}]},
         "machine-wide benchmark lease observed a foreign emulator"),
        ({"admitted_at": "now", "foreign_emulators": [],
          "sustained_other_cpu": True},
         "machine-wide benchmark lease observed sustained unrelated CPU load"),
    ],
)
def test_host_evidence_failure_modes_are_fail_closed(evidence, problem):
    summary = {
        "experiment_kind": "aa",
        "baseline_qualification": "qualified",
        "timing_qualified": True,
        "qualification_reasons": [],
    }

    assert apply_host_exclusive_evidence(summary, evidence) == problem
    assert summary["timing_qualified"] is False
    assert summary["baseline_qualification"] == "non_qualifying"
    assert summary["host_exclusive_qualified"] is False
    assert summary["qualification_reasons"] == [problem]


def test_admission_timeout_persists_inconclusive_evidence(tmp_path, monkeypatch):
    batch = tmp_path / "artifacts" / "timeout"
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)

    class TimeoutLease:
        evidence = {"foreign_emulators": [], "wait_timeout": True}

        def __init__(self, **_kwargs):
            pass

        def __enter__(self):
            raise TimeoutError("idle admission timed out")

        def __exit__(self, *_args):
            return None

    called = False

    def workload_main():
        nonlocal called
        called = True
        return 0

    code = run_host_exclusive_batch(
        main=workload_main,
        experiment_id="timeout",
        batch=batch,
        runs=3,
        treatment_env="NS_FEATURE",
        a_value="0",
        b_value="1",
        lease_factory=TimeoutLease,
    )

    assert code == 4
    assert called is False
    evidence = json.loads((batch / "host-exclusive.json").read_text())
    summary = json.loads((batch / "summary.json").read_text())
    assert evidence["wait_timeout"] is True
    assert summary["complete"] is False
    assert summary["timing_qualified"] is False
    assert summary["failure"] == "idle admission timed out"
    assert summary["host_exclusive"] == evidence


def test_existing_parent_lease_bypasses_machine_lease(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "parent-token")

    def forbidden_lease(**_kwargs):
        raise AssertionError("nested lease attempted")

    assert run_host_exclusive_batch(
        main=lambda: 7,
        experiment_id="nested",
        batch=tmp_path / "nested",
        runs=3,
        treatment_env="NS_FEATURE",
        a_value="0",
        b_value="1",
        lease_factory=forbidden_lease,
    ) == 7


def test_equal_arm_calibration_acquires_machine_lease(tmp_path, monkeypatch):
    batch = tmp_path / "calibration"
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)

    class CalibrationLease:
        evidence = {"admitted_at": "now", "foreign_emulators": []}

        def __init__(self, **_kwargs):
            pass

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            pass

    def calibration_main():
        batch.mkdir()
        (batch / "summary.json").write_text(json.dumps({
            "timing_qualified": True,
            "qualification_reasons": [],
        }))
        return 0

    assert run_host_exclusive_batch(
        main=calibration_main,
        experiment_id="calibration",
        batch=batch,
        runs=3,
        treatment_env="NS_E2E_CALIBRATION_CONTROL",
        a_value="__UNSET__",
        b_value="__UNSET__",
        calibration=True,
        lease_factory=CalibrationLease,
    ) == 0
    assert (batch / "host-exclusive.json").is_file()


def test_sustained_cpu_verdict_names_the_responsible_process():
    """A bare percentage is the same sentence every time.

    On 2026-08-04 an A/A batch sat in admission against 172-208% unrelated
    load; the aggregate figure alone had already been reported for three
    sessions without the cause being identified (#504). Name it in the verdict.
    """
    summary = {
        "experiment_kind": "aa",
        "baseline_qualification": "qualified",
        "timing_qualified": True,
        "qualification_reasons": [],
    }
    problem = apply_host_exclusive_evidence(summary, {
        "admitted_at": "now",
        "foreign_emulators": [],
        "sustained_other_cpu": True,
        "sustained_other_cpu_consumers": [
            {"pid": 732, "cpu_percent": 98.3, "command": "/usr/libexec/duetexpertd"},
        ],
    })
    assert "sustained unrelated CPU load" in problem
    assert "/usr/libexec/duetexpertd" in problem
    assert "pid 732" in problem
    assert "98.3%" in problem
    assert summary["timing_qualified"] is False
    assert summary["baseline_qualification"] == "non_qualifying"


def test_sustained_cpu_verdict_survives_missing_attribution():
    """Older evidence files carry no attribution; the verdict must still fire."""
    summary = {"experiment_kind": "aa", "qualification_reasons": []}
    problem = apply_host_exclusive_evidence(summary, {
        "admitted_at": "now", "foreign_emulators": [], "sustained_other_cpu": True,
    })
    assert problem == (
        "machine-wide benchmark lease observed sustained unrelated CPU load")
    assert summary["timing_qualified"] is False
