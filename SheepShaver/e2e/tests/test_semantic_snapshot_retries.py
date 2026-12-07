from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from sse2e import guards, hilite, uidump, waits
from sse2e.session import LifecycleLeaseExited


class Clock:
    now = 0.0

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def test_open_step_recovers_on_selected_surface(monkeypatch):
    clock = Clock()
    monkeypatch.setattr(hilite, "time", clock)
    front = SimpleNamespace(title="Target", visible=True, suspect=False)
    snap = Mock()
    snap.front_window.return_value = front
    run = Mock()
    run.snapshot.side_effect = [uidump.SnapshotUnavailable("busy"), snap]
    hilite.Run.open_step(run, "Target", "Desktop", timeout=0.6)
    assert run.snapshot.call_args.kwargs["timeout"] == pytest.approx(0.1)
    run.log.assert_called_once_with("opened", name="Target")


@pytest.mark.parametrize("error", [
    LifecycleLeaseExited("guest exited"),
    guards.GuardTrippedError([guards.GuardFinding("test", "fatal", "FAIL", "exit", "exited")]),
])
def test_open_step_propagates_terminal_read(monkeypatch, error):
    monkeypatch.setattr(hilite, "time", Clock())
    run = Mock()
    run.snapshot.side_effect = error
    with pytest.raises(type(error)) as caught:
        hilite.Run.open_step(run, "Target", "Desktop")
    assert caught.value is error
    run.snapshot.assert_called_once()


def test_wait_keeps_refusal_and_last_timeout():
    clock = Clock()
    read = Mock(side_effect=[uidump.SnapshotUnavailable("guest refused"), TimeoutError("late")])
    with pytest.raises(waits.WaitTimeoutError) as caught:
        waits.wait_for_snapshot(read, bool, timeout=0.26, poll=0.25,
                                clock=clock.monotonic, sleep=clock.sleep)
    assert "guest refused" in str(caught.value) and "late" in str(caught.value)
    assert read.call_args.kwargs["timeout"] == pytest.approx(0.01)
    assert clock.now == 0.26


def test_close_to_desktop_retries_delegated_wait():
    from test_finder import FakeClock, FakeDriver, _desktop_win, _snap
    from sse2e import finder

    clock = FakeClock()
    desktop = _snap([_desktop_win()])
    driver = FakeDriver([], clock=clock)
    driver.wait_for = Mock(side_effect=[uidump.SnapshotUnavailable("busy"), desktop])
    result = finder.close_to_desktop(driver, timeout=1, poll=0.25, clock=clock, sleep=clock.sleep)
    assert result is desktop
    assert driver.wait_for.call_args.kwargs["timeout"] == 0.75


def test_special_menu_keeps_refusal_and_silence(monkeypatch):
    clock = Clock()
    monkeypatch.setattr(hilite, "time", clock)
    silent = TimeoutError("silent")
    run = Mock()
    run.snapshot.side_effect = [uidump.SnapshotUnavailable("guest-read-refused"), silent]
    with pytest.raises(hilite.GuestFailure, match="silent.*guest-read-refused") as caught:
        hilite.Run.special_y(run, ("Restart",), timeout=1)
    assert caught.value.__cause__ is silent
    assert clock.now == 1


def test_desktop_wait_keeps_refusal_and_silence():
    from test_finder import FakeClock, FakeDriver
    from sse2e import finder

    clock = FakeClock()
    driver = FakeDriver([], clock=clock)
    silent = TimeoutError("silent")
    driver.wait_for = Mock(side_effect=[uidump.SnapshotUnavailable("guest-read-refused"), silent])
    with pytest.raises(waits.WaitTimeoutError, match="silent.*guest-read-refused") as caught:
        finder.close_to_desktop(driver, timeout=1, clock=clock, sleep=clock.sleep)
    assert caught.value.__cause__ is silent
    assert driver.wait_for.call_count == 2


