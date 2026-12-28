"""A Finder snapshot or a previous APP line cannot prove the one-shot ran."""
from types import SimpleNamespace

import pytest

import run_display_mode_matrix as lane


@pytest.mark.parametrize("delivered", [False, True])
def test_oneshot_launch_requires_fresh_log_after_dispatch(monkeypatch, delivered):
    marker = "[APP] frontApp='ModeQualProbe'\n"
    lines = [marker]
    guest = SimpleNamespace(log_text=lambda: "".join(lines), verify=lambda **kw: None)
    waits = []
    driver = SimpleNamespace(wait_for=lambda predicate, **kw: waits.append(predicate))

    def dispatch(target, name, *, parent_title, cursor, **kw):
        assert target is driver and name == "ModeQualProbe" and parent_title == "TestOut"
        lines.append(marker)  # Simulate activity during type-to-select.
        offset = cursor()
        if delivered:
            lines.append(marker)
        return offset

    now = [0.0]
    monkeypatch.setattr(lane, "time", SimpleNamespace(
        monotonic=lambda: now[0], sleep=lambda dt: now.__setitem__(0, now[0] + dt),
    ))
    monkeypatch.setattr(lane.finder, "open_path", lambda *a, **kw: None)
    monkeypatch.setattr(lane.finder, "dispatch_open", dispatch)
    if delivered:
        result = lane.launch_probe_interactive(guest, driver, expect_oneshot_exit=True)
        assert result["log_offset"] == 2 * len(marker)
        assert waits == [lane.finder.is_finder_owner]
    else:
        with pytest.raises(RuntimeError, match="ModeQualProbe"):
            lane.launch_probe_interactive(guest, driver, expect_oneshot_exit=True)
        assert not waits
