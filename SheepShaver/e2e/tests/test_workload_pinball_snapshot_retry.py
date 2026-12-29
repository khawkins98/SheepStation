"""Pinball's legacy window decision retries owned refusals on one deadline."""
from types import SimpleNamespace

import pytest

import run_newworld_workload as workload


@pytest.mark.parametrize("next_reply", ["ready", "silent", "guard", "lease"])
def test_pinball_after_read_refusal(monkeypatch, tmp_path, next_reply):
    now = 0.0
    requests = []
    def advance(seconds):
        nonlocal now
        now += seconds

    monkeypatch.setattr(workload.time, "monotonic", lambda: now)
    monkeypatch.setattr(workload.time, "sleep", advance)
    refused = workload.uidump.SnapshotUnavailable("guest-read-refused")
    guard = workload.guards.GuardTrippedError([
        workload.guards.GuardFinding("dserr", "fatal", "FAIL", "system-error", "guest error")])
    lease = workload.LifecycleLeaseError("lease changed during read")

    def snapshot(path, *, timeout):
        assert path == tmp_path
        requests.append(timeout)
        if len(requests) == 1:
            advance(0.1)
            raise refused
        if next_reply == "silent":
            advance(timeout)
            raise TimeoutError("no fresh nonce")
        if next_reply == "guard":
            raise guard
        return SimpleNamespace(find=lambda **kwargs: kwargs == {"title": "Ultra Pinball",
                                                                "visible": True})

    def action(callback):
        result = callback()
        if next_reply == "lease":
            raise lease
        return result

    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    def wait():
        workload._wait_for_pinball_window(SimpleNamespace(action=action), object(), tmp_path)

    if next_reply == "ready":
        wait()
        assert len(requests) == 2 and now < 30
    elif next_reply == "silent":
        with pytest.raises(RuntimeError, match="guest-read-refused") as failure:
            wait()
        assert "no fresh nonce" in str(failure.value)
        assert now == 30
        assert requests[-1] == pytest.approx(4.85)
    else:
        expected = guard if next_reply == "guard" else lease
        with pytest.raises(type(expected)) as failure:
            wait()
        assert failure.value is expected
        assert len(requests) == (2 if next_reply == "guard" else 1)
        assert now < 1


def test_typed_pinball_launch_result_preserves_refusal_and_silence(monkeypatch):
    now = 0.0
    requests = []

    def advance(seconds):
        nonlocal now
        now += seconds

    from test_newworld_workload import _doc_win, _make_uidump_snap
    before_launch = [_make_uidump_snap([_doc_win("3D Pinball Demo")])]

    def snapshot(*, timeout):
        if before_launch:
            return before_launch.pop()
        requests.append(timeout)
        if len(requests) == 1:
            raise workload.uidump.SnapshotUnavailable("guest-read-refused")
        advance(timeout)
        raise TimeoutError("no fresh nonce")

    # Skip already-completed Finder navigation. Launch dispatch, snapshot wait,
    # transport exception handling and the public result all use production code.
    for name in ("close_to_desktop", "open_path", "open_folder"):
        monkeypatch.setattr(workload.finder_mod, name, lambda *args, **kwargs: None)
    monkeypatch.setattr(workload.waits, "wait_for_app_event", lambda *args, **kwargs: None)
    driver = workload.UiDriver(snapshot_transport=SimpleNamespace(snapshot=snapshot),
                               clock=lambda: now, sleep=advance, capture_bundle_on_failure=False)
    monkeypatch.setattr(driver, "type_text", lambda *args, **kwargs: None)
    monkeypatch.setattr(driver, "key", lambda *args: None)
    ctx = workload.JourneyContext(driver=driver, clock=lambda: now, sleep=advance)
    monkeypatch.setattr(ctx, "capture", lambda stem: None)
    spec = workload.build_workload_journey(workload.WORKLOADS["pinball-smoke"])
    result = workload.JourneyRunner(capture_bundle_on_step_error=False).run(spec, ctx)

    assert result.verdict == "FAIL" and result.failed_step == "launch"
    assert result.steps[-1].error == result.reason
    assert "guest-read-refused" in result.reason
    assert "no fresh nonce" in result.reason
    assert "pinball_game_window" in result.reason
    assert now == 30.5  # launch's 0.5 s type-to-select settle, then the original 30 s
    assert requests == [5, 5, 5, 5, 5, 5, 2]
