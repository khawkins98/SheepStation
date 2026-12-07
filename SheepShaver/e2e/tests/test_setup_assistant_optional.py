"""`quit_first_boot_assistant(required=False)` accepts absence only on positive evidence.

The imported 9.2.2 medium has no Setup Assistant startup item, so four packaged lanes failed
"did not appear" after #2330 let them reach Finder. Optional mode must still raise whenever
the evidence is weaker than "window elapsed, guest alive, snapshots saw no assistant, Finder
frontmost and non-modal", and the default (fresh-install) mode must keep raising.
"""
import pytest

import run_siliconsheep_install as installer
from sse2e.uidump import Snapshot
from sse2e.process_census import Process

FINDER = "[APP] frontApp='Finder' modal=0 win=0xa9b430 title='Desktop' ticks=1525\n"
FINDER_MODAL = "[APP] frontApp='Finder' modal=1 win=0xa9b6f0 title='' ticks=2908\n"


class _Proc:
    def __init__(self, alive=True):
        self.alive = alive

    def poll(self):
        return None if self.alive else 0


class _Snap:
    modal_active = False
    front_window_is_dialog_record = False
    foreground_process = Process((0, 4), "Finder".encode().hex(), "464e4452",
                                 "4d414353", 0, 0, 0, "Finder".encode().hex())
    menu_bar = Snapshot({"menuBar": {"menus": [{"title": "File"}, {"title": "Special"}]}}).menu_bar

    def find(self, **_):
        return []


@pytest.fixture
def no_wait(monkeypatch):
    clock = {"now": 0.0}
    monkeypatch.setattr(installer.time, "monotonic", lambda: clock["now"])
    monkeypatch.setattr(installer.time, "sleep",
                        lambda seconds: clock.update(now=clock["now"] + seconds))


def _snapshots(monkeypatch, behaviour):
    monkeypatch.setattr(installer.uidump, "snapshot", lambda *_a, **_k: behaviour())


def _call(tmp_path, log_text, proc, **kw):
    log = tmp_path / "boot.log"
    log.write_text(log_text)
    installer.quit_first_boot_assistant(None, tmp_path, proc, log,
                                        appearance_timeout=0.05, **kw)


def test_optional_absence_with_finder_frontmost_returns(tmp_path, monkeypatch, no_wait, capsys):
    _snapshots(monkeypatch, _Snap)
    _call(tmp_path, FINDER, _Proc(), required=False)
    assert "[ASSISTANT] absent" in capsys.readouterr().out


def test_default_mode_still_raises_on_absence(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="did not appear"):
        _call(tmp_path, FINDER, _Proc())


def test_optional_absence_with_background_app_last_returns(tmp_path, monkeypatch, no_wait, capsys):
    # #1897: extensions loaded -> a faceless background app can be the latest front app.
    _snapshots(monkeypatch, _Snap)
    bg = "[APP] frontApp='Control Strip Extension' modal=0 win=0x0 title='' ticks=1600\n"
    _call(tmp_path, FINDER + bg, _Proc(), required=False)
    assert "[ASSISTANT] absent" in capsys.readouterr().out


def test_optional_raises_if_assistant_ever_appeared(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    sa = "[APP] frontApp='Mac OS Setup Assistant' modal=0 win=0x1 title='' ticks=1700\n"
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, FINDER + sa + FINDER, _Proc(), required=False)


def test_optional_raises_when_finder_never_frontmost(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    bg = "[APP] frontApp='Control Strip Extension' modal=0 win=0x0 title='' ticks=1600\n"
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, bg, _Proc(), required=False)


def test_optional_raises_when_finder_is_modal(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, FINDER + FINDER_MODAL, _Proc(), required=False)


def test_optional_raises_when_no_snapshot_ever_succeeded(tmp_path, monkeypatch, no_wait):
    def timeout():
        raise TimeoutError
    _snapshots(monkeypatch, timeout)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, FINDER, _Proc(), required=False)


def test_optional_raises_when_guest_exited(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, FINDER, _Proc(alive=False), required=False)


