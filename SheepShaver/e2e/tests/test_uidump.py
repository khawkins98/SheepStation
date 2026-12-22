"""Offline tests for the uidump consumer (no emulator/boot)."""
import json
from pathlib import Path
from types import SimpleNamespace

from sse2e import uidump, vnc as vnc_module
from sse2e.vnc import Vnc

FIX = Path(__file__).parent / "fixtures" / "ui_two_windows.json"


def _load():
    return uidump.Snapshot(json.loads(FIX.read_text()))


def test_parse_windows_and_front():
    snap = _load()
    assert len(snap.windows) == 2
    assert snap.modal_active is True
    assert snap.front_window().title == ""           # the modal dialog is front
    assert snap.front_window().is_dialog is True


def test_find_by_title():
    snap = _load()
    hd = snap.find(title="Macintosh HD")
    assert len(hd) == 1
    assert hd[0].window_class == "document"


def test_clickable_respects_modal():
    snap = _load()
    front = snap.windows[0]          # modal dialog, active
    behind = snap.windows[1]         # document behind it, inactive
    assert snap.clickable(front) is True
    assert snap.clickable(behind) is False   # behind a modal -> not clickable


def test_clickable_invisible_or_collapsed():
    snap = _load()
    w = snap.windows[1]
    w.visible = False
    assert snap.clickable(w) is False
    w.visible = True
    w.collapsed = True
    assert snap.clickable(w) is False


def test_front_dialog():
    snap = _load()
    dlg = snap.front_dialog()
    assert dlg is not None and dlg.is_dialog
    assert dlg.index == 0


def test_repr_is_readable():
    snap = _load()
    assert "Snapshot(backend=A" in repr(snap)
    assert "Macintosh HD" in repr(snap.windows[1])


def test_render_layout():
    out = _load().render()
    assert "Macintosh HD" in out and "Screen 1024x768" in out
    assert "FRONT" in out


def test_click_point():
    snap = _load()
    front = snap.windows[0]          # modal dialog, active -> clickable
    behind = snap.windows[1]         # behind the modal -> not clickable
    assert snap.click_point(front) == front.content_bounds.center
    assert snap.click_point(behind) is None


def test_find_title_contains():
    snap = _load()
    assert len(snap.find(title_contains="Macintosh")) == 1
    assert len(snap.find(title_contains="HD")) == 1
    assert snap.find(title="HD") == []        # exact still works (no match)


def test_assert_window_found_and_missing():
    snap = _load()
    w = uidump.assert_window(snap, title="Macintosh HD")
    assert w.window_class == "document"
    import pytest
    with pytest.raises(AssertionError):
        uidump.assert_window(snap, title="Nonexistent Window")


class _FakeVnc:
    def __init__(self): self.clicks = []
    def click(self, x, y, settle=0.2): self.clicks.append((x, y))


def test_sync_guest_geometry_preserves_last_known_size_without_screen_metadata():
    class GeometryVnc(_FakeVnc):
        def __init__(self):
            super().__init__()
            self.geometry = None

        def set_guest_geometry(self, width, height):
            self.geometry = (width, height) if width and height else None

    vnc = GeometryVnc()
    uidump.sync_guest_geometry(vnc, uidump.Snapshot({"screen": {"width": 640, "height": 480}}))
    assert vnc.geometry == (640, 480)

    # Missing metadata does not mean the guest and VNC canvas now share coordinates. Retain
    # the last measured mapping until an explicit screen object supplies replacement values.
    uidump.sync_guest_geometry(vnc, uidump.Snapshot({"windows": []}))
    assert vnc.geometry == (640, 480)


