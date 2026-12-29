"""A Finder snapshot or a previous APP line cannot prove the one-shot ran."""
from types import SimpleNamespace

import pytest

import run_display_mode_matrix as lane
import run_qd_dispatch_probe as dispatch_probe


@pytest.mark.parametrize("app", ["ModeQualProbe", "NqdDispatchProbe", "DisplayNodeProbe"])
@pytest.mark.parametrize("delivered", [False, True])
def test_oneshot_launch_requires_fresh_log_after_dispatch(monkeypatch, delivered, app):
    marker = f"[APP] frontApp='{app}'\n"
    lines = [marker]
    guest = SimpleNamespace(log_text=lambda: "".join(lines), verify=lambda **kw: None)
    waits = []
    driver = SimpleNamespace(wait_for=lambda predicate, **kw: waits.append(predicate))

    def dispatch(target, name, *, parent_title, cursor, **kw):
        assert target is driver and name == app and parent_title == "TestOut"
        lines.append(marker)  # Simulate activity during type-to-select.
        offset = cursor()
        if delivered:
            lines.append(marker)
        return offset

    now = [0.0]
    module = lane if app == "ModeQualProbe" else dispatch_probe
    monkeypatch.setattr(module, "time", SimpleNamespace(
        monotonic=lambda: now[0], sleep=lambda dt: now.__setitem__(0, now[0] + dt),
    ))
    monkeypatch.setattr(lane.finder, "open_path", lambda *a, **kw: None)
    monkeypatch.setattr(lane.finder, "dispatch_open", dispatch)

    def launch():
        if module is lane:
            return lane.launch_probe_interactive(guest, driver, expect_oneshot_exit=True)
        return dispatch_probe.launch_app_from_testout(guest, driver, app)

    if delivered:
        result = launch()
        if module is lane:
            assert result["log_offset"] == 2 * len(marker)
        assert waits == [lane.finder.is_finder_owner]
    else:
        with pytest.raises(RuntimeError, match=app):
            launch()
        assert not waits


def test_dispatch_helpers_resolve_from_standalone_checkout():
    assert dispatch_probe.BUILD_IDENTITY.is_file()
    assert dispatch_probe.SS_FASTPATH.is_file()


def test_restart_leg_drives_the_new_boot_with_a_new_console(monkeypatch, tmp_path):
    """The console refuses a client bound to the boot before the Restart."""
    guest = SimpleNamespace(
        _epoch_offset=0, log_text=lambda: "",
        await_same_pid_restart=lambda **kw: events.append("restarted")
        or SimpleNamespace(emu_pid=7, end_offset=9),
        reconnect_console=lambda: events.append("reconnected") or "new-console",
    )
    old, new = SimpleNamespace(), SimpleNamespace()
    events, used = [], []

    def make_driver(target, console, artifacts_dir):
        assert (target, console, artifacts_dir) == (guest, "new-console", tmp_path)
        return new

    def record(driver):
        used.append((driver, "restarted" in events))
        return {"step": 1}

    monkeypatch.setattr(lane, "make_driver", make_driver)
    monkeypatch.setattr(lane, "_has_reset_ack", lambda text: True)
    monkeypatch.setattr(lane, "launch_probe_interactive", lambda g, d, **kw: record(d))
    monkeypatch.setattr(lane, "send_mq_key_and_wait", lambda g, d, *a, **kw: record(d))
    monkeypatch.setattr(lane, "capture_and_verify_pattern_png", lambda d, *a: record(d))
    monkeypatch.setattr(lane, "verify_cursor_and_four_corner_hits", lambda g, d, *a: record(d))
    monkeypatch.setattr(lane, "quit_probe_to_finder", lambda g, d: record(d))
    monkeypatch.setattr(lane, "accept_resize_to", lambda *a: {"terminal": {"modeGeneration": 1}})
    monkeypatch.setattr(lane, "rpc_display_resize", lambda *a: {"modeGeneration": 2})

    lane._workload_finder_restart(guest, old, None, tmp_path, {"emu_pid": 7})

    assert events == ["restarted", "reconnected"]
    assert len(used) == 10
    assert all(driver is (new if restarted else old) for driver, restarted in used)
