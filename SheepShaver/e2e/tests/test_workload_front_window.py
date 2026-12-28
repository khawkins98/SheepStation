"""A saved folder must never receive the application's name (#2189)."""
from types import SimpleNamespace

import pytest

from sse2e import scenario


def test_wrong_volume_stops_workload(monkeypatch, tmp_path):
    runner = SimpleNamespace(start=lambda: None, terminate=lambda: None,
                             log_text=lambda: "", is_running=lambda: True)
    monkeypatch.setattr(scenario, "Runner", lambda **kw: runner)
    monkeypatch.setattr(scenario, "_await_boot_ready", lambda *args: True)
    monkeypatch.setattr(scenario, "_await_ready", lambda *args: True)
    monkeypatch.setattr(scenario.time, "sleep", lambda delay: None)
    console = SimpleNamespace(close=lambda: None)
    monkeypatch.setattr(scenario, "attach_runner_console", lambda *a, **k: console)
    monkeypatch.setattr(scenario.finder, "close_to_desktop", lambda ui: None)

    def wrong_volume(ui, title, **kwargs):
        assert title == "E2E Apps" and kwargs["selection_name"] == "E2E"
        raise TimeoutError("Classilla still front")

    monkeypatch.setattr(scenario.finder, "open_volume", wrong_volume)
    monkeypatch.setattr(scenario.finder, "dispatch_open", lambda *a, **k: pytest.fail("unexpected Open"))
    with pytest.raises(TimeoutError, match="Classilla"):
        scenario.run_workload(emulator="fake", prefs="fake", vncport=0, artifact_dir=tmp_path,
                              spec=scenario.WorkloadSpec(name="demo", volume="E2E", app="Demo"))