def test_optional_raises_without_any_app_event(tmp_path, monkeypatch, no_wait):
    _snapshots(monkeypatch, _Snap)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, "[READY] desktop settled frontApp='Finder'\n", _Proc(), required=False)


def _delayed_assistant(monkeypatch, tmp_path, *, appears_at, quits):
    """Model the retained READY -> delayed Startup Item race with real UI parsing."""
    clock = {"now": 0.0}
    keys = []
    monkeypatch.setattr(installer.time, "monotonic", lambda: clock["now"])
    monkeypatch.setattr(installer.time, "sleep",
                        lambda seconds: clock.update(now=clock["now"] + seconds))
    finder = Snapshot({"backend": "A", "menuBar": {"menus": [{"title": "File"}, {"title": "Special"}]},
                       "modalActive": False, "frontWindowIsDialogRecord": False, "windows": []})
    finder.foreground_process = _Snap.foreground_process
    assistant = Snapshot({
        "backend": "A", "menus": ["File", "Edit"], "modalActive": True,
        "frontWindowIndex": 0,
        "windows": [{"index": 0, "title": "Mac OS Setup Assistant",
                     "isDialog": True, "visible": True, "active": True,
                     "contentBounds": {"left": 30, "top": 60,
                                       "right": 430, "bottom": 376},
                     "structBounds": {"left": 24, "top": 38,
                                      "right": 437, "bottom": 383}, "items": []}],
    })
    assistant.foreground_process = Process((0, 5), "Mac OS Setup Assistant".encode().hex(), "4150504c", "74657374", 0, 0, 0, "Mac OS Setup Assistant".encode().hex())
    def sensor(*_args, **_kwargs):
        if clock["now"] < appears_at or (quits and "super-q" in keys):
            return finder
        return assistant
    monkeypatch.setattr(installer.uidump, "snapshot", sensor)
    class Vnc:
        def key(self, name):
            assert clock["now"] >= appears_at
            keys.append(name)
        def capture(self, _path):
            pass
    log = tmp_path / "boot.log"
    log.write_text(FINDER)
    return clock, keys, Vnc(), log


@pytest.mark.parametrize("appears_at", [22.2, 85.0])
def test_required_delayed_startup_item_quits_within_shared_budget(
        tmp_path, monkeypatch, appears_at):
    clock, keys, vnc, log = _delayed_assistant(
        monkeypatch, tmp_path, appears_at=appears_at, quits=True)
    installer.quit_first_boot_assistant(vnc, tmp_path, _Proc(), log)
    assert keys == ["super-q"]
    assert appears_at < clock["now"] < 90.0


def test_required_late_appearance_does_not_restart_quit_budget(tmp_path, monkeypatch):
    clock, keys, vnc, log = _delayed_assistant(
        monkeypatch, tmp_path, appears_at=85.0, quits=False)
    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="did not return control to Finder"):
        installer.quit_first_boot_assistant(vnc, tmp_path, _Proc(), log)
    assert keys == ["super-q"]
    assert 90.0 <= clock["now"] < 91.0


def test_required_absence_spends_only_shared_budget_and_sends_no_keys(tmp_path, monkeypatch):
    clock, keys, vnc, log = _delayed_assistant(
        monkeypatch, tmp_path, appears_at=1000.0, quits=False)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="did not appear"):
        installer.quit_first_boot_assistant(vnc, tmp_path, _Proc(), log)
    assert keys == []
    assert 90.0 <= clock["now"] < 91.0