def test_click_item_with_clipped_center_fails_before_vnc_pointer_event(monkeypatch):
    class Client:
        def __init__(self):
            self.protocol = type("Protocol", (), {"width": 800, "height": 600})()
            self.calls = []

        def mouseMove(self, x, y):
            self.calls.append(("move", x, y))

        def mousePress(self, button):
            self.calls.append(("press", button))

    client = Client()
    monkeypatch.setattr(vnc_module, "_VNCDOTOOL_IMPORT_ERROR", None)
    monkeypatch.setattr(vnc_module, "api", SimpleNamespace(connect=lambda *_args, **_kwargs: client))
    vnc = Vnc(port=5903)
    snap = _snap_with_items([{
        "index": 1, "type": "button",
        "rect": {"left": 630, "top": 100, "right": 670, "bottom": 140},
        "enabled": True, "text": "Partly clipped", "actionable": True,
    }])
    snap.raw["screen"] = {"width": 640, "height": 480}

    import pytest
    with pytest.raises(ValueError, match="outside 640x480 screen"):
        uidump.click_item(vnc, snap, snap.windows[0], text="Partly clipped", settle=0)

    assert client.calls == []


def test_click_window_clickable_and_blocked():
    snap = _load()
    vnc = _FakeVnc()
    front = snap.windows[0]          # modal dialog, active -> clickable
    pt = uidump.click_window(vnc, snap, front)
    assert pt == front.content_bounds.center and vnc.clicks == [pt]
    import pytest
    with pytest.raises(AssertionError):
        uidump.click_window(vnc, snap, snap.windows[1])   # behind modal -> blocked


def test_dialog_items_parse():
    snap = _load()
    dlg = snap.windows[0]
    assert len(dlg.items) == 5
    assert dlg.items[0].type == "button" and dlg.items[0].text == "Save" and dlg.items[0].is_default
    assert dlg.default_item == 1
    assert snap.windows[1].items == []          # non-dialog window has no items


def test_find_and_click_item():
    snap = _load()
    vnc = _FakeVnc()
    pt = uidump.click_item(vnc, snap, snap.windows[0], text="Don't Save")
    assert pt == (510, 430) and vnc.clicks == [(510, 430)]   # center of (420,420,600,440)
    import pytest
    with pytest.raises(AssertionError):
        uidump.find_item(snap.windows[0], text="Nonexistent")
    with pytest.raises(AssertionError):
        uidump.click_item(vnc, snap, snap.windows[0], text="Save changes?")  # disabled item


def test_control_value_and_checked():
    snap = _load()
    dlg = snap.windows[0]
    cb = uidump.find_item(dlg, type="checkbox")
    assert cb.value == 1 and cb.hilite == 0 and cb.checked is True and cb.dimmed is False
    assert cb.crect is not None and cb.crect.left == cb.rect.left   # crect parsed
    btn = uidump.find_item(dlg, text="Don't Save")
    assert btn.value is None and btn.checked is False               # non-control -> no value


def test_has_params_flag():
    snap = _load()
    txt = uidump.find_item(snap.windows[0], text_contains="Save changes to")
    assert txt.has_params is True


def test_screen_depth_and_role():
    snap = _load()
    assert snap.screen_depth == 8
    assert snap.windows[1].role == "desktop"
    assert snap.windows[0].role is None


def test_menu_bar_parse():
    snap = _load()
    mb = snap.menu_bar
    assert mb is not None and len(mb.menus) == 3
    file_menu = mb.menu("File")
    assert file_menu.id == 129 and len(file_menu.items) == 3
    assert mb.menus[0].role == "apple"


def test_find_menu_item_cmdkey():
    snap = _load()
    it = uidump.find_menu_item(snap, "Open")
    assert it.cmd_key == "O" and it.enabled is True
    assert uidump.find_menu_item(snap, "Print").cmd_key is None
    import pytest
    with pytest.raises(AssertionError):
        uidump.find_menu_item(snap, "Nonexistent Command")


# --- Finder navigation (finder_open / finder_open_and_wait) ------------------------------
#
# These drive the type-to-select + Command-O exchange, which is the only handle on Finder
# icons (they are not introspectable -- docs/UI-INTROSPECTION.md 8.1). Offline: a fake Vnc
# records the exchange, and wait_for_window is stubbed to script convergence.


class FakeVnc:
    """Records the key/type exchange so a test can assert the ORDER, not just the calls."""

    def __init__(self):
        self.events: list[tuple[str, str]] = []

    def type_text(self, text, delay=0.0):
        self.events.append(("type", text))

    def key(self, name):
        self.events.append(("key", name))


