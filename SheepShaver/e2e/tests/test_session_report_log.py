"""Offline checks for lease classification during failure reporting."""
from unittest.mock import Mock

import pytest

from sse2e import session, uidump
from test_newworld_benchmark import _refused_action, _started, owned_slot


def test_confirmed_exit_records_owned_outcome(owned_slot, monkeypatch):
    runner = _started(owned_slot)[0]

    def read_at_exit():
        exc, _ = _refused_action(owned_slot, "guest_exit")
        raise exc

    monkeypatch.setattr(runner, "log_text", read_at_exit)
    result = {}
    assert runner.report_log(result) is None
    assert result["verdict"] == "FAIL"
    assert result["reason"].startswith("guest exited during the run:")
    assert result["slot_outcome"] == {
        "exit": 70, "timed_out": False, "relay_exit": 70, "lease_exit_status": "70",
    }


def test_identity_loss_discards_log_and_stale_outcome():
    runner = Mock(spec=session.SlotRunner)
    runner.slot_outcome.side_effect = session.LifecycleLeaseError("rolled over")
    result = {"slot_outcome": {"exit": 70}}
    assert session.SlotRunner.report_log(runner, result) is None
    assert result == {"verdict": "INCONCLUSIVE", "lease_refusal":
                      "lifecycle lease refusal during failure artifacts: rolled over"}
    runner.guest_exit_outcome.assert_not_called()


@pytest.mark.parametrize("exc,field", [
    (uidump.SnapshotUnavailable("snapshot missing"), "artifact_error"),
    (session.LifecycleLeaseExited("emulator exited"), "artifact_refresh_refusal"),
])
def test_optional_evidence_preserves_primary_failure(exc, field):
    runner = Mock(spec=session.SlotRunner)
    runner.log_text.side_effect = exc
    primary = {"verdict": "FAIL", "reason": "application crashed"}
    result = primary.copy()
    assert session.SlotRunner.report_log(runner, result, refresh=True) is None
    assert str(exc) in result.pop(field)
    assert result == primary
    runner.slot_outcome.assert_not_called()
    runner.guest_exit_outcome.assert_not_called()
