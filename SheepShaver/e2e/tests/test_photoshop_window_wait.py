"""Host-only controls for private Photoshop observation; no guest is launched."""
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_photoshop_smoke as smoke
from sse2e import uidump
from sse2e.process_census import CensusUnmeasured
from test_uidump_foreground import reply


class Clock:
    now = 0.0

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        assert seconds >= 0
        self.now += seconds


def snapshot(*, owner="Adobe Photoshop 7.0", active=True, palette_first=False,
             bounds=None):
    raw = reply()
    process = raw["uiOwnership"]["process"]
    process.update(name=owner, nameHex=owner.encode("mac_roman").hex())
    process["appSpec"].update(name=owner, nameHex=owner.encode("mac_roman").hex())
    raw["screen"] = {"width": 640, "height": 480}
    document = {
        "index": 1 if palette_first else 0, "title": "NewSheep Filter Bench.tif",
        "windowClass": "document", "visible": True, "active": active,
        "contentBounds": bounds or {"left": 60, "top": 80, "right": 400, "bottom": 400},
        "structBounds": {"left": 54, "top": 54, "right": 406, "bottom": 406},
    }
    raw["windows"] = [document]
    if palette_first:
        raw["windows"].insert(0, {**document, "index": 0, "title": ""})
    raw["frontWindowIndex"] = 0
    snap = uidump.Snapshot(raw)
    snap.foreground_process = uidump.validate_foreground(raw, "owned")
    return snap