def _patch_wait(monkeypatch, results):
    """Script successive wait_for_window outcomes; each is a Snapshot or an Exception."""
    calls = []

    def fake_wait(dump_dir, *, title=None, **kw):
        calls.append(title)
        outcome = results[len(calls) - 1]
        if isinstance(outcome, Exception):
            raise outcome
        return outcome

    monkeypatch.setattr(uidump, "wait_for_window", fake_wait)
    return calls


def test_finder_open_orders_type_then_command_o(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    vnc = FakeVnc()
    uidump.finder_open(vnc, "Macintosh HD")
    # Command-O must come AFTER the name: reversing them opens whatever was already selected.
    assert vnc.events == [("type", "Macintosh HD"), ("key", "super-o")]


def test_finder_open_and_wait_returns_first_hit(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    calls = _patch_wait(monkeypatch, [snap])
    vnc = FakeVnc()
    got = uidump.finder_open_and_wait(vnc, "/nonexistent", "Macintosh HD")
    assert got is snap
    assert calls == ["Macintosh HD"]
    # Converged on the first attempt -- no Escape retry, no second open.
    assert vnc.events == [("type", "Macintosh HD"), ("key", "super-o")]


def test_finder_open_and_wait_retries_with_escape(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    _patch_wait(monkeypatch, [TimeoutError("miss"), snap])
    vnc = FakeVnc()
    assert uidump.finder_open_and_wait(vnc, "/nonexistent", "Macintosh HD") is snap
    # A dropped type-to-select must be cleared with Escape before re-typing, or the second
    # attempt appends to the first one's partial search string and selects nothing.
    assert vnc.events == [
        ("type", "Macintosh HD"), ("key", "super-o"),
        ("key", "esc"),
        ("type", "Macintosh HD"), ("key", "super-o"),
    ]


def test_finder_open_and_wait_window_title_override(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    calls = _patch_wait(monkeypatch, [snap])
    vnc = FakeVnc()
    uidump.finder_open_and_wait(vnc, "/nonexistent", "Install Me",
                                window_title="Macintosh HD")
    assert vnc.events[0] == ("type", "Install Me")   # typed name = the ICON
    assert calls == ["Macintosh HD"]                 # awaited title = the WINDOW


def test_finder_open_and_wait_exhausts_attempts(monkeypatch):
    import pytest
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    _patch_wait(monkeypatch, [TimeoutError("miss")] * 2)
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: _load())
    vnc = FakeVnc()
    with pytest.raises(TimeoutError) as e:
        uidump.finder_open_and_wait(vnc, "/nonexistent", "Nope", attempts=2)
    # The failure must name what IS on screen, or it is undiagnosable from CI logs alone.
    assert "Nope" in str(e.value) and "Macintosh HD" in str(e.value)


def test_finder_open_and_wait_reports_unavailable_snapshot(monkeypatch):
    import pytest
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    _patch_wait(monkeypatch, [TimeoutError("miss")])

    def dead(*a, **k):
        raise TimeoutError("guest never idled")

    monkeypatch.setattr(uidump, "snapshot", dead)
    with pytest.raises(TimeoutError) as e:
        uidump.finder_open_and_wait(FakeVnc(), "/nonexistent", "Nope", attempts=1)
    # A guest that never idles must not turn the diagnostic into a second stack trace.
    assert "unavailable" in str(e.value)


def test_finder_open_and_wait_closes_stale_front_when_asked(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    _patch_wait(monkeypatch, [TimeoutError("miss"), snap])
    # Front window is neither Desktop nor the target -> it is capturing type-to-select.
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: _load())
    vnc = FakeVnc()
    uidump.finder_open_and_wait(vnc, "/nonexistent", "Target", close_stale_front=True)
    assert ("key", "super-w") in vnc.events
    # Command-W must precede the Escape + retype, not follow them.
    assert vnc.events.index(("key", "super-w")) < vnc.events.index(("key", "esc"))


def test_finder_open_and_wait_leaves_front_alone_by_default(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    _patch_wait(monkeypatch, [TimeoutError("miss"), snap])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: _load())
    vnc = FakeVnc()
    uidump.finder_open_and_wait(vnc, "/nonexistent", "Target")
    # Closing the user's front window unasked is destructive -- opt-in only.
    assert ("key", "super-w") not in vnc.events


def test_finder_open_and_wait_aborts_when_not_alive(monkeypatch):
    import pytest
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    vnc = FakeVnc()
    with pytest.raises(TimeoutError) as e:
        uidump.finder_open_and_wait(vnc, "/nonexistent", "Nope", alive=lambda: False)
    assert "exited" in str(e.value)
    assert vnc.events == []    # dead emulator -> do not type into the void


def test_finder_open_and_wait_never_closes_the_parent_folder(monkeypatch):
    """A miss inside a folder must not close the folder being typed INTO.

    Regression: closing it makes every later attempt type at whatever is behind it, so a
    transient miss becomes a guaranteed failure -- the opposite of what retry is for.
    """
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    _patch_wait(monkeypatch, [TimeoutError("miss"), snap])

    class FrontIsParent:
        windows: list = []

        def front_window(self):
            return type("W", (), {"title": "Unix"})()

    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: FrontIsParent())
    vnc = FakeVnc()
    uidump.finder_open_and_wait(vnc, "/nonexistent", "Users",
                                close_stale_front=True, parent_title="Unix")
    assert ("key", "super-w") not in vnc.events


def test_finder_open_and_wait_still_closes_a_genuinely_stale_front(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    _patch_wait(monkeypatch, [TimeoutError("miss"), snap])

    class FrontIsStranger:
        windows: list = []

        def front_window(self):
            return type("W", (), {"title": "Some Leftover Window"})()

    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: FrontIsStranger())
    vnc = FakeVnc()
    uidump.finder_open_and_wait(vnc, "/nonexistent", "Users",
                                close_stale_front=True, parent_title="Unix")
    assert ("key", "super-w") in vnc.events


def test_finder_open_and_wait_title_contains(monkeypatch):
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    snap = _load()
    seen = {}

    def fake_wait(dump_dir, **kw):
        seen.update(kw)
        return snap

    monkeypatch.setattr(uidump, "wait_for_window", fake_wait)
    uidump.finder_open_and_wait(FakeVnc(), "/nonexistent", "NSPersist381",
                                title_contains="NSPersist381")
    # Must match by substring -- the editor decorates the filename in its window title.
    assert seen.get("title_contains") == "NSPersist381"
    assert "title" not in seen


def test_finder_open_and_wait_rejects_both_matchers():
    import pytest
    with pytest.raises(ValueError):
        uidump.finder_open_and_wait(FakeVnc(), "/nonexistent", "X",
                                    window_title="a", title_contains="b")


# --- #1046: source-labelled live item state ---------------------------------------------------


def _snap_with_items(items, *, window_visible=True):
    """A one-window, non-modal Snapshot wrapping the given items dicts (for click_item/find_item)."""
    return uidump.Snapshot({
        "backend": "A", "nonce": "t", "modalActive": False, "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": "T", "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": window_visible, "collapsed": False,
            "contentBounds": {"left": 0, "top": 0, "right": 800, "bottom": 600},
            "structBounds": {"left": 0, "top": 0, "right": 800, "bottom": 600},
            "items": items,
        }],
    })


