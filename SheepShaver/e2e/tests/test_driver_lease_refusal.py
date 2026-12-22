"""Offline driver verdicts through the public snapshot and input paths."""
import json
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from sse2e import failure_bundle, session
from sse2e.driver import UiDriver
from test_newworld_benchmark import _started, action_exit_scenario, owned_slot


@pytest.mark.parametrize("operation", ["snapshot", "key"])
@pytest.mark.parametrize("scenario,verdict", [("guest_exit", "FAIL"), ("rollover", "UNMEASURED")])
def test_driver_bundle(owned_slot, tmp_path, monkeypatch, operation, scenario, verdict):
    runner = _started(owned_slot)[0]
    trigger, _ = action_exit_scenario(owned_slot, scenario)
    log = Mock(return_value="[APP] successor")
    raw_capture = Mock()
    fallback_capture = Mock()
    runner.vnc = SimpleNamespace(capture=fallback_capture)
    driver = UiDriver(
        runner, artifacts_dir=tmp_path, log_fn=log,
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout: trigger()),
        vnc=SimpleNamespace(key=lambda name: trigger(), capture=raw_capture),
    )
    driver._last_snapshot = {"origin": "unverified cache"}
    classify = Mock(wraps=session.classify_lease_refusal)
    monkeypatch.setattr(session, "classify_lease_refusal", classify)
    with pytest.raises(session.LifecycleLeaseError) as caught:
        if operation == "key":
            driver.key("enter")
        else:
            driver.snapshot()
    classify.assert_called_once_with(runner, caught.value)
    bundle, = tmp_path.rglob("bundle.json")
    metadata = json.loads(bundle.read_text())
    assert metadata["verdict_class"] == verdict
    assert metadata["lease"]["rundir"] == runner.guard.identity.rundir_text
    assert not metadata["lease"]["valid"]
    assert {p.name for p in bundle.parent.iterdir()} == {"bundle.json", "lease.json"}
    for artifact in ("screenshot", "snapshot_json", "uidump_text", "log_slice"):
        assert not metadata["artifacts"][artifact]["present"]
    raw_capture.assert_not_called()
    fallback_capture.assert_not_called()
    log.assert_not_called()


def test_bound_client_owns_key_even_if_capture_fails(tmp_path, monkeypatch):
    owner = Mock(spec=session.SlotRunner)
    primary = session.LifecycleLeaseExited("bound client exited")
    owner.guard = None
    owner.action.side_effect = primary
    other = Mock(spec=session.SlotRunner)
    client = session.LeaseBoundClient(owner, SimpleNamespace(key=lambda name: None))
    driver = UiDriver(other, vnc=client, artifacts_dir=tmp_path)
    capture = Mock(side_effect=OSError("artifact volume full"))
    monkeypatch.setattr(failure_bundle, "capture_failure_bundle", capture)
    with pytest.raises(session.LifecycleLeaseExited) as caught:
        driver.key("enter")
    assert caught.value is primary
    owner.guest_exit_outcome.assert_called_once_with()
    other.guest_exit_outcome.assert_not_called()
    assert capture.call_args.kwargs["verdict_class"] == "FAIL"

def test_bound_key_receipt_identifies_dispatch_owner(owned_slot, tmp_path):
    owner = _started(owned_slot)[0]
    trigger, _ = action_exit_scenario(owned_slot, "guest_exit")
    ambient = SimpleNamespace(
        lease={"emu_pid": 999, "start": "foreign", "rundir": "/foreign"},
        vnc=SimpleNamespace(capture=Mock()), log_text=Mock(),
    )
    client = owner.guarded_client(SimpleNamespace(key=lambda name: trigger()))
    driver = UiDriver(ambient, vnc=client, artifacts_dir=tmp_path)
    with pytest.raises(session.LifecycleLeaseExited):
        driver.key("enter")
    bundle, = tmp_path.rglob("bundle.json")
    metadata = json.loads(bundle.read_text())
    assert metadata["verdict_class"] == "FAIL"
    assert metadata["lease"]["emu_pid"] == owner.guard.identity.emulator_pid
    ambient.vnc.capture.assert_not_called()
    ambient.log_text.assert_not_called()


