"""Diagnostic reads never replace live dispatch guards or outcome checks."""
from contextlib import nullcontext
from types import SimpleNamespace
import json
import time

import pytest

from sse2e import finder, finder_memory, finder_shadow, rpc, session
from test_finder import FakeClock, FakeDriver, FakeVnc, _owner, _snap, _win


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
    client = SimpleNamespace(peer_pid=lambda: 456, require_diagnostic_memory=lambda **k: None)
    monkeypatch.setattr(rpc, "socket_path_from_log", lambda _: "local")
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *a, **k: nullcontext(client))
    guest = SimpleNamespace(profile="newworld-native-product-v0228", epoch=0,
                           verify_snapshot_owner=lambda: None, _epoch_offset=0, runner=SimpleNamespace(action_with_log=lambda f: f(ON)),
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


@pytest.fixture(autouse=True)
def clean_observation_policy(monkeypatch):
    for name in ("NS_E2E_TREATMENT_ENV", session.REQUIRE_HEARTBEAT_QUIET_ENV, "NS_E2E_FINDER_SHADOW"):
        monkeypatch.delenv(name, raising=False)


def owned_session(tmp_path, **options):
    guest = session.GuestSession(tmp_path / "private.dsk", tmp_path / "ui",
                                 foreground_qualified=True, profile="newworld-native-product-v0228",
                                 **options)
    identity = SimpleNamespace(to_dict=lambda: {"rundir": str(tmp_path), "emu_pid": 456})
    guest.dump_dir.mkdir(parents=True, exist_ok=True)
    (guest.dump_dir / "slot-identity.json").write_text(json.dumps(identity.to_dict()))
    guest._runner = SimpleNamespace(guard=SimpleNamespace(identity=identity), log_text=lambda: "",
                                    action=lambda fn: fn())
    guest._console_client = session.LeaseBoundClient(guest.runner, FakeVnc())
    return guest


def test_default_for_driver_and_direct_guest(tmp_path, monkeypatch):
    from sse2e.driver import UiDriver
    guest = owned_session(tmp_path)
    driver = UiDriver(session=guest, console=guest.console, snapshot_transport=guest.snapshot_transport)
    for ctx in (finder._resolve_context(driver),
                finder._resolve_context(guest, vnc=guest.console),
                finder._resolve_context(guest, vnc=guest.console, session=guest.runner,
                                        snapshot_fn=guest.snapshot)):
        assert finder._default_shadow(ctx, frame()).guest is guest
        assert finder._default_shadow(ctx, frame(title="Desktop")) is None
        assert finder._default_shadow(ctx, frame(owner=_owner("Other"))) is None


@pytest.mark.parametrize("setting,options", [
    ("0", {}), ("off", {}), ("invalid", {}), ("1", {"finder_shadow": False}),
    ("1", {"measured": True}), ("1", {"extra_env": {"NS_OPENGL_SPIKE_TIMINGS": "1"}}),
])
def test_opt_out_does_not_add_a_snapshot(tmp_path, monkeypatch, setting, options):
    monkeypatch.setenv("NS_E2E_FINDER_SHADOW", setting)
    guest = owned_session(tmp_path, **options)
    frames = iter([frame(), frame(2)])
    guest.snapshot = lambda **kwargs: next(frames)
    assert not guest.finder_shadow
    finder.dispatch_open(guest, "App", parent_title="TestOut", vnc=guest.console, select_settle=0)
    assert guest.console.client.events.count(("key", "super-o")) == 1


@pytest.mark.parametrize("foreign", ["snapshot", "session", "transport", "input", "guest-transport"])
def test_no_auto_probe_with_mixed_ownership(tmp_path, monkeypatch, foreign):
    from sse2e.driver import UiDriver
    guest = owned_session(tmp_path)
    other = owned_session(tmp_path / "other")
    driver = UiDriver(session=guest, console=other.console if foreign == "input" else guest.console,
                      snapshot_transport=other.snapshot_transport if foreign == "transport"
                      else guest.snapshot_transport)
    if foreign == "guest-transport":
        guest.snapshot_transport = other.snapshot_transport
    ctx = finder._resolve_context(driver, session=other if foreign == "session" else guest,
                                  snapshot_fn=other.snapshot if foreign == "snapshot" else None)
    assert finder._default_shadow(ctx, frame()) is None


def test_unavailable_capability_never_sends_guest_address(guest, monkeypatch):
    def refused(**kwargs):
        raise rpc.RpcRefusalError("private reason")
    client = SimpleNamespace(peer_pid=lambda: 456, require_diagnostic_memory=refused)
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *a, **k: nullcontext(client))
    monkeypatch.setattr(finder_memory, "read_selection", lambda *a, **k: pytest.fail("unexpected read"))
    result = observation(guest, frame()).summary("App")
    assert result["reason"] == "capability-unavailable" and "selected" not in result
    assert guest.finder_memory_unavailable is guest.lease_identity


def test_shadow_cannot_survive_new_lease_at_same_epoch(guest):
    shadow = finder_shadow.FinderShadow(guest)
    guest.lease_identity = SimpleNamespace(emulator_pid=789)
    with pytest.raises(session.LifecycleLeaseError):
        shadow.sample(guest, frame(), "App", remaining=1)
    with pytest.raises(session.LifecycleLeaseError):
        shadow.report({})