def test_measured_live_shutdown_fixture_is_actionable():
    """The #1046 LIVE-acceptance fixture (captured from a real guest -- Speedometer's 'choose a disk'
    modal on the ROM 1.1 / Mac OS 9 mini-boot config; see run_uidump_live_speedometer.py). It is the
    MEASURED counterpart to the authored-only pre-#1046 fixtures: its default button must read as a
    confident live ControlRecord (liveState 'live', actionable True), and it captures a live TERecord
    edit field too. Guards the whole live pipeline against silent regression."""
    fix = Path(__file__).parent / "fixtures" / "uidump-live-choose-disk-dialog.json"
    snap = uidump.Snapshot(json.loads(fix.read_text()))
    dlg = snap.front_dialog()
    assert dlg is not None, "the captured live fixture must have a front modal dialog"

    default = uidump.default_button(dlg)
    assert default is not None, "#1046 must prove the live default button actionable"
    assert default.text == "OK"
    assert default.live_state == "live"
    assert default.actionable is True
    assert default.hidden is False and default.on_screen is True
    assert default.rect_source == "ControlRecord" and default.text_source == "ControlRecord"
    assert default.live is not None and default.live.source == "ControlRecord"
    assert default.live.title == "OK"

    # A live focused-edit field was measured too (the TERecord path), not just the control path.
    edits = [it for it in dlg.items if it.type == "editText" and it.live_state == "live"]
    assert edits and all(it.text_source == "TERecord" for it in edits)