@pytest.mark.parametrize("operation", ["snapshot", "click"])
@pytest.mark.parametrize("exit_during_geometry", [True, False])
def test_geometry_dispatch(owned_slot, tmp_path, monkeypatch, operation, exit_during_geometry):
    from test_driver import _desktop_snapshot

    owner = _started(owned_slot)[0]
    trigger, _ = action_exit_scenario(owned_slot, "guest_exit")
    setter = Mock(side_effect=(lambda w, h: trigger()) if exit_during_geometry else None)
    raw = SimpleNamespace(set_guest_geometry=setter, click=Mock(), capture=Mock())
    ambient = SimpleNamespace(action=lambda fn: fn(), log_text=Mock(), vnc=Mock())
    snap = _desktop_snapshot()
    driver = UiDriver(ambient, vnc=owner.guarded_client(raw), artifacts_dir=tmp_path,
                      snapshot_transport=SimpleNamespace(snapshot=lambda timeout: snap))
    classify = Mock(wraps=session.classify_lease_refusal)
    monkeypatch.setattr(session, "classify_lease_refusal", classify)
    def dispatch():
        if operation == "snapshot":
            return driver.snapshot(enforce_guards=False)
        return driver.click(10, 20, snapshot=snap)

    if exit_during_geometry:
        with pytest.raises(session.LifecycleLeaseExited) as caught:
            dispatch()
        classify.assert_called_once_with(owner, caught.value)
        bundle, = tmp_path.rglob("bundle.json")
        metadata = json.loads(bundle.read_text())
        assert (metadata["step"], metadata["verdict_class"]) == (operation, "FAIL")
        assert metadata["lease"]["emu_pid"] == owner.guard.identity.emulator_pid
        assert {p.name for p in bundle.parent.iterdir()} == {"bundle.json", "lease.json"}
        raw.click.assert_not_called()
        raw.capture.assert_not_called()
        ambient.vnc.capture.assert_not_called()
        ambient.log_text.assert_not_called()
    else:
        assert dispatch() == (snap if operation == "snapshot" else (10, 20))
        if operation == "click":
            raw.click.assert_called_once_with(10, 20, settle=0.2)
        classify.assert_not_called()
        assert not list(tmp_path.rglob("bundle.json"))
    setter.assert_called_once_with(640, 480)


@pytest.mark.parametrize("exited", [True, False])
def test_region_without_snapshot_uses_bound_geometry(owned_slot, tmp_path, monkeypatch, exited):
    from test_driver import _FakeVnc

    owner = _started(owned_slot)[0]
    raw = _FakeVnc(canvas_size=(200, 200))
    raw.set_guest_geometry(100, 100)
    ambient = SimpleNamespace(vnc=Mock(), log_text=Mock())
    driver = UiDriver(ambient, vnc=owner.guarded_client(raw), artifacts_dir=tmp_path)
    classify = Mock(wraps=session.classify_lease_refusal)
    monkeypatch.setattr(session, "classify_lease_refusal", classify)
    if exited:
        trigger, _ = action_exit_scenario(owned_slot, "guest_exit")
        trigger()
        with pytest.raises(session.LifecycleLeaseExited) as caught:
            driver.capture_region((0, 0, 100, 100))
        classify.assert_called_once_with(owner, caught.value)
        bundle, = tmp_path.rglob("bundle.json")
        metadata = json.loads(bundle.read_text())
        assert (metadata["step"], metadata["verdict_class"]) == ("capture_region", "FAIL")
        assert metadata["lease"]["emu_pid"] == owner.guard.identity.emulator_pid
        assert {p.name for p in bundle.parent.iterdir()} == {"bundle.json", "lease.json"}
        assert not raw.events
        ambient.vnc.capture.assert_not_called()
        ambient.log_text.assert_not_called()
    else:
        assert driver.capture_region((0, 0, 100, 100)).size == (200, 200)
        classify.assert_not_called()
        assert not list(tmp_path.rglob("bundle.json"))


@pytest.mark.parametrize("operation", ["click", "key", "capture_screen"])
@pytest.mark.parametrize("already_bound", [False, True])
def test_first_vnc_operation_refusal(owned_slot, tmp_path, monkeypatch, operation, already_bound):
    owner = _started(owned_slot)[0]
    guest = session.GuestSession(tmp_path / "media", tmp_path / "ui")
    trigger, _ = action_exit_scenario(owned_slot, "guest_exit")
    if already_bound:
        guest._runner = Mock(spec=session.SlotRunner)
        raw = SimpleNamespace(click=lambda *args, **kwargs: trigger(), key=lambda name: trigger(),
                              capture=lambda path: trigger(), joined_capture_enabled=False)
        client = owner.guarded_client(raw)
    else:
        guest._runner = owner
        client = None
    attach = Mock(side_effect=lambda: owner.action(trigger))
    monkeypatch.setattr(guest, "attach_vnc", attach)
    monkeypatch.setattr(guest, "attach_console", attach)
    driver = UiDriver(guest, vnc=client, artifacts_dir=tmp_path)
    classify = Mock(wraps=session.classify_lease_refusal)
    monkeypatch.setattr(session, "classify_lease_refusal", classify)
    path = tmp_path / "screen.png"
    with pytest.raises(session.LifecycleLeaseExited) as caught:
        if operation == "capture_screen":
            driver.capture_screen(path)
        elif operation == "click":
            driver.click(10, 20)
        else:
            driver.key("enter")
    assert attach.call_count == (0 if already_bound else 1)
    classify.assert_called_once_with(owner, caught.value)
    bundle, = tmp_path.rglob("bundle.json")
    metadata = json.loads(bundle.read_text())
    assert (metadata["step"], metadata["verdict_class"]) == (operation, "FAIL")
    assert metadata["lease"]["emu_pid"] == owner.guard.identity.emulator_pid
    assert {p.name for p in bundle.parent.iterdir()} == {"bundle.json", "lease.json"}
    assert not path.exists()