@pytest.mark.parametrize("budget, opens", [(0.1, False), (1.0, False), (3.0, True)])
def test_nested_finder_open_input_budget(monkeypatch, budget, opens):
    from test_hilite_persistence import _finder

    clock = Clock()
    monkeypatch.setattr(hilite, "time", clock)
    monkeypatch.setattr(uidump, "time", clock)
    monkeypatch.setitem(hilite._HOOKS, "finder_authenticated", lambda snap: True)
    run = Mock()
    desktop = _finder("Desktop", "desktop")
    target = _finder("Vol")
    run.snapshot.side_effect = lambda **kw: target if run.vnc.key.called else desktop
    read = Mock(return_value=target)
    monkeypatch.setattr(uidump, "snapshot", read)
    if opens:
        hilite.Run.open_step(run, "Vol", "Desktop", timeout=budget)
        run.vnc.key.assert_called_once_with("super-o")
        read.assert_called_once_with(run.ui, timeout=pytest.approx(budget - 2.18))
    else:
        with pytest.raises(hilite.GuestFailure, match="deadline"):
            hilite.Run.open_step(run, "Vol", "Desktop", timeout=budget)
        run.vnc.key.assert_not_called()
        read.assert_not_called()
        assert clock.now == budget


def test_nested_finder_open_bounds_final_diagnostic_read(monkeypatch):
    from test_hilite_persistence import _finder

    clock = Clock()
    monkeypatch.setattr(hilite, "time", clock)
    monkeypatch.setattr(uidump, "time", clock)
    monkeypatch.setitem(hilite._HOOKS, "finder_authenticated", lambda snap: True)
    run = Mock()
    run.snapshot.return_value = _finder("Desktop", "desktop")
    budgets = []

    def silent(surface, *, timeout):
        assert surface is run.ui
        budgets.append(timeout)
        clock.sleep(0.1 if len(budgets) == 1 else timeout)
        raise TimeoutError("silent")

    monkeypatch.setattr(uidump, "snapshot", silent)
    with pytest.raises(hilite.GuestFailure, match="silent"):
        hilite.Run.open_step(run, "Vol", "Desktop", timeout=3.0)
    assert budgets == pytest.approx([0.82, 0.72])
    run.vnc.key.assert_called_once_with("super-o")
    assert clock.now == 3.0


@pytest.mark.parametrize("budget, expected_keys", [
    (0.01, []),
    (2.09, ["shift-v"]),
    (2.11, ["shift-v", "super-o"]),
])
def test_open_step_checks_budget_after_custody_verification(monkeypatch, budget, expected_keys):
    from sse2e.nvram_lane import GuardedVnc
    from sse2e.session import LifecycleLeaseGuard
    from sse2e.vnc import Vnc
    from test_hilite_persistence import _finder

    clock = Clock()
    monkeypatch.setattr(hilite, "time", clock)
    monkeypatch.setattr(uidump, "time", clock)
    monkeypatch.setitem(hilite._HOOKS, "finder_authenticated", lambda snap: True)
    events = []
    guard = object.__new__(LifecycleLeaseGuard)

    def verify(**kwargs):
        if not kwargs:
            clock.sleep(0.02)
        events.append("verify")

    monkeypatch.setattr(guard, "verify", verify)
    pressed = []
    wire = object.__new__(Vnc)

    def press(key):
        events.append(key)
        pressed.append((key, clock.now))

    wire._client = SimpleNamespace(keyPress=press)
    run = Mock()
    run.vnc = GuardedVnc(wire, guard)
    desktop, target = _finder("Desktop", "desktop"), _finder("V")
    run.snapshot.side_effect = lambda **kw: target if "super-o" in events else desktop
    monkeypatch.setattr(uidump, "snapshot", lambda *args, **kwargs: target)

    if "super-o" in expected_keys:
        hilite.Run.open_step(run, "V", "Desktop", timeout=budget)
        assert events == ["verify", "shift-v", "verify", "verify", "super-o", "verify"]
        assert pressed[-1][1] == pytest.approx(2.1)
    else:
        with pytest.raises(hilite.GuestFailure, match="deadline"):
            hilite.Run.open_step(run, "V", "Desktop", timeout=budget)
        assert events[-1] == "verify"
    assert [key for key, _ in pressed] == expected_keys
    assert all(instant < budget for _, instant in pressed)