def test_default_dispatch_records_one_redacted_sample(tmp_path, monkeypatch, capsys):
    guest = owned_session(tmp_path)
    frames = iter([frame(), frame(2), frame(3)])
    guest.snapshot = lambda **kwargs: next(frames)
    calls = []

    def observe(owner, snap, **kwargs):
        calls.append((owner, snap.nonce))
        return finder_shadow.Observation("unavailable", None, 1)
    monkeypatch.setattr(finder_shadow, "observe", observe)
    finder.dispatch_open(guest, "Secret", parent_title="TestOut", vnc=guest.console, select_settle=0)
    assert calls == [(guest, "n2")]
    assert guest.console.client.events.count(("key", "super-o")) == 1
    output = capsys.readouterr()
    assert not output.out and "FINDER-SHADOW" in output.err and "Secret" not in output.err


def test_post_read_blank_utility_requires_original_focus(guest, monkeypatch):
    utility = _snap([_win("", bounds=(0, 0, 0, 0))], ticks=3,
                    owner=_owner("Control Strip Extension"))
    shadow = finder_shadow.FinderShadow(guest)
    monkeypatch.setattr(shadow, "sample", lambda *a, **k: {"status": "unavailable"})
    for title in ("TestOut", "Other"):
        driver = FakeDriver([frame(), frame(2), utility, frame(4, title)], clock=FakeClock(),
                            session=guest)
        if title == "Other":
            with pytest.raises(finder.FinderOpenError, match="changed focus"):
                finder.dispatch_open(driver, "App", parent_title="TestOut", shadow=shadow, select_settle=0)
            assert ("key", "super-o") not in driver.vnc.events
        else:
            finder.dispatch_open(driver, "App", parent_title="TestOut", shadow=shadow, select_settle=0)
            assert driver.vnc.events.count(("key", "super-o")) == 1


def test_reused_snapshot_directory_refuses_before_read_and_report(tmp_path, monkeypatch):
    guest = owned_session(tmp_path)
    shadow = finder_shadow.FinderShadow(guest)
    (guest.dump_dir / "slot-identity.json").write_text('{"emu_pid": 999}')
    monkeypatch.setattr(finder_shadow, "observe", lambda *a, **k: pytest.fail("cross-slot read"))
    with pytest.raises(session.LifecycleLeaseError, match="Snapshot owner"):
        shadow.sample(guest, frame(), "App", remaining=1)
    with pytest.raises(session.LifecycleLeaseError, match="Snapshot owner"):
        shadow.report({})


@pytest.mark.parametrize("name", ["NS_E2E_TREATMENT_ENV", session.REQUIRE_HEARTBEAT_QUIET_ENV])
def test_comparison_arm_cannot_force_observation(tmp_path, monkeypatch, name):
    monkeypatch.setenv(name, "1")
    assert not owned_session(tmp_path, finder_shadow=True).finder_shadow


@pytest.mark.parametrize("args,enabled", [([], True), (["--finder-shadow"], True),
                                          (["--no-finder-shadow"], False)])
def test_runner_cli_defaults(tmp_path, monkeypatch, args, enabled):
    import sys
    import run_mixedmode_live_922 as mixed
    import run_net_vde_922 as vde

    calls = []
    medium = tmp_path / "fixture"
    medium.touch()
    monkeypatch.setattr(mixed, "run_live", lambda **kw: calls.append(kw["finder_shadow"]))
    assert mixed.main(["--system", str(medium), "--probe-bin", str(medium),
                       "--run-dir", str(tmp_path), *args]) == 0
    monkeypatch.setattr(sys, "argv", ["vde", *args])
    monkeypatch.setattr(vde, "prerequisites", lambda _: "fake")
    monkeypatch.setattr(vde, "run", lambda parsed, _: calls.append(parsed.finder_shadow))
    vde.main()
    assert calls == [enabled, enabled]


def test_dispatch_compares_full_name_but_types_prefix(guest, monkeypatch):
    driver = FakeDriver([frame(), frame(2), frame(3)], clock=FakeClock(), session=guest)
    shadow = finder_shadow.FinderShadow(guest)
    expected = []
    def sample(owner, snap, target, **kwargs):
        expected.append(target)
        return {"exact_name": True}
    monkeypatch.setattr(shadow, "sample", sample)
    finder.dispatch_open(driver, "OtNetRecoveryProbe", selection_name="OtNet",
                         parent_title="TestOut", shadow=shadow, select_settle=0)
    assert expected == ["OtNetRecoveryProbe"]
    assert driver.vnc.events == [("key", "esc"), ("type", "OtNet", 0.06), ("key", "super-o")]


def test_short_action_keeps_original_focus_checks_without_observation(tmp_path, monkeypatch):
    guest = owned_session(tmp_path)
    frames = iter([frame(), frame(2)])
    guest.snapshot = lambda **kwargs: next(frames)
    monkeypatch.setattr(finder_shadow, "observe", lambda *a, **k: pytest.fail("no time for recheck"))
    finder.dispatch_open(guest, "App", parent_title="TestOut", vnc=guest.console,
                         timeout=4, select_settle=0)
    assert guest.console.client.events.count(("key", "super-o")) == 1
