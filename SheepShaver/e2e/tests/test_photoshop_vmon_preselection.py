from types import SimpleNamespace

import pytest

import run_photoshop_smoke as smoke
from sse2e import guards, uidump
from sse2e.session import LifecycleLeaseError


class PreactionCapture(Exception):
    """Stop when the runner accepts the refreshed desktop."""


def desktop(ptr="0x1"):
    bounds = {"left": 0, "top": 0, "right": 640, "bottom": 480}
    return uidump.Snapshot({
        "sysVersion": "9.2.2", "frontWindowIndex": 0,
        "menuBar": {"menus": [{"title": "Special"}]},
        "windows": [{"ptr": ptr, "title": "Desktop", "active": True,
                     "visible": True, "index": 0, "contentBounds": bounds,
                     "structBounds": bounds}],
    })


@pytest.mark.parametrize("outcome", ["owned", "changed", "silence", "lease", "guard"])
def test_refresh_after_guest_refusal(tmp_path, monkeypatch, outcome):
    elapsed = 0.0
    requests = []
    checks = []

    def advance(seconds):
        nonlocal elapsed
        elapsed += seconds

    def snapshot(directory, *, timeout):
        assert directory == tmp_path
        assert 0 < timeout <= min(3.0, 10.0 - elapsed)
        requests.append(timeout)
        if len(requests) == 1:
            raise uidump.SnapshotUnavailable("guest refused fixture read")
        if outcome == "silence":
            advance(timeout)
            raise TimeoutError("fixture silence")
        if outcome == "guard":
            raise guards.GuardTrippedError([guards.GuardFinding(
                "fixture", "fatal", "FAIL", "system-error", "system error")])
        return desktop("0x2" if outcome == "changed" else "0x1")

    def verify(*, require_live):
        assert require_live
        checks.append(elapsed)
        if outcome == "lease" and len(checks) == 2:
            raise LifecycleLeaseError("fixture lease lost")

    def capture(_path):
        raise PreactionCapture()

    monkeypatch.setattr(smoke, "time", SimpleNamespace(
        monotonic=lambda: elapsed, sleep=advance))
    monkeypatch.setattr(uidump, "snapshot", snapshot)
    runner = SimpleNamespace(verify=verify, dump_dir=tmp_path)
    error = {"owned": PreactionCapture, "changed": RuntimeError,
             "lease": LifecycleLeaseError, "guard": guards.GuardTrippedError,
             "silence": RuntimeError}[outcome]
    with pytest.raises(error) as caught:
        smoke._vmon_open_boot_volume(
            runner, SimpleNamespace(capture=capture), tmp_path, "untitled", desktop())
    if outcome == "silence":
        assert elapsed == pytest.approx(10.0)
        assert "guest refused fixture read" in str(caught.value)
        assert "fixture silence" in str(caught.value)
    else:
        assert len(requests) == (1 if outcome == "lease" else 2)
        assert len(checks) == 2
    if outcome == "changed":
        assert "Desktop changed" in str(caught.value)


@pytest.mark.parametrize("rollover", ["snapshot", "dispatch", "never"])
def test_vm_on_finder_path_checks_live_owner_at_selection(tmp_path, monkeypatch, rollover):
    from sse2e.session import LifecycleLeaseGuard, SlotRunner

    owned = True
    inputs = []
    captures = []
    requests = []
    runner = SlotRunner(tmp_path / "media", tmp_path, None)

    def verify(*, require_live=True):
        assert require_live
        if not owned:
            raise LifecycleLeaseError("successor owns slot")

    runner.guard = SimpleNamespace(verify=verify)
    runner.guard.action = lambda callback: LifecycleLeaseGuard.action(runner.guard, callback)

    def reply(_directory, *, timeout, poll):
        nonlocal owned
        requests.append(timeout)
        count = len(requests)
        raw = desktop().raw
        if count == 1 and rollover == "snapshot":
            owned = False
        if count >= 2:
            raw["menuBar"]["menus"].append({"title": "File", "items": [
                {"index": 1, "text": "Open", "enabled": True}]})
        if count >= 4:
            raw["windows"][0].update(ptr="0x2", title="untitled")
            raw.update(nonce=str(count), ticks=count)
        return uidump.Snapshot(raw)

    class Client:
        def capture(self, path):
            captures.append(path)

        @property
        def type_text(self):
            nonlocal owned
            if rollover == "dispatch":
                owned = False
            return lambda value, **kw: inputs.append(value)

        def key(self, key):
            inputs.append(key)

    monkeypatch.setattr(uidump, "_snapshot", reply)
    monkeypatch.setattr(smoke, "_vmon_wait_actionable_desktop", lambda *_: desktop())
    monkeypatch.setattr(smoke, "_vmon_disk_label_selected", lambda _: True)
    args = runner, Client(), tmp_path, ("untitled",)
    if rollover == "never":
        smoke._open_finder_path(*args, vm_on=True)
        assert inputs == ["untitled", "super-o"]
        assert len(requests) == 5
    else:
        with pytest.raises(LifecycleLeaseError, match="successor owns slot"):
            smoke._open_finder_path(*args, vm_on=True)
        assert inputs == []
        assert len(requests) == 1
        assert len(captures) == (0 if rollover == "snapshot" else 1)


