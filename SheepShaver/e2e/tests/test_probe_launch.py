"""Fresh launch, unrelated dialog and stopped result controls for #310."""
from types import SimpleNamespace
import importlib
from pathlib import Path

import pytest

from sse2e import finder, guards, probe_launch, waits
from test_finder import FakeClock, FakeVnc, StrictUiDriverFake, _owner, _snap, _win


@pytest.mark.parametrize("filename", ["result.json", "api_compat_probe.txt",
                                      "opengl_indexed_probe.txt", "testout.dsk"])
def test_probe_refuses_stale_witness(tmp_path, filename):
    probe_launch.prepare_run(tmp_path)
    old = tmp_path / filename
    old.write_text("unrelated pass")
    with pytest.raises(FileExistsError):
        probe_launch.prepare_run(tmp_path)
    assert old.read_text() == "unrelated pass"


def unrelated():
    return _snap([_win("Save changes?", is_dialog=True)], owner=_owner("Wrong"),
                 modal=True, front_dialog_record=True)


@pytest.mark.parametrize("module,title", [
    ("run_live_922", "API Compat Done"),
    ("run_eventmgr_live_922", "API EventMgr Done"),
    ("run_filemgr_live_922", "API FileMgr Done"),
    ("run_sound_live_922", "API Sound Done"),
    ("run_gl_live_922", "API GL Done"),
    ("run_anchor_b_contracts_922", "AnchorB Done"),
])
@pytest.mark.parametrize("stage", ["selection", "completion", "stale", "normal"])
def test_api_probe_controls(monkeypatch, stage, module, title):
    monkeypatch.syspath_prepend(str(Path(__file__).resolve().parents[2] / "tools" / "api-compat"))
    runner = importlib.import_module(module)
    records = []
    app = runner.APP_NAME
    event = f"[APP] frontApp='{app}' modal=0 win=0x1000 title='{title}' ticks="
    returned = "[APP] frontApp='Finder' modal=0 win=0x1000 title='TestOut' ticks=4"
    parent = _win("TestOut")
    frames = [_snap([parent], ticks=1), _snap([parent], ticks=2),
              _snap([_win(title)], owner=_owner(app), ticks=3),
              _snap([parent], ticks=4)]
    if stage in ("selection", "completion"):
        frames[1 if stage == "selection" else 2] = unrelated()
    if stage == "stale":
        frames.pop()

    class Console(FakeVnc):
        def type_text(self, text, delay=0):
            super().type_text(text, delay)
            records.append(returned if text == "q" else event + "1")

        def key(self, name):
            super().key(name)
            if stage != "stale":
                records.append(event + "3")

    console = Console()
    guest = SimpleNamespace(log_text=lambda: "\n".join(records))
    driver = StrictUiDriverFake(frames, clock=FakeClock(), vnc=console,
                                guard_pipeline=probe_launch.pipeline())
    monkeypatch.setattr(finder, "open_path", lambda *a, **k: None)
    monkeypatch.setattr(finder, "close_to_desktop", lambda *a, **k: None)
    monkeypatch.setattr(finder.time, "sleep", lambda _: None)

    def launch():
        return runner._drive_probe(guest, driver)

    expected = [("type", app, 0.06)]
    if stage != "selection":
        expected.append(("key", "super-o"))
    if stage == "normal":
        assert launch() == {"title": title, "done_ticks": 3, "launch_offset": len(event + "1")}
        expected.append(("type", "q", 0.02))
    elif stage == "stale":
        with pytest.raises(waits.WaitTimeoutError):
            launch()
    else:
        with pytest.raises(guards.GuardTrippedError, match="unexpected-dialog"):
            launch()
    assert console.events == expected


@pytest.mark.parametrize("mode", ["apple-indexed", "hosted-indexed-cva-on"])
def test_testbench_unrelated_dialog_does_not_receive_a_key(monkeypatch, tmp_path, mode):
    monkeypatch.syspath_prepend(str(Path(__file__).resolve().parents[2] / "tools" / "guest-testbench"))
    import run_opengl_correctness_922 as correctness

    console = FakeVnc()
    guest = SimpleNamespace(attach_console=lambda: console, dump_dir=tmp_path,
                            log_text=lambda: "", snapshot_transport=SimpleNamespace(
                                snapshot=lambda **kwargs: unrelated()))
    monkeypatch.setattr(finder, "restore_settle", lambda *a, **k: None)
    with pytest.raises(guards.GuardTrippedError, match="unexpected-dialog"):
        correctness._drive_probe(guest, tmp_path, correctness.mode_spec(mode))
    assert not console.events


@pytest.mark.parametrize("mutation", ["owner", "pointer", "nonce", "message", "button", "hidden",
                                      "incomplete", "detail", "wrong_pixels", "restore", "refusal", "normal"])
def test_setup_accepts_only_the_measured_completion(monkeypatch, mutation, tmp_path):
    app = "Restore Apple OpenGL" if mutation == "restore" else "Install Hosted OpenGL"
    phrase = {"restore": "Apple OpenGL is active on disk.",
              "refusal": "Hosted OpenGL setup stopped."}.get(mutation, "Hosted OpenGL has been prepared.")
    setting = "Off" if mutation == "restore" else "On"
    detail = ("See the Hosted OpenGL log in the System Folder. Mac OS error -48."
              if mutation == "refusal" else
              f"Shut down this Mac, eject the setup disc, and set Hosted OpenGL Preview to {setting}.")

    def alert(tick, owner, ptr):
        rect = dict(left=50, top=60, right=336, bottom=76)
        items = [dict(index=1, type="button", rect=rect, text="OK", default=True,
                      actionable=mutation != "button", liveState="live")]
        for n, text in enumerate([phrase, detail]):
            if tick == 2 and mutation == ("detail" if n else "message"):
                text = "Save changes?"
            items.append(dict(index=5+n, type="staticText", rect=rect, text=text,
                              authored=dict(rect=rect, text=f"^{n}"), textSource="ParamText(global)",
                              liveState="global", hidden=mutation == "hidden", onScreen=True,
                              live=dict(source="ParamText(global)", text=text, params=[n],
                                        complete=mutation != "incomplete")))
        return _snap([_win("", is_dialog=True, ptr=ptr, items=items)], owner=_owner(owner), ticks=tick,
                     front_dialog_record=True)

    first = alert(1, app, "0x1000")
    next_frame = alert(1 if mutation == "nonce" else 2, "Wrong" if mutation == "owner" else app,
                       "0x2000" if mutation == "pointer" else "0x1000")
    visible = "Save changes?" if mutation == "wrong_pixels" else phrase
    monkeypatch.setattr(probe_launch.ocr, "read_region", lambda *a, **k: SimpleNamespace(text=visible))
    console = FakeVnc()
    driver = SimpleNamespace(snapshot=lambda: next_frame, key=console.key, artifacts_dir=tmp_path,
                             capture_region=lambda *a, **k: SimpleNamespace(size=(286, 16)))
    if mutation in ("normal", "restore", "refusal"):
        assert probe_launch.acknowledge_setup(driver, first, app, phrase) == [phrase, detail]
        assert console.events == [("key", "return")]
    else:
        with pytest.raises(RuntimeError):
            probe_launch.acknowledge_setup(driver, first, app, phrase)
        assert not console.events