def test_measured_live_shutdown_dialog_fixture_is_actionable():
    """#1156's rescoped LIVE-acceptance fixture: the guest's own real "Shut Down" confirmation
    dialog on Mac OS 8.6 (see run_uidump_live_shutdown.py), raised via the host->guest SIGUSR1
    hook + `NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1` and dismissed through the #1046 live-aware
    `click_item(default=True)` path -- proving the acceptance criterion against a SECOND,
    independent real guest alert (not just Speedometer's choose-disk modal). Guards the whole
    live pipeline against silent regression."""
    fix = Path(__file__).parent / "fixtures" / "uidump-live-shutdown-dialog.json"
    snap = uidump.Snapshot(json.loads(fix.read_text()))
    dlg = snap.front_dialog()
    assert dlg is not None, "the captured live fixture must have a front dialog"

    default = uidump.default_button(dlg)
    assert default is not None, "#1046 must prove the live default button actionable"
    assert default.text == "Shut Down"
    assert default.live_state == "live"
    assert default.actionable is True
    assert default.hidden is False and default.on_screen is True
    assert default.rect_source == "ControlRecord" and default.text_source == "ControlRecord"
    assert default.live is not None and default.live.source == "ControlRecord"
    assert default.live.title == "Shut Down"

    # The other three buttons (Cancel/Sleep/Restart) must also read live -- proves the read isn't
    # coincidentally keyed to just the default item.
    others = {it.text: it for it in dlg.items if it.type == "button" and it.text != "Shut Down"}
    assert set(others) == {"Cancel", "Sleep", "Restart"}
    for it in others.values():
        assert it.live_state == "live" and it.actionable is True


def test_legacy_item_has_unknown_not_actionable_live_state():
    """A pre-#1046 snapshot/fixture carries none of the new keys. Every new field must default to
    None ("unknown") -- in particular `actionable`/`hidden` must NEVER read as True just because
    the item's old `enabled` was true. This is the acceptance guard for the committed Setup
    Assistant fixture: it is historical evidence, not a source of measured live/actionable state."""
    snap = _load()
    dlg = snap.windows[0]
    ok = uidump.find_item(dlg, text="Save")     # the default button in the legacy fixture
    assert ok.actionable is None
    assert ok.hidden is None
    assert ok.on_screen is None
    assert ok.live_state is None
    assert ok.live_reason is None
    assert ok.authored is None
    assert ok.live is None
    assert ok.rect_source is None
    assert ok.text_source is None
    # And the #1046 API must not promote a legacy default button to "the" actionable default.
    assert uidump.default_button(dlg) is None


