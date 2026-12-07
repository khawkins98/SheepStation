"""Offline checks for action custody at the journey reporting boundary."""
import json
from types import SimpleNamespace

import pytest

from sse2e import journey, session
from test_newworld_benchmark import _refused_action, _started, owned_slot


@pytest.mark.parametrize("later_refusal", [False, True])
def test_action_exit_survives_log_receipts(owned_slot, tmp_path, monkeypatch, later_refusal):
    owner = _started(owned_slot)[0]
    runner = SimpleNamespace(_runner=owner)
    exc, _ = _refused_action(owned_slot, "guest_exit")

    def refused():
        raise session.LifecycleLeaseError("rolled over")

    monkeypatch.setattr(owner, "log_text", refused if later_refusal else lambda: "owned log")
    result = {}
    assert journey.report_failure(runner, tmp_path, result, exc, label="app", log_name="tail") == 1
    assert result["reason"] == f"guest exited during the run: {exc}"
    assert result["slot_outcome"]["exit"] == 70
    monkeypatch.setattr(owner, "log_text", refused)
    journey.refresh_failure(runner, tmp_path, result, log_name="tail")
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"]["exit"] == 70
    assert "rolled over" in result["artifact_refresh_refusal"]
    assert json.loads((tmp_path / "result.json").read_text()) == result
    if later_refusal:
        assert not (tmp_path / "tail").exists()
    else:
        assert (tmp_path / "tail").read_text() == "owned log"


@pytest.mark.parametrize("scenario", ["foreign_binary", "rollover"])
def test_foreign_action_skips_log(owned_slot, tmp_path, monkeypatch, scenario):
    owner = _started(owned_slot)[0]
    exc, _ = _refused_action(owned_slot, scenario)
    monkeypatch.setattr(owner, "report_log", lambda *_: pytest.fail("read foreign receipt"))
    result = {}
    assert journey.report_failure(owner, tmp_path, result, exc, label="app", log_name="tail") == 4
    assert result == {"verdict": "INCONCLUSIVE", "lease_refusal": str(exc), "error": str(exc)}


def test_unbound_exit_has_no_crash_receipt(tmp_path):
    result = {}
    exc = session.LifecycleLeaseExited("exit status unknown")
    assert journey.report_failure(None, tmp_path, result, exc, label="app", log_name="tail") == 4
    assert result["guest_exit_refusal"] == "no slot run is bound"
    assert result["verdict"] == "INCONCLUSIVE"
    assert not (tmp_path / "tail").exists()


@pytest.mark.parametrize("refresh", [False, True])
def test_unwritable_tail_preserves_owned_exit(owned_slot, tmp_path, refresh):
    owner = _started(owned_slot)[0]
    exc, _ = _refused_action(owned_slot, "guest_exit")
    (tmp_path / "blocked").mkdir()
    result = {}
    code = journey.report_failure(
        owner, tmp_path, result, exc, label="app", log_name="tail" if refresh else "blocked",
    )
    if refresh:
        assert "artifact_error" not in result
        journey.refresh_failure(owner, tmp_path, result, log_name="blocked")
    assert code == 1
    assert json.loads((tmp_path / "result.json").read_text()) == result
    assert result["error"] == str(exc)
    assert result["reason"] == f"guest exited during the run: {exc}"
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"]["exit"] == 70
    assert "IsADirectoryError" in result["artifact_error"]
