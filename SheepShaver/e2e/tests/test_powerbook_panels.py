"""Offline replay of the PowerBook panel handoff, including the Trash/Web failure."""
from types import SimpleNamespace

import pytest

import run_powerbook_battery_check as power
from test_finder import _owner, _snap, _win


def frame(title, owner="Finder", ptr="0x1000", ticks=1, **kwargs):
    return _snap([_win(title, ptr=ptr)], owner=_owner(owner), ticks=ticks, **kwargs)


@pytest.mark.parametrize("snap", [
    frame("Web"), frame("Trash"), frame("Control Panels", "Control Strip Extension"),
    frame("Control Panels", "SimpleText"), frame("Control Panels", ptr="0x2000"),
    frame("Control Panels", modal=True), frame("Control Panels", front_dialog_record=True),
])
def test_control_panels_close_requires_original_finder_window(snap):
    assert not power._owned_window(snap, "Finder", "Control Panels", "0x1000")


def test_panel_handoff_reuses_system_folder(monkeypatch, tmp_path):
    events = []
    panels = frame("Control Panels")
    energy = frame("Energy Saver", "Energy Saver")
    asp = frame("Apple System Profiler", "Apple System Profiler")
    frames = iter([energy, frame("Energy Saver", "Energy Saver", ticks=2),
                   panels, frame("System Folder"), asp, asp,
                   frame("Apple System Profiler", "Apple System Profiler", ticks=2)])

    def wait(predicate, **kwargs):
        snap = next(frames)
        assert predicate(snap), kwargs["step"]
        return snap

    def open_path(ui, path, **kwargs):
        events.append(path)
        return panels

    def open_folder(ui, title, *, parent_title, **kwargs):
        events.append((parent_title, title))
        return frame(title, ptr="0x2000")

    def dispatch(ui, name, *, parent_ptr, **kwargs):
        events.append((name, parent_ptr))

    monkeypatch.setattr(power.finder, "open_path", open_path)
    monkeypatch.setattr(power.finder, "open_folder", open_folder)
    monkeypatch.setattr(power.finder, "dispatch_open", dispatch)
    monkeypatch.setattr(power.time, "sleep", lambda delay: None)
    ui = SimpleNamespace(wait_for=wait, key=events.append,
                         vnc=SimpleNamespace(capture=lambda path: None))
    power._inspect_panels(ui, tmp_path, "untitled")
    assert events == [
        ("untitled", "System Folder", "Control Panels"), ("Energy Saver", "0x1000"),
        "super-w", "super-w", ("System Folder", "Apple Menu Items"),
        ("Apple System Profiler", "0x2000"), "super-q",
    ]


def test_owner_change_during_capture_sends_no_close(tmp_path):
    frames = iter([frame("Energy Saver", "Energy Saver"),
                   frame("Energy Saver", "Control Strip Extension", ticks=2)])

    def wait(predicate, **kwargs):
        snap = next(frames)
        if not predicate(snap):
            raise TimeoutError(kwargs["step"])
        return snap

    ui = SimpleNamespace(wait_for=wait, key=lambda *_: pytest.fail("unexpected close"),
                         vnc=SimpleNamespace(capture=lambda path: None))
    with pytest.raises(TimeoutError, match="before close"):
        power._capture_panel(ui, "Energy Saver", tmp_path / "panel.png", timeout=1, key="super-w")


def test_restart_requires_new_reset_then_ready():
    reset = "[PMU] authentic guest RESET acknowledged\n"
    ready = "[READY] desktop settled\n"
    old = ready + reset + ready
    assert power._reset_cursor(old, len(old)) is None
    log = old + ready + reset
    after = power._reset_cursor(log, len(old))
    assert after == len(log.rstrip())
    stopped = SimpleNamespace(log_text=lambda: log, wait=lambda timeout: 0)
    with pytest.raises(RuntimeError, match="exited"):
        power._wait_for_ready_count(stopped, 1, since=after)
    log += ready
    power._wait_for_ready_count(stopped, 1, since=after)


def test_shutdown_targets_only_the_leased_emulator(monkeypatch):
    signals = []
    monkeypatch.setattr(power.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    guard = SimpleNamespace(identity=SimpleNamespace(emulator_pid=123), invocation_pid=456)

    def refuse(callback, *, allow_clean_exit):
        raise RuntimeError("lease expired")

    guard.action = refuse
    with pytest.raises(RuntimeError, match="lease expired"):
        power._shutdown(guard)
    assert signals == []

    def authorize(callback, *, allow_clean_exit):
        assert allow_clean_exit
        callback()

    guard.action = authorize
    power._shutdown(guard)
    assert signals == [(123, power.signal.SIGUSR1)]
