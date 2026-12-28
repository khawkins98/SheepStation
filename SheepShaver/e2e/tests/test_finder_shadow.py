"""Diagnostic reads never replace live dispatch guards or outcome checks."""
from contextlib import nullcontext
from types import SimpleNamespace
import time

import pytest

from sse2e import finder, finder_memory, finder_shadow, rpc, session
from test_finder import FakeClock, FakeDriver, _owner, _snap, _win


ON = ("[VM-STATE] policy=guest-controlled source=default (#1897, #3451)\n"
      "[ARCHITECTURE] architecture=coherent rom=v02.28 vm=on\n"
      "[VM-STATE] state=guest-controlled source=default (#1897)\n"
      "[XLATE] VM-SHADOW DECLINED\n")
OFF = ("[VM-STATE] policy=hybrid source=default (#1897, #3451)\n"
       "[ARCHITECTURE] architecture=coherent rom=v02.28 vm=off\n"
       "[NW-TRAMP] NKSystemInfo@68ff4000: PhysMem=10000000 Bank0=[00000000..+0fa23000)\n"
       "[VM-STATE] state=hybrid source=default (#1897)\n")
DECLINE = "[VM-STATE] decision=declined disk-asked-for-VM (#1897)\n"


def frame(ticks=1, title="TestOut", **kwargs):
    snap = _snap([_win(title, ptr="0x00111222")], ticks=ticks, **kwargs)
    snap.raw["sysVersion"] = "9.2.2"
    return snap


@pytest.fixture
def guest(monkeypatch):
    client = SimpleNamespace(peer_pid=lambda: 456)
    monkeypatch.setattr(rpc, "socket_path_from_log", lambda _: "local")
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *a, **k: nullcontext(client))
    guest = SimpleNamespace(profile="newworld-native-product-v0228", epoch=0,
                           _epoch_offset=0, runner=SimpleNamespace(action_with_log=lambda f: f(ON)),
                           lease_identity=SimpleNamespace(emulator_pid=456))
    guest.action_with_epoch_log = session.GuestSession.action_with_epoch_log.__get__(guest)
    return guest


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


@pytest.mark.parametrize("log,expected", [(OFF + DECLINE, True), (ON, False)])
def test_vm_arena_uses_host_decision(guest, monkeypatch, log, expected):
    def decode(read, ptr, *, vm_declined):
        assert vm_declined is expected
        raise finder_memory.SelectionUnknown("unsupported array size")
    guest.runner.action_with_log = lambda f: f(log)
    monkeypatch.setattr(finder_memory, "read_selection", decode)
    assert observation(guest, frame()).reason == "size"


@pytest.mark.parametrize("log", [
    "", OFF, OFF + "guest: " + DECLINE, OFF + DECLINE + ON,
    OFF.replace("10000000", "20000000") + DECLINE, OFF.replace("PhysMem", "missing") + DECLINE,
    ON + DECLINE, ON.replace("vm=on", "vm=off"), ON + "[VM-STATE] state=forced-zero\n",
    ON.split("[XLATE]")[0], OFF + DECLINE + "[XLATE] VM-SHADOW DECLINED\n",
])
def test_unqualified_arm_never_reads(guest, monkeypatch, log):
    guest.runner.action_with_log = lambda f: f(log)
    monkeypatch.setattr(rpc, "socket_path_from_log", lambda _: pytest.fail("unexpected RPC"))
    assert observation(guest, frame()).reason == "vm-policy"


def test_restart_cannot_inherit_decline(guest):
    prior = OFF + DECLINE
    guest.epoch = 1
    guest._epoch_offset = len(prior)
    guest.runner.action_with_log = lambda f: f(prior + "[VM-STATE] state=hybrid\n")
    assert observation(guest, frame()).reason == "vm-policy"
    guest.runner.action_with_log = lambda f: f("")
    with pytest.raises(session.LifecycleLeaseError, match="boundary"):
        observation(guest, frame())


@pytest.mark.parametrize("marker", [session.CUDA_UNWIND_MARKER, session.PMU_UNWIND_MARKER])
def test_reset_in_progress_and_stale_vm_start(guest, marker):
    previous = ON + marker
    current = "\n[VM-STATE] state=guest-controlled source=default (#1897)\n"
    guest.runner.action_with_log = lambda f: f(previous)
    assert observation(guest, frame()).reason == "vm-policy"
    guest._epoch_offset = len(previous)
    guest.epoch = 1
    guest.runner.action_with_log = lambda f: f(previous + current)
    assert observation(guest, frame()).reason == "vm-policy"

    def gestalt(log, *, expected_generation):
        assert log == current and expected_generation == 1
        return {"status": "PASS", "fields": {"vm_oserr": 0, "vm_present": 1}}
    assert finder_shadow._vm_declined(previous + current, current, 1, gestalt) is False


@pytest.mark.parametrize("kind", ["floating", ""])
def test_changed_window_class_invalidates_observation(guest, monkeypatch, kind):
    changed = _snap([_win("TestOut", ptr="0x00111222", window_class=kind)], ticks=3)
    driver = FakeDriver([frame(), frame(2), changed], clock=FakeClock(), session=guest)
    shadow = finder_shadow.FinderShadow(guest)
    monkeypatch.setattr(shadow, "sample", lambda *a, **k: {"exact_name": True})
    with pytest.raises(finder.FinderOpenError, match="changed focus"):
        finder.dispatch_open(driver, "App", parent_title="TestOut", shadow=shadow, select_settle=0)
    assert ("key", "super-o") not in driver.vnc.events


def test_explicit_memory_refusal_discards_sample(guest, monkeypatch):
    def fail(*args, **kwargs):
        raise rpc.RpcUnavailableError("sensitive address", method=rpc.METHOD_READ_MEMORY)
    monkeypatch.setattr(finder_memory, "read_selection", fail)
    result = observation(guest, frame()).summary("App")
    assert result["status"] == "unavailable"
    assert result["reason"] == "memory-refused"
    assert "sensitive" not in str(result) and "selected" not in result