def test_authored_and_live_fields_parse():
    item = uidump.Item({
        "index": 1, "type": "button", "rect": {"left": 55, "top": 165, "right": 135, "bottom": 185},
        "enabled": True, "default": True, "text": "OK-Live",
        "authored": {"rect": {"left": 50, "top": 160, "right": 130, "bottom": 180},
                     "enabled": True, "text": "OK"},
        "rectSource": "ControlRecord", "textSource": "ControlRecord",
        "liveState": "live",
        "live": {"source": "ControlRecord", "rect": {"left": 55, "top": 165, "right": 135, "bottom": 185},
                 "visible": True, "hilite": 0, "value": 0, "min": 0, "max": 1, "title": "OK-Live"},
        "hidden": False, "onScreen": True, "actionable": True,
    })
    assert item.rect_source == "ControlRecord" and item.text_source == "ControlRecord"
    assert item.live_state == "live" and item.live_reason is None
    assert item.authored.rect.left == 50 and item.authored.text == "OK"
    assert item.live.source == "ControlRecord" and item.live.title == "OK-Live"
    assert item.hidden is False and item.on_screen is True and item.actionable is True


def test_hidden_item_field():
    item = uidump.Item({
        "index": 2, "type": "button", "rect": {"left": 16434, "top": 160, "right": 16514, "bottom": 180},
        "enabled": True, "text": "Don't Save",
        "authored": {"rect": {"left": 16434, "top": 160, "right": 16514, "bottom": 180},
                     "enabled": True, "text": "Don't Save"},
        "rectSource": "ControlRecord", "textSource": "ControlRecord", "liveState": "live",
        "live": {"source": "ControlRecord", "rect": {"left": 16434, "top": 160, "right": 16514, "bottom": 180},
                 "visible": True, "hilite": 0, "value": 0, "min": 0, "max": 1, "title": "Don't Save"},
        "hidden": True, "onScreen": False, "actionable": False,
    })
    assert item.hidden is True and item.actionable is False


def test_paramtext_live_reports_partial_resolution():
    item = uidump.Item({
        "index": 6, "type": "staticText", "rect": {"left": 50, "top": 500, "right": 320, "bottom": 520},
        "enabled": True, "text": "A\rB items, ^1 remain.", "hasParams": True,
        "authored": {"rect": {"left": 50, "top": 500, "right": 320, "bottom": 520}, "enabled": True,
                     "text": "^0 items, ^1 remain."},
        "rectSource": "DITL", "textSource": "ParamText", "liveState": "live",
        "live": {"source": "ParamText", "text": "A\rB items, ^1 remain.", "params": [0], "complete": False},
        "hidden": False, "onScreen": True, "actionable": False,
    })
    assert item.live.params == [0] and item.live.complete is False
    assert item.authored.text == "^0 items, ^1 remain."   # unexpanded template retained


def test_unavailable_item_carries_a_named_reason():
    item = uidump.Item({
        "index": 4, "type": "button", "rect": {"left": 50, "top": 360, "right": 130, "bottom": 380},
        "enabled": True, "text": "Mismatch",
        "authored": {"rect": {"left": 50, "top": 360, "right": 130, "bottom": 380}, "enabled": True,
                     "text": "Mismatch"},
        "rectSource": "DITL", "textSource": "DITL", "liveState": "suspect",
        "liveReason": "owner-mismatch", "hidden": False, "onScreen": True, "actionable": False,
    })
    assert item.live_state == "suspect" and item.live_reason == "owner-mismatch"
    assert item.live is None            # no `live` block when liveState != "live"
    assert item.actionable is False


def test_default_button_requires_actionable():
    win = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10},
         "enabled": True, "default": True, "text": "Hidden Default",
         "hidden": True, "onScreen": False, "actionable": False},
        {"index": 2, "type": "button", "rect": {"left": 20, "top": 0, "right": 30, "bottom": 10},
         "enabled": True, "text": "Cancel", "hidden": False, "onScreen": True, "actionable": True},
    ]).windows[0]
    assert uidump.default_button(win) is None       # the default item exists but is not actionable

    win2 = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10},
         "enabled": True, "default": True, "text": "OK",
         "hidden": False, "onScreen": True, "actionable": True},
    ]).windows[0]
    got = uidump.default_button(win2)
    assert got is not None and got.text == "OK"