def test_r13_unknown_snapshots_do_not_finish_assistant_quit(tmp_path, monkeypatch):
    import json
    from pathlib import Path
    clock, keys, vnc, log = _delayed_assistant(
        monkeypatch, tmp_path, appears_at=22.2, quits=False)
    sensor = installer.uidump.snapshot
    raw = json.loads((Path(__file__).parent / "fixtures" /
                      "uidump-r13-assistant-unknown.json").read_text())
    scopes = []
    def unknown_after_quit(*args, **kwargs):
        scopes.append(installer.uidump._foreground_requests.get())
        return Snapshot(raw) if "super-q" in keys else sensor(*args, **kwargs)
    monkeypatch.setattr(installer.uidump, "snapshot", unknown_after_quit)
    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="after 0 default-button presses"):
        installer.quit_first_boot_assistant(vnc, tmp_path, _Proc(), log)
    assert keys == ["super-q"]
    assert scopes and all(scopes)
    assert not installer.uidump._foreground_requests.get()
    assert 90 <= clock["now"] < 91


@pytest.mark.parametrize("change", ["missing-owner", "foreign-owner", "wrong-signature",
                                   "modal", "dialog-record", "missing-dialog-record", "empty-menus"])
def test_finder_handoff_requires_positive_current_identity(change):
    snap = Snapshot({"menuBar": {"menus": [{"title": "File"}, {"title": "Special"}]}})
    snap.foreground_process = _Snap.foreground_process
    snap.front_window_is_dialog_record = False
    if change == "missing-owner":
        snap.foreground_process = None
    elif change in {"foreign-owner", "wrong-signature"}:
        from dataclasses import replace
        snap.foreground_process = replace(_Snap.foreground_process,
            name_hex="Other".encode().hex() if change == "foreign-owner" else _Snap.foreground_process.name_hex,
            signature_hex="74657374")
    elif change == "modal":
        snap.modal_active = True
    elif change == "dialog-record":
        snap.front_window_is_dialog_record = True
    elif change == "missing-dialog-record":
        snap.front_window_is_dialog_record = None
    else:
        snap.menu_bar = None
    assert not installer.assistant_finder_ready(snap)


def test_optional_historical_finder_cannot_replace_current_foreground(tmp_path, monkeypatch, no_wait):
    class Background(_Snap):
        foreground_process = None
    _snapshots(monkeypatch, Background)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        _call(tmp_path, FINDER + "[APP] frontApp='Control Strip Extension' modal=0 win=0x0 title='' ticks=1600\n",
              _Proc(), required=False)


def test_late_owned_reply_cannot_complete_handoff(tmp_path, monkeypatch):
    clock, keys, vnc, log = _delayed_assistant(
        monkeypatch, tmp_path, appears_at=22.2, quits=True)
    sensor = installer.uidump.snapshot
    def late_reply(*args, **kwargs):
        snap = sensor(*args, **kwargs)
        if "super-q" in keys:
            clock["now"] = 91.0
        return snap
    monkeypatch.setattr(installer.uidump, "snapshot", late_reply)
    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="did not return control to Finder"):
        installer.quit_first_boot_assistant(vnc, tmp_path, _Proc(), log)
    assert keys == ["super-q"]


@pytest.mark.parametrize("final_qualified", [True, False])
def test_optional_boundary_timeout_requires_new_qualified_reply(tmp_path, monkeypatch, final_qualified):
    clock = {"now": 0.0}
    calls = []
    monkeypatch.setattr(installer.time, "monotonic", lambda: clock["now"])
    monkeypatch.setattr(installer.time, "sleep", lambda seconds: clock.update(now=clock["now"] + seconds))
    def snapshot(*args, **kwargs):
        calls.append(kwargs["timeout"])
        if len(calls) == 1:
            return _Snap()
        if len(calls) == 2:
            clock["now"] = 20.1
            raise TimeoutError("last appearance request crossed its deadline")
        assert kwargs["timeout"] == 3.0
        if not final_qualified:
            raise TimeoutError("fresh foreground unavailable")
        return _Snap()
    monkeypatch.setattr(installer.uidump, "snapshot", snapshot)
    log = tmp_path / "boot.log"
    log.write_text(FINDER)
    if final_qualified:
        installer.quit_first_boot_assistant(None, tmp_path, _Proc(), log, required=False)
    else:
        with pytest.raises(installer.siliconsheep.AcceptanceError):
            installer.quit_first_boot_assistant(None, tmp_path, _Proc(), log, required=False)
    assert len(calls) == 3
