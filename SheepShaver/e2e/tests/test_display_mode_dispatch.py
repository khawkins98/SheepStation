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