def test_find_item_actionable_filter():
    win = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10},
         "enabled": True, "text": "A", "actionable": True},
        {"index": 2, "type": "button", "rect": {"left": 20, "top": 0, "right": 30, "bottom": 10},
         "enabled": True, "text": "B", "actionable": False},
    ]).windows[0]
    assert uidump.find_item(win, actionable=True).text == "A"
    assert uidump.find_item(win, actionable=False).text == "B"
    import pytest
    with pytest.raises(AssertionError):
        uidump.find_item(win, text="Nonexistent", actionable=True)


def test_parse_authenticated_and_unavailable_popup_inventory():
    snap = _snap_with_items([
        {"index": 1, "type": "popupMenu", "rect": {"left": 10, "top": 10, "right": 150, "bottom": 30},
         "enabled": True, "text": "FileMappingProbe", "actionable": True,
         "popup": {"state": "available", "menuID": 42, "selectedIndex": 2,
                   "selectedLabel": "FileMappingProbe", "menuWidth": 180, "menuHeight": 55,
                   "items": [{"index": 1, "label": "Mac OS 9.2.1", "enabled": True},
                             {"index": 2, "label": "FileMappingProbe", "enabled": False}]}},
        {"index": 2, "type": "control", "rect": {"left": 10, "top": 40, "right": 150, "bottom": 60},
         "enabled": True, "text": "Decoy",
         "popup": {"state": "unavailable", "reason": "menu-id-mismatch"}},
    ])
    popup = snap.windows[0].items[0].popup
    assert popup is not None and popup.available
    assert (popup.menu_id, popup.selected_index, popup.selected_label) == (42, 2, "FileMappingProbe")
    assert (popup.menu_width, popup.menu_height) == (180, 55)
    assert [(row.index, row.label, row.enabled) for row in popup.items] == [
        (1, "Mac OS 9.2.1", True), (2, "FileMappingProbe", False)]
    refused = snap.windows[0].items[1].popup
    assert refused is not None and not refused.available
    assert refused.reason == "menu-id-mismatch" and refused.items == []


def test_parse_menu_bar_stored_geometry_is_optional_and_backward_compatible():
    data = json.loads(FIX.read_text())
    data["menuBar"] = {"height": 20, "menus": [{"id": 2, "title": "File", "enabled": True,
                                                  "menuLeft": 31, "menuWidth": 120,
                                                  "menuHeight": 60, "items": []}]}
    menu = uidump.Snapshot(data).menu_bar.menus[0]
    assert (menu.left, menu.width, menu.height) == (31, 120, 60)
    legacy = uidump.Menu({"id": 2, "title": "File", "items": []})
    assert legacy.left is None and legacy.width is None and legacy.height is None


def test_find_item_prefers_real_button_over_hidden_decoy():
    """#1155 F4: since #1046 emits hidden (+16384) controls that were previously dropped, a decoy with
    the SAME text as a real button can precede it in the list. find_item(text=...) must return the
    real, on-screen one -- not the hidden decoy that click_item would then refuse -- so a plain
    find-by-text keeps working exactly as it did before hidden controls became visible."""
    win = _snap_with_items([
        # decoy: same text, off-screen (+16384), FIRST in document order
        {"index": 1, "type": "button", "rect": {"left": 16594, "top": 140, "right": 16674, "bottom": 160},
         "enabled": True, "text": "Continue", "hidden": True, "onScreen": False, "actionable": False},
        # the real, clickable Continue
        {"index": 2, "type": "button", "rect": {"left": 210, "top": 140, "right": 290, "bottom": 160},
         "enabled": True, "text": "Continue", "hidden": False, "onScreen": True, "actionable": True},
    ]).windows[0]
    got = uidump.find_item(win, text="Continue")
    assert got.rect.center == (250, 150) and got.hidden is False and got.actionable is True

    # and it is genuinely clickable end-to-end (the decoy would have raised on `hidden`)
    snap = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 16594, "top": 140, "right": 16674, "bottom": 160},
         "enabled": True, "text": "Continue", "hidden": True, "onScreen": False, "actionable": False},
        {"index": 2, "type": "button", "rect": {"left": 210, "top": 140, "right": 290, "bottom": 160},
         "enabled": True, "text": "Continue", "hidden": False, "onScreen": True, "actionable": True},
    ])
    vnc = _FakeVnc()
    pt = uidump.click_item(vnc, snap, snap.windows[0], text="Continue")
    assert pt == (250, 150) and vnc.clicks == [(250, 150)]


