"""Diagnostic reads never replace live dispatch guards or outcome checks."""
from contextlib import nullcontext
from types import SimpleNamespace
import time

import pytest

from sse2e import finder, finder_memory, finder_shadow, rpc, session
from test_finder import FakeClock, FakeDriver, _owner, _snap, _win


def frame(ticks=1, title="TestOut", **kwargs):
    snap = _snap([_win(title, ptr="0x00111222")], ticks=ticks, **kwargs)
    snap.raw["sysVersion"] = "9.2.2"
    return snap


@pytest.fixture
def guest(monkeypatch):
    client = SimpleNamespace(peer_pid=lambda: 456)
    monkeypatch.setattr(rpc, "socket_path_from_log", lambda _: "local")
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *a, **k: nullcontext(client))
    return SimpleNamespace(profile="newworld-native-product-v0228", epoch=0,
                           runner=SimpleNamespace(action_with_log=lambda f: f("")),
                           lease_identity=SimpleNamespace(emulator_pid=456))


def observation(guest, snap):
    return finder_shadow.observe(guest, snap, deadline=time.monotonic() + 1)


@pytest.mark.parametrize("snap", [frame(title="Desktop"), frame(owner=_owner("Other")),
                                  frame(modal=True), frame(front_dialog_record=True)])
def test_wrong_context_never_connects(guest, snap):
    guest.runner.action_with_log = lambda _: pytest.fail("unexpected read")
    assert observation(guest, snap).status == "unsupported-context"


def test_invalid_peer_and_epoch_fail_closed(guest, monkeypatch):
    guest.lease_identity.emulator_pid = 457
    with pytest.raises(session.LifecycleLeaseError):
        observation(guest, frame())
    guest.lease_identity.emulator_pid = 456
    shadow = finder_shadow.FinderShadow(guest)
    with pytest.raises(session.LifecycleLeaseError):
        shadow.sample(object(), frame(), "App", remaining=1)
    guest.epoch += 1
    with pytest.raises(session.LifecycleLeaseError):
        shadow.sample(guest, frame(), "App", remaining=1)
    with pytest.raises(session.LifecycleLeaseError):
        shadow.report({})


@pytest.mark.parametrize("error,status", [
    (finder_memory.SelectionUnknown("secret"), "unrecognized-layout"),
    (rpc.RpcTimeoutError("secret"), "timeout"),
    (rpc.RpcRefusalError("secret"), "unavailable"),
])
def test_failure_never_reports_empty(guest, monkeypatch, error, status):
    def fail(*args, **kwargs):
        raise error
    monkeypatch.setattr(finder_memory, "read_selection", fail)
    result = observation(guest, frame()).summary("secret")
    assert result["status"] == status
    assert "secret" not in str(result) and "selected" not in result and "exact_name" not in result


@pytest.mark.parametrize("names,expected", [([], False), (["Other"], False),
                                            (["App", "Other"], False), (["App"], True)])
def test_summary_redacts_names_and_ids(guest, monkeypatch, names, expected):
    value = finder_memory.Selection(100, tuple(
        finder_memory.Item(name, index + 16, True) for index, name in enumerate(names)))
    monkeypatch.setattr(finder_memory, "read_selection", lambda *args, **kwargs: value)
    result = observation(guest, frame()).summary("App")
    assert result["exact_name"] is expected
    assert set(result) == {"source", "elapsed_ms", "status", "items", "selected", "exact_name"}


def test_shadow_cannot_hide_focus_loss(guest, monkeypatch):
    driver = FakeDriver([frame(), frame(2), frame(3, title="Other")], clock=FakeClock(), session=guest)
    shadow = finder_shadow.FinderShadow(guest)
    monkeypatch.setattr(shadow, "sample", lambda *a, **k: {"exact_name": True})
    with pytest.raises(finder.FinderOpenError, match="changed focus"):
        finder.dispatch_open(driver, "App", parent_title="TestOut", shadow=shadow, select_settle=0)
    assert ("key", "super-o") not in driver.vnc.events


def test_unavailable_keeps_original_guarded_action_and_fresh_cursor(guest, monkeypatch):
    driver = FakeDriver([frame(), frame(2), frame(3)], clock=FakeClock(), session=guest)
    shadow = finder_shadow.FinderShadow(guest)
    monkeypatch.setattr(shadow, "sample", lambda *a, **k: {"status": "unavailable"})
    cursor = finder.dispatch_open(driver, "App", parent_title="TestOut", shadow=shadow,
                                  select_settle=0, cursor=lambda: driver._snaps[0].raw["ticks"])
    assert cursor == 3
    assert driver.vnc.events.count(("key", "super-o")) == 1


def test_peer_credential_errors_are_not_a_fallback(guest, monkeypatch):
    def no_credentials():
        raise rpc.RpcError("peer UID mismatch")
    client = SimpleNamespace(peer_pid=no_credentials)
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *a, **k: nullcontext(client))
    with pytest.raises(session.LifecycleLeaseError, match="Unverified"):
        observation(guest, frame())


def test_direct_session_is_its_own_owner(guest, monkeypatch):
    driver = FakeDriver([frame(), frame(2), frame(3)], clock=FakeClock())
    guest.snapshot, guest.vnc = driver.snapshot, driver.vnc
    monkeypatch.setattr(finder_shadow, "observe", lambda *a, **k:
                        finder_shadow.Observation("unavailable", None, 1.0))
    finder.dispatch_open(guest, "App", parent_title="TestOut",
                         shadow=finder_shadow.FinderShadow(guest), select_settle=0)
    assert driver.vnc.events.count(("key", "super-o")) == 1


@pytest.mark.parametrize("detail,reason", [
    ("unsupported array size", "size"), ("record changed", "unstable"),
    ("unknown filename", "structure"),
])
def test_failure_reason_is_a_fixed_category(guest, monkeypatch, detail, reason):
    def fail(*args, **kwargs):
        raise finder_memory.SelectionUnknown(detail)
    monkeypatch.setattr(finder_memory, "read_selection", fail)
    result = observation(guest, frame()).summary("App")
    assert result["reason"] == reason
    assert detail not in str(result) and "selected" not in result


@pytest.mark.parametrize("prefix,expected", [("", True), ("guest: ", False)])
def test_vm_declined_uses_host_decision(guest, monkeypatch, prefix, expected):
    def decode(read, ptr, *, vm_declined):
        assert vm_declined is expected
        raise finder_memory.SelectionUnknown("unsupported array size")
    guest.runner.action_with_log = lambda f: f(prefix + "[VM-STATE] decision=declined disk-asked-for-VM (#1897)\n")
    monkeypatch.setattr(finder_memory, "read_selection", decode)
    assert observation(guest, frame()).reason == "size"