@pytest.mark.parametrize("stage", ["selection", "authorization", "observation"])
@pytest.mark.parametrize("outcome", ["recover", "recover_silence", "expire", "rollover", "rollover_refused", "late"])
def test_vm_on_disk_open_waits(tmp_path, monkeypatch, stage, outcome):
    import json
    from sse2e.session import LifecycleLeaseGuard, SlotRunner

    now = 0.0
    owned = True
    inputs = []
    calls = []
    expected = ["untitled", "super-o"]
    # Interrupt the opened-window pair between two otherwise valid replies.
    at = {"selection": 2, "authorization": 3, "observation": 5}[stage]
    limit = 60.0 if stage == "observation" else 10.0

    def advance(seconds):
        nonlocal now
        now += seconds

    clock = SimpleNamespace(monotonic=lambda: now, sleep=advance)
    runner = SlotRunner(tmp_path / "media", tmp_path, None)

    def verify(*, require_live=True):
        if not owned:
            raise LifecycleLeaseError("successor owns slot")

    runner.guard = SimpleNamespace(verify=verify)
    runner.guard.action = lambda callback: LifecycleLeaseGuard.action(runner.guard, callback)

    delegated = []
    shared_wait = smoke.waits.wait_for_snapshot

    def trace_wait(*args, **kwargs):
        delegated.append((kwargs["step"], kwargs["timeout"], kwargs["snapshot_timeout"]))
        return shared_wait(*args, **kwargs)

    monkeypatch.setattr(smoke.waits, "wait_for_snapshot", trace_wait)

    def reply(_directory, *, timeout, poll):
        nonlocal owned
        n = len(calls) + 1
        calls.append(n)
        assert 0 < timeout <= 3.0 + 1e-12
        if n == at and outcome.startswith("rollover"):
            owned = False
        if n == at and outcome in ("expire", "recover", "rollover_refused"):
            raise uidump.SnapshotUnavailable("guest refused fixture read")
        if n > at and outcome == "expire":
            assert timeout <= limit - now + 1e-12
            advance(timeout)
            raise TimeoutError("fixture silence")
        if n == at and outcome == "recover_silence":
            raise TimeoutError("fixture silence")
        if n == at and outcome == "late":
            advance(limit - now)
        served = n - (outcome.startswith("recover") and n > at)
        raw = desktop().raw
        if served >= 2:
            raw["menuBar"]["menus"].append({"title": "File", "items": [
                {"index": 1, "text": "Open", "enabled": True}]})
        if served >= 4:
            raw["windows"][0].update(ptr="0x2", title="untitled")
            raw.update(nonce=str(n), ticks=n)
        return uidump.Snapshot(raw)

    monkeypatch.setattr(smoke, "time", clock)
    monkeypatch.setattr(uidump, "time", clock)
    monkeypatch.setattr(uidump, "_snapshot", reply)
    monkeypatch.setattr(smoke, "_vmon_wait_actionable_desktop", lambda *_: desktop())
    monkeypatch.setattr(smoke, "_vmon_disk_label_selected", lambda _: True)
    client = SimpleNamespace(capture=lambda path: None, key=inputs.append,
                             type_text=lambda text, **kw: inputs.append(text))
    args = runner, client, tmp_path, ("untitled",)
    if outcome.startswith("recover"):
        smoke._open_finder_path(*args, vm_on=True)
        assert inputs == expected
        assert delegated == [
            ("photoshop_vmon_preselection_desktop", 10.0, 3.0),
            ("photoshop_vmon_disk_selection", 10.0, 3.0),
            ("photoshop_vmon_disk_preopen", 10.0, 3.0),
            ("photoshop_vmon_disk_opened", 60.0, 3.0),
        ]
        # Neither a refusal nor silence may join replies across a gap.
        assert len(calls) == (7 if stage == "observation" else 6)
        return

    if outcome.startswith("rollover"):
        with pytest.raises(LifecycleLeaseError, match="successor owns slot"):
            smoke._open_finder_path(*args, vm_on=True)
        assert len(calls) == at
    else:
        reason = {"selection": "did not enable File/Open",
                  "authorization": "lost current Desktop/Open",
                  "observation": "did not open within 60s"}[stage]
        with pytest.raises(RuntimeError, match=reason) as caught:
            smoke._open_finder_path(*args, vm_on=True)
        assert now == pytest.approx(limit)
        if outcome == "expire":
            assert "guest refused fixture read" in str(caught.value)
            assert "fixture silence" in str(caught.value)
        if stage == "observation":
            receipt = json.loads((tmp_path / "00-vmon-disk-open-timeout.json").read_text())
            assert receipt["last_ui_reply"]["nonce"] == "4"
            assert receipt["frame_status"] == "CAPTURED"
    assert inputs == (expected if stage == "observation" else ["untitled"])