def test_click_item_refuses_hidden():
    snap = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 16434, "top": 160, "right": 16514, "bottom": 180},
         "enabled": True, "text": "Don't Save", "hidden": True, "actionable": False},
    ])
    vnc = _FakeVnc()
    import pytest
    with pytest.raises(AssertionError, match="hidden"):
        uidump.click_item(vnc, snap, snap.windows[0], text="Don't Save")
    assert vnc.clicks == []          # refused BEFORE clicking anything


def test_click_item_refuses_not_actionable_with_reason():
    snap = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10},
         "enabled": True, "text": "Mismatch", "hidden": False, "actionable": False,
         "liveState": "suspect", "liveReason": "owner-mismatch"},
    ])
    vnc = _FakeVnc()
    import pytest
    with pytest.raises(AssertionError, match="owner-mismatch"):
        uidump.click_item(vnc, snap, snap.windows[0], text="Mismatch")
    assert vnc.clicks == []


def test_click_item_actionable_true_still_clicks():
    snap = _snap_with_items([
        {"index": 1, "type": "button", "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10},
         "enabled": True, "text": "OK", "hidden": False, "actionable": True},
    ])
    vnc = _FakeVnc()
    pt = uidump.click_item(vnc, snap, snap.windows[0], text="OK")
    assert pt == (5, 5) and vnc.clicks == [(5, 5)]


def test_click_item_legacy_none_fields_behave_as_before():
    """A pre-#1046 item has hidden=None/actionable=None -- neither new refusal must fire; only the
    pre-existing enabled/clickable checks apply (this is the OLD test_find_and_click_item behaviour,
    re-affirmed explicitly against the unmodified legacy fixture)."""
    snap = _load()
    vnc = _FakeVnc()
    pt = uidump.click_item(vnc, snap, snap.windows[0], text="Don't Save")
    assert pt == (510, 430) and vnc.clicks == [(510, 430)]


def test_finder_open_and_wait_death_during_attempts_reports_exit(monkeypatch):
    """An emulator that dies mid-run must be reported as an exit, not a Finder failure."""
    import pytest
    monkeypatch.setattr(uidump.time, "sleep", lambda s: None)
    _patch_wait(monkeypatch, [TimeoutError("miss")])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: _load())
    alive = iter([True, False])
    with pytest.raises(TimeoutError) as e:
        uidump.finder_open_and_wait(FakeVnc(), "/nonexistent", "Nope",
                                    attempts=1, alive=lambda: next(alive))
    assert "exited" in str(e.value)
    assert "did not open" not in str(e.value)


def test_hilite_rgb_parses_readable_sample():
    # Shape is pinned to the C++ serializer (ui_introspect_serialize_test.cpp, #2681).
    snap = uidump.Snapshot({"hiliteRGB": {
        "address": "0x00000da0", "source": "copied guest READ6", "view": "guest-low-memory",
        "status": "readable", "valueHex": "ccccccccffff"}})
    assert snap.hilite_rgb == (0xcccc, 0xcccc, 0xffff)
    snap.raw["hiliteRGB"]["valueHex"] = "000000000000"
    assert snap.hilite_rgb == (0, 0, 0)


def test_hilite_rgb_absent_or_unavailable_is_none_not_black():
    assert uidump.Snapshot({}).hilite_rgb is None
    unavailable = {"hiliteRGB": {"status": "unavailable", "valueHex": None}}
    assert uidump.Snapshot(unavailable).hilite_rgb is None


def test_hilite_rgb_malformed_readable_sample_raises():
    import pytest
    for bad in ("cccccccc", "CCCCCCCCFFFF", "ccccccccfffg", None, 0xcccc):
        snap = uidump.Snapshot({"hiliteRGB": {"status": "readable", "valueHex": bad}})
        with pytest.raises(ValueError):
            snap.hilite_rgb
