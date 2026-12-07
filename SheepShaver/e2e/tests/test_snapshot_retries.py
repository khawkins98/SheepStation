import json
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from sse2e import guards, modal_alert, repair, uidump
from sse2e.session import LifecycleLeaseExited


class Clock:
    now = 0.0

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def test_repair_retries_selected_surface(monkeypatch, tmp_path):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    unavailable = uidump.SnapshotUnavailable("guest-read-refused")
    read = Mock(side_effect=unavailable)
    monkeypatch.setattr(uidump, "snapshot", read)
    vnc = Mock()
    with pytest.raises(uidump.SnapshotUnavailable) as caught:
        repair.check_and_dismiss(SimpleNamespace(dump_dir=tmp_path), vnc, tmp_path)
    assert caught.value is unavailable
    assert clock.now == 1.25
    assert read.call_count > 1
    vnc.capture.assert_not_called()


def test_detect_recovers(monkeypatch):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    snap = uidump.Snapshot({"windows": []})
    read = Mock(side_effect=[uidump.SnapshotUnavailable("busy"), snap])
    monkeypatch.setattr(uidump, "snapshot", read)
    assert modal_alert.detect_live("dump", timeout=1) == modal_alert.classify(snap)
    assert read.call_args.kwargs["timeout"] == pytest.approx(0.95)


@pytest.mark.parametrize("error", [
    LifecycleLeaseExited("exited"),
    guards.GuardTrippedError([guards.GuardFinding("test", "fatal", "FAIL", "exit", "exited")]),
])
def test_refusal_propagates(monkeypatch, error):
    read = Mock(side_effect=error)
    monkeypatch.setattr(uidump, "snapshot", read)
    with pytest.raises(type(error)) as caught:
        modal_alert.detect_live("dump")
    assert caught.value is error
    read.assert_called_once()


def test_absence_refusal_interrupts_streak(monkeypatch):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    snap = Mock(windows=[object()])
    snap.find.return_value = []
    read = Mock(side_effect=[snap, uidump.SnapshotUnavailable("busy"), snap, snap])
    monkeypatch.setattr(uidump, "snapshot", read)
    assert uidump.wait_window_absent("dump", "closed", samples=2) is snap
    assert read.call_count == 4


def test_window_wait_retains_final_reason(monkeypatch):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    read = Mock(side_effect=uidump.SnapshotUnavailable("guest-read-refused"))
    monkeypatch.setattr(uidump, "snapshot", read)
    with pytest.raises(TimeoutError, match="guest-read-refused"):
        uidump.wait_for_window("dump", title="target", timeout=0.6)
    assert clock.now == 0.6
    assert read.call_count == 2


@pytest.mark.parametrize("silent", [False, True])
def test_nonce_transport_preserves_decision_budget(monkeypatch, tmp_path, silent):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    requests = []

    def advance(seconds):
        clock.now += seconds
        req = json.loads((tmp_path / "ns_ui.req").read_text())
        if req in requests:
            return
        requests.append(req)
        reply = {"nonce": req["nonce"], "windows": []}
        if len(requests) == 1:
            reply.update(snapshotStatus="UNAVAILABLE", snapshotReason="guest-read-refused")
        elif silent:
            return
        (tmp_path / "ns_ui.A.json").write_text(json.dumps(reply))
        (tmp_path / "ns_ui.done").write_text(json.dumps({"nonce": req["nonce"]}))

    monkeypatch.setattr(clock, "sleep", advance)
    if silent:
        with pytest.raises(uidump.SnapshotUnavailable, match="guest-read-refused") as caught:
            uidump.retry_unavailable(tmp_path, timeout=0.151)
        assert caught.value.raw["nonce"] == requests[0]["nonce"]
        assert isinstance(caught.value.__cause__, TimeoutError)
        assert clock.now == pytest.approx(0.151)
    else:
        snap = uidump.retry_unavailable(tmp_path, timeout=0.151)
        assert snap.nonce == requests[1]["nonce"]
        assert clock.now == pytest.approx(0.15)
    assert len(requests) == 2
    assert all(req["backends"] == ["A"] for req in requests)


def test_repair_refuses_silence_after_guest_refusal(monkeypatch, tmp_path):
    clock = Clock()
    monkeypatch.setattr(uidump, "time", clock)
    refused = uidump.SnapshotUnavailable("guest-read-refused")
    read = Mock(side_effect=[refused, TimeoutError("no second reply")])
    monkeypatch.setattr(uidump, "snapshot", read)
    vnc = Mock()
    with pytest.raises(uidump.SnapshotUnavailable) as caught:
        repair.check_and_dismiss(SimpleNamespace(dump_dir=tmp_path), vnc, tmp_path)
    assert caught.value is refused
    assert isinstance(caught.value.__cause__, TimeoutError)
    vnc.capture.assert_not_called()


def test_lease_failure_after_refused_read_stops_retry(monkeypatch, tmp_path):
    lease = Mock(side_effect=[None, LifecycleLeaseExited("guest exited")])
    read = Mock(side_effect=uidump.SnapshotUnavailable("guest-read-refused"))
    monkeypatch.setattr(uidump, "_snapshot", read)
    with uidump.lease_bound_snapshots(lease), pytest.raises(LifecycleLeaseExited):
        uidump.retry_unavailable(tmp_path)
    read.assert_called_once()