def refusal():
    raw = reply()
    raw["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    return uidump.ForegroundBudgetExpired("owned", raw)


@pytest.fixture
def drive(monkeypatch, tmp_path):
    clock = Clock()
    monkeypatch.setattr(smoke.time, "monotonic", clock.monotonic)
    monkeypatch.setattr(smoke.time, "sleep", clock.sleep)
    calls = []
    actions = []
    values = []

    def read(_dump, *, timeout):
        assert uidump._foreground_requests.get()
        calls.append(timeout)
        assert timeout <= 30.0 - clock.now
        value = values.pop(0) if len(values) > 1 else values[0]
        clock.now += min(2.5, timeout)
        if isinstance(value, BaseException):
            raise value
        return value

    def action(callback):
        actions.append("before")
        result = callback()
        actions.append("after")
        return result

    monkeypatch.setattr(uidump, "snapshot", read)
    runner = SimpleNamespace(dump_dir=tmp_path, action=action)

    def run():
        return smoke._wait_private_photoshop_window(
            runner, tmp_path, title_contains="NewSheep Filter Bench", window_class="document",
            timeout=30.0, evidence_stem="document-wait")

    return SimpleNamespace(clock=clock, calls=calls, actions=actions, values=values,
                           runner=runner, run=run,
                           evidence=lambda: json.loads((tmp_path / "document-wait.json").read_text()))


def test_completed_refusal_then_qualified_document_uses_original_deadline(drive):
    accepted = snapshot()
    drive.values.extend([refusal(), accepted])
    assert drive.run() is accepted
    assert drive.calls == [30.0, 27.25]
    assert drive.clock.now == 5.25
    assert drive.actions == ["before", "after", "before", "after"]
    assert [item["status"] for item in drive.evidence()["observations"]] == [
        "FOREGROUND_BUDGET", "QUALIFIED"]
    assert drive.evidence()["observations"][0]["nonce"] == "owned"
    assert drive.evidence()["status"] == "MATCHED"
    assert not uidump._foreground_requests.get()


def test_repeated_completed_refusals_stop_at_original_deadline(drive):
    drive.values.append(refusal())
    with pytest.raises(smoke.ReadinessUnmeasured, match="unavailable within 30s"):
        drive.run()
    assert drive.clock.now == 30.0
    assert len(drive.calls) == 11
    assert drive.evidence()["status"] == "UNMEASURED"
    assert all(item["status"] == "FOREGROUND_BUDGET" for item in drive.evidence()["observations"])


def test_unknown_host_timeout_does_not_replace_outstanding_query(drive):
    drive.values.extend([TimeoutError("host request still outstanding"), snapshot()])
    with pytest.raises(smoke.ReadinessUnmeasured, match="request completion unknown"):
        drive.run()
    assert len(drive.calls) == 1
    assert drive.evidence()["observations"][0]["status"] == "HOST_TIMEOUT"


def test_wrong_owner_never_authorizes_photoshop_window(drive):
    drive.values.append(snapshot(owner="Finder"))
    with pytest.raises(smoke.ReadinessUnmeasured, match="no qualified Photoshop owner"):
        drive.run()
    assert len(drive.calls) == 1


def test_background_document_never_authorizes_menu_input(drive):
    drive.values.append(snapshot(active=False))
    with pytest.raises(smoke.ReadinessUnmeasured, match="unavailable"):
        drive.run()
    assert drive.clock.now == 30.0


def test_active_document_behind_palette_is_valid(drive):
    accepted = snapshot(palette_first=True)
    drive.values.append(accepted)
    assert drive.run() is accepted


@pytest.mark.parametrize("bounds", [
    {"left": 0, "top": 20, "right": 0, "bottom": 400},
    {"left": -1, "top": 20, "right": 300, "bottom": 400},
    {"left": 0, "top": 20, "right": 641, "bottom": 400},
])
def test_invalid_document_bounds_never_authorize_input(drive, bounds):
    drive.values.append(snapshot(bounds=bounds))
    with pytest.raises(smoke.ReadinessUnmeasured, match="unavailable"):
        drive.run()


def test_lease_failure_propagates_without_guest_query(drive):
    def refused(_callback):
        raise smoke.LifecycleLeaseError("fixture lease changed")
    drive.runner.action = refused
    with pytest.raises(smoke.LifecycleLeaseError, match="lease changed"):
        drive.run()
    assert drive.calls == []


def test_post_query_lease_failure_after_completed_refusal_is_not_retried(drive):
    drive.values.extend([refusal(), snapshot()])
    def changed_after(callback):
        callback()
        raise smoke.LifecycleLeaseError("fixture lease changed after refusal")
    drive.runner.action = changed_after
    with pytest.raises(smoke.LifecycleLeaseError, match="changed after refusal"):
        drive.run()
    assert len(drive.calls) == 1
    assert drive.evidence()["status"] == "INTERRUPTED"


def test_malformed_ownership_is_not_retried(drive):
    drive.values.append(CensusUnmeasured("malformed ownership fixture"))
    with pytest.raises(CensusUnmeasured, match="malformed ownership"):
        drive.run()
    assert len(drive.calls) == 1


def test_lease_check_consuming_deadline_prevents_new_query(drive):
    def delayed(callback):
        drive.clock.now = 30.0
        return callback()
    drive.runner.action = delayed
    with pytest.raises(smoke.ReadinessUnmeasured, match="deadline expired before query"):
        drive.run()
    assert drive.calls == []


def test_deadline_remainder_caps_query_and_rejects_late_match(drive):
    drive.values.append(snapshot())
    def delayed(callback):
        drive.clock.now = 29.75
        return callback()
    drive.runner.action = delayed
    with pytest.raises(smoke.ReadinessUnmeasured, match="unavailable within 30s"):
        drive.run()
    assert drive.calls == [0.25]
    assert drive.clock.now == 30.0
    assert drive.evidence()["status"] == "UNMEASURED"


@pytest.fixture
def polling(monkeypatch, tmp_path):
    """Real uidump.snapshot polls real nonce files against a controlled clock.

    Only publication, clock and lease boundaries are simulated. In particular,
    snapshot's timeout loop is NOT mocked to return after an ignored timeout.
    """
    state = SimpleNamespace(now=0.0, plans=[], requests=[], publications=[], pending=None,
                            pre_delay=0.0, post_delay=0.0, pre_failure=None, post_failure=None,
                            postchecks=[], actions=[], nonce_counter=0,
                            window_class="document", match_title="NewSheep Filter Bench")
    dump = tmp_path / "ui"
    original_replace = uidump.os.replace
    actual_snapshot = uidump.snapshot

    def new_nonce():
        state.nonce_counter += 1
        return SimpleNamespace(hex=f"{state.nonce_counter:08x}" + "0" * 24)

    def replace(source, destination):
        original_replace(source, destination)
        if Path(destination) == dump / "ns_ui.req":
            request = json.loads(Path(destination).read_text())
            assert request.get("ownership") == "foreground-v1"
            state.requests.append({"nonce": request["nonce"], "created_s": state.now,
                                   "postchecks_before_request": len(state.postchecks)})
            plan = state.plans.pop(0) if state.plans else None
            state.pending = (state.now + plan[0], request["nonce"], plan[1]) if plan else None

    def sleep(seconds):
        assert seconds >= 0
        until = state.now + seconds
        if state.pending is not None and state.pending[0] <= until:
            publication, nonce, kind = state.pending
            raw = snapshot().raw
            raw["nonce"] = raw["uiOwnership"]["nonce"] = nonce
            if state.window_class == "dialog":
                raw["windows"][0].update(title="Unsharp Mask", windowClass="dialog", isDialog=True)
            if kind == "refusal":
                raw["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
            (dump / "ns_ui.A.json").write_text(json.dumps(raw))
            (dump / "ns_ui.done").write_text(json.dumps({"nonce": nonce}))
            state.publications.append({"nonce": nonce, "completed_s": publication, "kind": kind})
            state.pending = None
        state.now = until

    def action(callback):
        state.actions.append("before")
        if state.pre_failure is not None:
            raise state.pre_failure
        sleep(state.pre_delay)
        result = callback()
        sleep(state.post_delay)
        if state.post_failure is not None:
            raise state.post_failure
        state.actions.append("after")
        state.postchecks.append(state.requests[-1]["nonce"])
        return result

    monkeypatch.setattr(uidump.uuid, "uuid4", new_nonce)
    monkeypatch.setattr(uidump.os, "replace", replace)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: state.now)
    monkeypatch.setattr(smoke.time, "sleep", sleep)
    state.runner = SimpleNamespace(dump_dir=dump, action=action)
    state.actual_snapshot = actual_snapshot
    def run(helper=None, timeout=30.0):
        assert uidump.snapshot is actual_snapshot
        return (helper or smoke._wait_private_photoshop_window)(state.runner, tmp_path,
            title_contains=state.match_title, window_class=state.window_class,
            timeout=timeout, evidence_stem="document-wait")
    state.run = run
    state.evidence = lambda: json.loads((tmp_path / "document-wait.json").read_text())
    return state


def test_actual_polling_completed_reply_at_5_01_within_phase_is_observed(polling):
    polling.plans.append((5.01, "qualified"))
    observed = polling.run()
    assert observed.raw["nonce"] == polling.requests[0]["nonce"]
    assert len(polling.requests) == 1 and 5.01 <= polling.now < 5.1
    assert polling.publications[0]["completed_s"] == 5.01
    assert polling.evidence()["observations"][0]["request_timeout_s"] == 30.0
    assert polling.evidence()["status"] == "MATCHED"


def test_actual_polling_5_01_refusal_allows_exactly_one_new_nonce_after_postlease(polling):
    polling.plans.extend([(5.01, "refusal"), (0.1, "qualified")])
    observed = polling.run()
    assert len(polling.requests) == 2 and len(polling.publications) == 2
    first, second = polling.requests
    assert first["nonce"] != second["nonce"] and observed.raw["nonce"] == second["nonce"]
    assert second["postchecks_before_request"] == 1
    assert polling.postchecks == [first["nonce"], second["nonce"]]
    assert polling.actions == ["before", "after", "before", "after"]
    assert [item["status"] for item in polling.evidence()["observations"]] == ["FOREGROUND_BUDGET", "QUALIFIED"]


def test_actual_polling_positive_is_killed_by_restoring_old_per_request_cap(polling):
    import inspect
    source = inspect.getsource(smoke._wait_private_photoshop_window)
    assignment = 'observation["request_timeout_s"] = query_remaining'
    assert source.count(assignment) == 1
    mutant = source.replace(assignment, 'observation["request_timeout_s"] = min(5.0, query_remaining)')
    scope = dict(smoke.__dict__)
    exec(compile(mutant, "<restore-private-five-second-cap>", "exec"), scope)
    polling.plans.append((5.01, "qualified"))
    with pytest.raises(smoke.ReadinessUnmeasured, match="request completion unknown"):
        polling.run(helper=scope["_wait_private_photoshop_window"])
    assert len(polling.requests) == 1 and polling.postchecks == []
    assert polling.evidence()["observations"][0]["request_timeout_s"] == 5.0
    assert polling.evidence()["status"] == "UNMEASURED"


def test_actual_polling_unknown_completion_uses_original_phase_wall_without_replacement(polling):
    with pytest.raises(smoke.ReadinessUnmeasured, match="request completion unknown"):
        polling.run()
    assert len(polling.requests) == 1 and not polling.publications and not polling.postchecks
    assert 30.0 <= polling.now < 30.1
    assert polling.evidence()["observations"][0]["status"] == "HOST_TIMEOUT"


@pytest.mark.parametrize("kind", ["qualified", "refusal"])
def test_actual_polling_postlease_late_reply_never_authorizes_or_replaces(polling, kind):
    polling.plans.append((29.8, kind))
    polling.post_delay = 0.3
    with pytest.raises(smoke.ReadinessUnmeasured, match="unavailable within 30s"):
        polling.run()
    assert len(polling.requests) == 1 and polling.now >= 30.0
    assert len(polling.postchecks) == 1
    assert polling.evidence()["status"] == "UNMEASURED"


def test_actual_polling_request_recomputes_remaining_budget_after_prelease(polling):
    polling.pre_delay = 4.0
    polling.plans.append((5.01, "qualified"))
    polling.run()
    assert polling.requests[0]["created_s"] == 4.0
    assert polling.evidence()["observations"][0]["request_timeout_s"] == 26.0
    assert 9.01 <= polling.now < 9.1


def test_actual_polling_prelease_failure_issues_no_request(polling):
    failure = smoke.LifecycleLeaseError("prelease moved")
    polling.pre_failure = failure
    with pytest.raises(smoke.LifecycleLeaseError) as caught:
        polling.run()
    assert caught.value is failure and polling.requests == []


def test_actual_polling_prelease_expiry_issues_no_request(polling):
    polling.pre_delay = 30.0
    with pytest.raises(smoke.ReadinessUnmeasured, match="deadline expired before query"):
        polling.run()
    assert polling.requests == []


def test_actual_polling_completed_refusal_postlease_failure_prevents_new_nonce(polling):
    polling.plans.extend([(5.01, "refusal"), (0.1, "qualified")])
    failure = smoke.LifecycleLeaseError("postlease moved after completed refusal")
    polling.post_failure = failure
    with pytest.raises(smoke.LifecycleLeaseError) as caught:
        polling.run()
    assert caught.value is failure and len(polling.requests) == 1 and len(polling.plans) == 1
    assert polling.postchecks == []


def test_actual_polling_slow_persistence_cannot_grant_late_success(polling, monkeypatch):
    polling.plans.append((0.1, "qualified"))
    original = Path.write_text
    def delayed(path, *args, **kwargs):
        value = original(path, *args, **kwargs)
        if path.name == "document-wait.json.partial": polling.now = 30.1
        return value
    monkeypatch.setattr(Path, "write_text", delayed)
    with pytest.raises(smoke.ReadinessUnmeasured, match="evidence exceeded original deadline"):
        polling.run()
    assert len(polling.requests) == 1 and polling.evidence()["status"] == "UNMEASURED"


def test_actual_polling_dialog_uses_original_twenty_second_phase(polling):
    polling.window_class = "dialog"
    polling.match_title = "Unsharp Mask"
    polling.plans.append((5.01, "qualified"))
    observed = polling.run(timeout=20.0)
    assert observed.find(title="Unsharp Mask", window_class="dialog")
    assert polling.evidence()["observations"][0]["request_timeout_s"] == 20.0
    assert 5.01 <= polling.now < 5.1
