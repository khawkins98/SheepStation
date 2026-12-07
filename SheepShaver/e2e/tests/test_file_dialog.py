"""Offline unit tests for ``sse2e.file_dialog`` (#3537)."""
from __future__ import annotations

import ast
import json
from pathlib import Path

import pytest

from sse2e import file_dialog, guards, uidump, waits

E2E_DIR = Path(__file__).resolve().parents[1]
FIXTURES_DIR = Path(__file__).parent / "fixtures"


class FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start
        self.sleeps: list[float] = []

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        s = max(0.0, seconds)
        self.sleeps.append(s)
        self.now += s


class FakeVnc:
    def __init__(self, on_event=None) -> None:
        self.events: list[tuple] = []
        self.click_settles: list[float] = []
        self.geometry: tuple[int, int] | None = None
        self._on_event = on_event

    def set_guest_geometry(self, w: int | None, h: int | None) -> None:
        self.geometry = (w, h) if w and h else None

    def key(self, name: str) -> None:
        ev = ("key", name)
        self.events.append(ev)
        if self._on_event is not None:
            self._on_event(ev)

    def type_text(self, text: str, delay: float = 0.0) -> None:
        ev = ("type", text, delay)
        self.events.append(ev)
        if self._on_event is not None:
            self._on_event(ev)

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        ev = ("click", x, y)
        self.events.append(ev)
        self.click_settles.append(settle)
        if self._on_event is not None:
            self._on_event(ev)

    def capture(self, path: str) -> None:
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")


class FakeDriver:
    def __init__(self, snapshot_fn, *, vnc: FakeVnc, session=None, log_fn=None) -> None:
        self._snapshot_fn = snapshot_fn
        self.vnc = vnc
        self.session = session
        self._log_fn = log_fn
        self.captured_failures: list[tuple[str, str]] = []

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        return self._snapshot_fn(timeout=timeout)

    def key(self, name: str) -> None:
        self.vnc.key(name)

    def type_text(self, text: str, *, delay: float = 0.0) -> None:
        self.vnc.type_text(text, delay=delay)

    def click(self, x: int, y: int, *, settle: float = 0.2) -> None:
        self.vnc.click(x, y, settle=settle)

    def wait_for(self, predicate, **_kw):
        raise AssertionError("custom driver.wait_for not required when snapshot_fn handles polls")

    def capture_failure(self, *, step: str, reason: str, **_kw) -> None:
        self.captured_failures.append((step, reason))


def _doc_snap(title: str = "Untitled", *, nonce: str = "doc1", dserr: str = "0000") -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "nonce": nonce,
        "ticks": 200,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": False,
        "frontWindowIsDialogRecord": False,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xdoc",
            "title": title,
            "windowClass": "document",
            "isDialog": False,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 20, "top": 40, "right": 600, "bottom": 420},
            "structBounds": {"left": 20, "top": 40, "right": 600, "bottom": 420},
            "items": [],
        }],
        "dserrCode": {"status": "readable", "valueHex": dserr},
    })


def _open_dialog_snap(
    *,
    title: str = "Open",
    open_enabled: bool = True,
    desktop_enabled: bool = True,
    with_edit: bool = False,
    nonce: str = "op1",
) -> uidump.Snapshot:
    items = [
        {
            "index": 1,
            "type": "button",
            "text": "Open",
            "default": True,
            "enabled": True,
            "hilite": 0 if open_enabled else 255,
            "actionable": open_enabled,
            "hidden": False,
            "onScreen": True,
            "rect": {"left": 410, "top": 340, "right": 480, "bottom": 360},
        },
        {
            "index": 2,
            "type": "button",
            "text": "Cancel",
            "enabled": True,
            "actionable": True,
            "hidden": False,
            "onScreen": True,
            "rect": {"left": 410, "top": 308, "right": 480, "bottom": 328},
        },
        {
            "index": 3,
            "type": "button",
            "text": "Desktop",
            "enabled": True,
            "hilite": 0 if desktop_enabled else 255,
            "actionable": desktop_enabled,
            "hidden": False,
            "onScreen": True,
            "rect": {"left": 410, "top": 240, "right": 480, "bottom": 260},
        },
        {
            "index": 4,
            "type": "userItem",
            "enabled": True,
            "rect": {"left": 156, "top": 210, "right": 390, "bottom": 330},
        },
    ]
    if with_edit:
        items.append({
            "index": 5,
            "type": "editText",
            "text": "",
            "enabled": True,
            "liveState": "live",
            "live": {"source": "TERecord", "text": "", "focused": False, "length": 0, "complete": True},
            "actionable": None,
            "rect": {"left": 160, "top": 345, "right": 380, "bottom": 362},
        })
    return uidump.Snapshot({
        "backend": "A",
        "nonce": nonce,
        "ticks": 120,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": False,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xopen",
            "title": title,
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 140, "top": 180, "right": 500, "bottom": 380},
            "structBounds": {"left": 135, "top": 160, "right": 505, "bottom": 385},
            "items": items,
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })


def _save_dialog_snap(
    *,
    title: str = "",
    edit_text: str = "untitled",
    focused: bool = True,
    desktop_enabled: bool = True,
    nonce: str = "sv1",
) -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "nonce": nonce,
        "ticks": 130,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": False,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xsave",
            "title": title,
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 144, "top": 201, "right": 488, "bottom": 389},
            "structBounds": {"left": 138, "top": 195, "right": 495, "bottom": 396},
            "items": [
                {
                    "index": 1,
                    "type": "button",
                    "text": "Save",
                    "default": True,
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 396, "top": 362, "right": 476, "bottom": 382},
                },
                {
                    "index": 2,
                    "type": "button",
                    "text": "Cancel",
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 396, "top": 331, "right": 476, "bottom": 351},
                },
                {
                    "index": 3,
                    "type": "button",
                    "text": "Desktop",
                    "enabled": True,
                    "hilite": 0 if desktop_enabled else 255,
                    "actionable": desktop_enabled,
                    "rect": {"left": 396, "top": 261, "right": 476, "bottom": 281},
                },
                {
                    "index": 4,
                    "type": "userItem",
                    "enabled": True,
                    "rect": {"left": 156, "top": 230, "right": 374, "bottom": 328},
                },
                {
                    "index": 5,
                    "type": "staticText",
                    "text": "Save as:",
                    "enabled": False,
                    "rect": {"left": 159, "top": 337, "right": 371, "bottom": 353},
                },
                {
                    "index": 6,
                    "type": "editText",
                    "text": edit_text,
                    "enabled": True,
                    "liveState": "live",
                    "live": {
                        "source": "TERecord",
                        "text": edit_text,
                        "focused": focused,
                        "length": len(edit_text),
                        "complete": True,
                    },
                    "actionable": None,
                    "rect": {"left": 159, "top": 358, "right": 371, "bottom": 374},
                },
            ],
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })


def _replace_dialog_snap(*, name: str = "Report.txt", nonce: str = "rep1") -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "nonce": nonce,
        "ticks": 150,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xreplace",
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 150, "top": 180, "right": 490, "bottom": 300},
            "structBounds": {"left": 145, "top": 175, "right": 495, "bottom": 305},
            "items": [
                {
                    "index": 1,
                    "type": "staticText",
                    "text": f'Replace existing "{name}"?',
                    "enabled": False,
                    "rect": {"left": 170, "top": 195, "right": 470, "bottom": 225},
                },
                {
                    "index": 2,
                    "type": "button",
                    "text": "Cancel",
                    "default": True,
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 290, "top": 260, "right": 370, "bottom": 280},
                },
                {
                    "index": 3,
                    "type": "button",
                    "text": "Replace",
                    "default": False,
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 390, "top": 260, "right": 470, "bottom": 280},
                },
            ],
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })


# ---- Layering & AST checks -------------------------------------------------


def test_file_dialog_respects_layer3_import_boundaries():
    src_path = E2E_DIR / "sse2e" / "file_dialog.py"
    tree = ast.parse(src_path.read_text(encoding="utf-8"))
    forbidden_sse2e = {"driver", "journey"}
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert not alias.name.startswith("run_"), alias.name
                assert alias.name.split(".")[0] != "sse2e" or alias.name.split(".")[1] not in forbidden_sse2e
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            assert not mod.startswith("run_"), mod
            if mod == "sse2e":
                for alias in node.names:
                    assert alias.name not in forbidden_sse2e, alias.name
            elif mod.startswith("sse2e."):
                assert mod.split(".")[1] not in forbidden_sse2e, mod


# ---- Structural fixture & button checks ------------------------------------


def test_real_speedometer_save_fixture_structural_lookup():
    snap = uidump.Snapshot(json.loads((FIXTURES_DIR / "uidump-speedometer-save-default.json").read_text()))
    dlg = file_dialog.is_file_dialog(snap, mode="save")
    assert dlg is not None
    assert file_dialog.is_file_dialog(snap, mode="open") is None
    assert file_dialog.find_button(dlg, "Save").text == "Save"
    # "New" is a StandardFile 'control' item; "Desktop" is dimmed (actionable=False) and refused.
    assert file_dialog.find_button(dlg, "New").text == "New"
    assert file_dialog.find_button(dlg, "Desktop", require_actionable=True) is None
    edit = file_dialog.find_edit_field(dlg)
    assert edit is not None and "Power Macintosh Report" in edit.text


# ---- Open dialog (StandardFile & Nav Services) -----------------------------


def test_open_file_navigates_desktop_folder_waits_for_enabled_open_and_converges(tmp_path):
    clock = FakeClock()
    snaps = [
        _open_dialog_snap(title="", open_enabled=False, desktop_enabled=True, nonce="o1"),      # wait_for_dialog
        _open_dialog_snap(title="", open_enabled=False, desktop_enabled=True, nonce="o1"),      # navigate snapshot
        _open_dialog_snap(title="", open_enabled=False, desktop_enabled=False, nonce="o2"),     # after Desktop click
        _open_dialog_snap(title="", open_enabled=True, desktop_enabled=True, nonce="o3"),       # after entering folder Unix
        _open_dialog_snap(title="", open_enabled=False, desktop_enabled=True, nonce="o4"),      # Open dimmed initially
        _open_dialog_snap(title="", open_enabled=True, desktop_enabled=True, nonce="o5"),       # Open enabled after typing!
        uidump.Snapshot({"backend": "A", "nonce": "e1", "windows": []}),                        # empty transient -> rejected
        _doc_snap("Bench.tif", nonce="d1"),                                                     # 1st absence
        _open_dialog_snap(title="", open_enabled=True, nonce="o6"),                             # reappeared -> streak resets!
        _doc_snap("Bench.tif", nonce="d2"),                                                     # 1st absence
        _doc_snap("Bench.tif", nonce="d3"),                                                     # 2nd consecutive absence!
    ]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)

    final = file_dialog.open_file(
        driver,
        "Bench.tif",
        path=("Unix",),
        desktop=True,
        trigger=lambda v: v.key("super-o"),
        target_title="Bench.tif",
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert final.front_window().title == "Bench.tif"
    assert ("key", "super-o") in vnc.events
    assert ("click", 445, 250) in vnc.events  # Desktop button
    assert ("type", "Unix", file_dialog.ADB_SAFE_KEY_DELAY_S) in vnc.events
    assert ("type", "Bench.tif", file_dialog.ADB_SAFE_KEY_DELAY_S) in vnc.events
    assert ("click", 445, 350) in vnc.events  # Open button


# ---- Save dialog + Replace & New sub-modals --------------------------------


def test_save_file_handles_navigation_terecord_readback_and_replace_submodal(tmp_path):
    clock = FakeClock()
    snaps = [
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="s1"),
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="s1"),
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, desktop_enabled=False, nonce="s2"),  # Desktop
        _save_dialog_snap(title="Save", edit_text="untitled", focused=False, nonce="s3"),  # folder entered
        _save_dialog_snap(title="Save", edit_text="NSAWSmoke", focused=True, nonce="s4"),  # TERecord readback!
        _replace_dialog_snap(name="NSAWSmoke", nonce="r1"),                                # Replace sub-modal
        _doc_snap("NSAWSmoke", nonce="d1"),
        _doc_snap("NSAWSmoke", nonce="d2"),
    ]

    class FakeSession:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def snapshot(self, timeout=5.0):
            return snaps.pop(0) if len(snaps) > 1 else snaps[0]

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    vnc = FakeVnc()
    res = file_dialog.FileDialog(
        FakeSession(),
        vnc,
        clock=clock,
        sleep=clock.sleep,
    ).save_file(
        "NSAWSmoke",
        desktop=True,
        path=("Docs",),
        trigger=lambda v: v.key("super-s"),
        replace=True,
        target_title="NSAWSmoke",
    )
    assert res.front_window().title == "NSAWSmoke"
    # Clicked Replace (430, 270), NOT Cancel (330, 270), and never blind Return on Replace!
    assert ("click", 430, 270) in vnc.events
    assert ("click", 330, 270) not in vnc.events
    assert ("type", "NSAWSmoke", file_dialog.ADB_SAFE_KEY_DELAY_S) in vnc.events


def test_save_file_refuses_replace_when_replace_false_and_captures_bundle(tmp_path):
    clock = FakeClock()
    snaps = [
        _save_dialog_snap(edit_text="untitled", focused=True, nonce="s1"),
        _save_dialog_snap(edit_text="Report", focused=True, nonce="s2"),
        _replace_dialog_snap(name="Report", nonce="r1"),
    ]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)

    with pytest.raises(file_dialog.FileExistsConflictError) as caught:
        file_dialog.save_file(
            driver,
            "Report",
            replace=False,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.bundle is not None
    assert caught.value.bundle.bundle_json_path.is_file()
    # Clicked Cancel (330, 270) rather than Replace (430, 270).
    assert ("click", 330, 270) in vnc.events
    assert ("click", 430, 270) not in vnc.events


# ---- Save-Changes modal dismissal ------------------------------------------


def test_dismiss_save_changes_exact_discard_never_matches_save_and_waits_for_absence(tmp_path):
    clock = FakeClock()
    prompt = uidump.Snapshot({
        "backend": "A",
        "nonce": "sc1",
        "ticks": 140,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xsc",
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 140, "top": 180, "right": 500, "bottom": 300},
            "structBounds": {"left": 140, "top": 180, "right": 500, "bottom": 300},
            "items": [
                {"index": 1, "type": "staticText", "text": 'Save changes to "Doc" before closing?', "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225}},
                {"index": 2, "type": "button", "text": "Save", "default": True, "enabled": True, "actionable": True, "rect": {"left": 410, "top": 260, "right": 485, "bottom": 282}},
                {"index": 3, "type": "button", "text": "Don\u2019t Save", "enabled": True, "actionable": True, "rect": {"left": 160, "top": 260, "right": 250, "bottom": 282}},
                {"index": 4, "type": "button", "text": "Cancel", "enabled": True, "actionable": True, "rect": {"left": 320, "top": 260, "right": 395, "bottom": 282}},
            ],
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })
    snaps = [prompt, _doc_snap("Desktop", nonce="d1"), _doc_snap("Desktop", nonce="d2")]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)

    res = file_dialog.dismiss_save_changes(
        driver,
        action="discard",
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Desktop"
    # Straight/curly apostrophe normalized, clicked Don't Save (205, 271), never Save (447, 271).
    assert vnc.events == [("click", 205, 271)]


def test_file_dialog_aborts_immediately_on_dserr_nonzero(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    driver = FakeDriver(
        lambda timeout=5.0: _doc_snap("Doc", dserr="000a"),
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n",
    )
    with pytest.raises(guards.GuardTrippedError) as caught:
        file_dialog.wait_for_dialog(
            driver,
            mode="open",
            timeout=10.0,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert caught.value.bundle is not None
    assert clock.now == 0.0


def test_open_file_nav_services_with_edit_field_and_return_confirm(tmp_path):
    clock = FakeClock()
    snaps = [
        _open_dialog_snap(title="Open", open_enabled=True, with_edit=True, nonce="nav1"),
        _doc_snap("Notes", nonce="d1"),
        _doc_snap("Notes", nonce="d2"),
    ]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)
    res = file_dialog.open_file(
        driver,
        "Notes",
        confirm_by="return",
        target_title="Notes",
        select_settle=0.0,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Notes"
    assert ("key", "super-a") in vnc.events
    assert ("type", "Notes", file_dialog.ADB_SAFE_KEY_DELAY_S) in vnc.events
    assert ("key", "return") in vnc.events


def test_save_file_two_stage_new_chooser_and_dismiss_save_changes_chaining(tmp_path):
    clock = FakeClock()
    prompt_save_changes = uidump.Snapshot({
        "backend": "A",
        "nonce": "sc1",
        "ticks": 100,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xsc2",
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 140, "top": 180, "right": 500, "bottom": 300},
            "structBounds": {"left": 140, "top": 180, "right": 500, "bottom": 300},
            "items": [
                {"index": 1, "type": "staticText", "text": 'Save changes to "Untitled"?', "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225}},
                {"index": 2, "type": "button", "text": "Save", "default": True, "enabled": True, "actionable": True, "rect": {"left": 410, "top": 260, "right": 485, "bottom": 282}},
                {"index": 3, "type": "button", "text": "Don't Save", "enabled": True, "actionable": True, "rect": {"left": 160, "top": 260, "right": 250, "bottom": 282}},
                {"index": 4, "type": "button", "text": "Cancel", "enabled": True, "actionable": True, "rect": {"left": 320, "top": 260, "right": 395, "bottom": 282}},
            ],
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })
    choose_new = uidump.Snapshot({
        "backend": "A",
        "nonce": "cn1",
        "ticks": 115,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": "0xcn",
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 150, "top": 180, "right": 490, "bottom": 300},
            "structBounds": {"left": 150, "top": 180, "right": 490, "bottom": 300},
            "items": [
                {"index": 1, "type": "staticText", "text": "Open existing file or choose New", "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225}},
                {"index": 2, "type": "button", "text": "New", "enabled": True, "actionable": True, "rect": {"left": 390, "top": 260, "right": 470, "bottom": 280}},
                {"index": 3, "type": "button", "text": "Cancel", "enabled": True, "actionable": True, "rect": {"left": 290, "top": 260, "right": 370, "bottom": 280}},
            ],
        }],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })
    snaps = [
        prompt_save_changes,
        _save_dialog_snap(edit_text="untitled", focused=True, nonce="sv1"),
        _save_dialog_snap(edit_text="untitled", focused=True, nonce="sv1"),
        _save_dialog_snap(edit_text="Saved.cwk", focused=True, nonce="sv2"),
        choose_new,
        _doc_snap("Desktop", nonce="d1"),
        _doc_snap("Desktop", nonce="d2"),
    ]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)
    res = file_dialog.dismiss_save_changes(
        driver,
        action="save",
        filename="Saved.cwk",
        allow_new_button=True,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Desktop"
    # Clicked Save on Save-Changes (447, 271), Save in Save dialog (436, 372), and New (430, 270).
    assert ("click", 447, 271) in vnc.events
    assert ("click", 436, 372) in vnc.events
    assert ("click", 430, 270) in vnc.events


# ---- Strict UiDriver-shaped regressions (PR #3553 review) ------------------


class StrictUiDriverFake:
    """Faithful PR-2a UiDriver shape: enforce_guards=True default, .vnc RuntimeError, guard_pipeline."""

    def __init__(
        self,
        snapshot_fn,
        *,
        vnc: FakeVnc | None = None,
        session=None,
        guard_pipeline: guards.GuardPipeline | None = None,
        log_fn=None,
        alive=None,
        artifacts_dir: Path | None = None,
    ) -> None:
        self._snapshot_fn = snapshot_fn
        self._vnc = vnc
        self.session = session
        self.guard_pipeline = guard_pipeline if guard_pipeline is not None else guards.default_pipeline()
        self._explicit_log_fn = log_fn
        self._explicit_alive = alive
        self.artifacts_dir = artifacts_dir
        self.driver_actions: list[tuple] = []
        self.snapshot_calls: list[bool] = []

    def _vnc_or_none(self):
        return self._vnc

    @property
    def vnc(self):
        if self._vnc is not None:
            return self._vnc
        raise RuntimeError("UiDriver has no VNC client configured")

    @property
    def _log_fn(self):
        return self._explicit_log_fn

    @property
    def alive(self):
        return self._explicit_alive

    def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = True) -> uidump.Snapshot:
        self.snapshot_calls.append(enforce_guards)
        snap = self._snapshot_fn(timeout=timeout)
        if enforce_guards:
            ctx = guards.GuardContext(
                step="snapshot",
                snapshot=snap,
                log_text=self._explicit_log_fn() if self._explicit_log_fn else None,
                artifacts_dir=self.artifacts_dir,
                session=self.session,
                vnc=self._vnc_or_none(),
            )
            self.guard_pipeline.enforce(ctx, capture_bundle=self.artifacts_dir is not None, bundle_dir=self.artifacts_dir)
        return snap

    def key(self, name: str) -> None:
        self.driver_actions.append(("driver.key", name))
        self.vnc.key(name)

    def type_text(self, text: str, *, delay: float = 0.0) -> None:
        self.driver_actions.append(("driver.type", text, delay))
        self.vnc.type_text(text, delay=delay)

    def click(self, x: int, y: int, *, settle: float = 0.2, snapshot: uidump.Snapshot | None = None) -> None:
        self.driver_actions.append(("driver.click", x, y))
        if snapshot is not None:
            uidump.sync_guest_geometry(self.vnc, snapshot)
        self.vnc.click(x, y, settle=settle)


def test_wait_for_dialog_and_dismissed_with_snapshot_only_strict_uidriver(tmp_path):
    clock = FakeClock()
    custom_guard_hits = 0

    def _custom_guard(ctx: guards.GuardContext):
        nonlocal custom_guard_hits
        custom_guard_hits += 1
        assert ctx.vnc is None
        return []

    snaps = [
        _open_dialog_snap(title="Open", open_enabled=True, nonce="o1"),
        _open_dialog_snap(title="Open", open_enabled=True, nonce="o2"),
        _doc_snap("Doc", nonce="d1"),
        _doc_snap("Doc", nonce="d2"),
    ]
    driver = StrictUiDriverFake(
        lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0],
        vnc=None,
        guard_pipeline=guards.GuardPipeline([_custom_guard]),
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        alive=lambda: True,
        artifacts_dir=tmp_path,
    )
    opened = file_dialog.wait_for_dialog(driver, mode="open", clock=clock, sleep=clock.sleep)
    assert opened.front_dialog().title == "Open"
    dismissed = file_dialog.wait_dialog_dismissed(
        driver, opened.front_dialog(), samples=2, clock=clock, sleep=clock.sleep
    )
    assert dismissed.front_window().title == "Doc"
    assert all(eg is False for eg in driver.snapshot_calls)
    assert custom_guard_hits >= 4


def test_open_file_prefers_driver_actions_and_passes_driver_to_trigger(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    snaps = [
        _open_dialog_snap(title="Open", open_enabled=True, with_edit=True, nonce="nav1"),
        _doc_snap("Notes", nonce="d1"),
        _doc_snap("Notes", nonce="d2"),
    ]
    triggers: list[object] = []
    driver = StrictUiDriverFake(
        lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0],
        vnc=vnc,
        artifacts_dir=tmp_path,
    )
    res = file_dialog.open_file(
        driver,
        "Notes",
        trigger=lambda d: triggers.append(d) or d.key("super-o"),
        confirm_by="return",
        target_title="Notes",
        select_settle=0.0,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Notes"
    assert triggers == [driver]
    assert ("driver.key", "super-o") in driver.driver_actions
    assert ("driver.type", "Notes", file_dialog.ADB_SAFE_KEY_DELAY_S) in driver.driver_actions
    assert ("driver.key", "return") in driver.driver_actions


def test_save_file_replace_closing_before_parent_save_dialog_and_rehandled_submodal(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    save_win = _save_dialog_snap(title="Save", edit_text="Report", focused=True, nonce="sv").raw["windows"][0]
    replace_win = _replace_dialog_snap(name="Report", nonce="rp").raw["windows"][0]
    replace_over_save = uidump.Snapshot({
        "backend": "A",
        "nonce": "rs1",
        "ticks": 150,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "windows": [replace_win, {**save_win, "index": 1, "active": False}],
        "dserrCode": {"status": "readable", "valueHex": "0000"},
    })
    snaps = [
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="s1"),
        _save_dialog_snap(title="Save", edit_text="Report", focused=True, nonce="s2"),
        replace_over_save,                                                          # Replace appears -> click Replace
        replace_over_save,                                                          # Replace still closing -> must not re-click or short-circuit!
        _save_dialog_snap(title="Save", edit_text="Report", focused=True, nonce="s3"),  # Replace closed BEFORE Save -> must not trip ModalAlertGuard!
        _doc_snap("Report", nonce="d1"),
        _doc_snap("Report", nonce="d2"),
    ]
    driver = StrictUiDriverFake(
        lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0],
        vnc=vnc,
        artifacts_dir=tmp_path,
    )
    res = file_dialog.save_file(
        driver,
        "Report",
        replace=True,
        target_title="Report",
        select_settle=0.0,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Report"
    # Replace button (430, 270) clicked exactly once, and no ModalAlertGuard trip.
    assert vnc.events.count(("click", 430, 270)) == 1


def test_navigate_in_dialog_dimmed_desktop_on_real_speedometer_fixture(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    real_snap = uidump.Snapshot(json.loads((FIXTURES_DIR / "uidump-speedometer-save-default.json").read_text()))
    driver = StrictUiDriverFake(
        lambda timeout=5.0: real_snap,
        vnc=vnc,
        artifacts_dir=tmp_path,
    )
    res = file_dialog.navigate_in_dialog(
        driver,
        (),
        desktop=True,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res is real_snap
    assert vnc.events == []
    assert driver.driver_actions == []


def test_click_item_defaults_to_adb_converged_settle():
    snap = _save_dialog_snap(edit_text="Report", focused=True, nonce="s1")
    dlg = file_dialog.is_file_dialog(snap, mode="save")
    save_btn = file_dialog.find_button(dlg, "Save", require_actionable=True)
    assert save_btn is not None
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snap, vnc=vnc)
    ctx = file_dialog._resolve_context(driver)
    pt = file_dialog._click_item(ctx, snap, dlg, save_btn)
    assert pt == save_btn.rect.center
    assert vnc.click_settles == [3.0]


def test_wait_dialog_dismissed_retries_snapshot_unavailable_and_captures_vnc_on_timeout(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    dlg_snap = _save_dialog_snap(edit_text="Report", focused=True, nonce="s1")
    dlg = file_dialog.is_file_dialog(dlg_snap, mode="save")
    snaps: list[object] = [
        uidump.SnapshotUnavailable("guest-read-refused"),
        uidump.SnapshotUnavailable("guest-read-refused"),
        _doc_snap("Report", nonce="d1"),
        _doc_snap("Report", nonce="d2"),
    ]

    def _next_snap(timeout: float = 5.0) -> uidump.Snapshot:
        del timeout
        item = snaps.pop(0) if snaps else _doc_snap("Report", nonce="d3")
        if isinstance(item, BaseException):
            raise item
        return item  # type: ignore[return-value]

    driver = StrictUiDriverFake(
        _next_snap,
        vnc=vnc,
        artifacts_dir=tmp_path,
    )
    res = file_dialog.wait_dialog_dismissed(
        driver,
        dlg,
        samples=2,
        timeout=5.0,
        poll=0.5,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "Report"
    assert not (tmp_path / "failure-bundles").exists()

    # Persistent SnapshotUnavailable fails closed and captures screenshot.png via driver's vnc
    # even when session (like SlotRunner) owns no .vnc attribute.
    class SessionWithoutVnc:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    clock2 = FakeClock()
    vnc2 = FakeVnc()
    driver2 = StrictUiDriverFake(
        lambda timeout=5.0: (_ for _ in ()).throw(uidump.SnapshotUnavailable("guest-read-refused")),
        vnc=vnc2,
        session=SessionWithoutVnc(),
        artifacts_dir=tmp_path,
    )
    with pytest.raises(file_dialog.FileDialogTimeoutError) as caught:
        file_dialog.wait_dialog_dismissed(
            driver2,
            dlg,
            timeout=1.5,
            poll=0.5,
            clock=clock2,
            sleep=clock2.sleep,
        )
    assert caught.value.bundle is not None
    assert (caught.value.bundle.bundle_dir / "screenshot.png").is_file()
    meta = json.loads(caught.value.bundle.bundle_json_path.read_text())
    assert meta["artifacts"]["screenshot"]["present"] is True
    assert "guest-read-refused" in meta["reason"]


@pytest.mark.parametrize("transient_exc", [
    uidump.SnapshotUnavailable("guest-read-refused"),
    TimeoutError("uidump timed out"),
])
def test_wait_dialog_dismissed_trips_dserr_on_poll1_during_transient_snapshot_error(
    tmp_path, transient_exc
):
    class SessionWithoutVnc:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n"

    clock = FakeClock()
    vnc = FakeVnc()
    dlg_snap = _save_dialog_snap(edit_text="Report", focused=True, nonce="s1")
    dlg = file_dialog.is_file_dialog(dlg_snap, mode="save")
    calls = 0

    def _failing_snap(timeout: float = 5.0) -> uidump.Snapshot:
        del timeout
        nonlocal calls
        calls += 1
        raise transient_exc

    driver = StrictUiDriverFake(
        _failing_snap,
        vnc=vnc,
        session=SessionWithoutVnc(),
        artifacts_dir=tmp_path,
    )
    with pytest.raises(guards.GuardTrippedError) as caught:
        file_dialog.wait_dialog_dismissed(
            driver,
            dlg,
            samples=2,
            timeout=20.0,
            poll=0.5,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert calls == 1
    assert clock.now == 0.0
    assert caught.value.bundle is not None
    assert (caught.value.bundle.bundle_dir / "screenshot.png").is_file()


def test_wait_dialog_dismissed_resets_streak_on_snapshot_unavailable(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    dlg_snap = _save_dialog_snap(edit_text="Report", focused=True, nonce="s1")
    dlg = file_dialog.is_file_dialog(dlg_snap, mode="save")
    snaps: list[object] = [
        _doc_snap("Report", nonce="d1"),
        uidump.SnapshotUnavailable("guest-read-refused"),
        _doc_snap("Report", nonce="d2"),
        _doc_snap("Report", nonce="d3"),
    ]
    calls = 0

    def _next_snap(timeout: float = 5.0) -> uidump.Snapshot:
        del timeout
        nonlocal calls
        calls += 1
        item = snaps.pop(0) if snaps else _doc_snap("Report", nonce="d4")
        if isinstance(item, BaseException):
            raise item
        return item  # type: ignore[return-value]

    driver = StrictUiDriverFake(
        _next_snap,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        artifacts_dir=tmp_path,
    )
    res = file_dialog.wait_dialog_dismissed(
        driver,
        dlg,
        samples=2,
        timeout=10.0,
        poll=0.25,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.nonce == "d3"
    assert calls == 4


def test_file_dialog_wait_for_snapshot_sites_forward_driver_vnc_to_bundle(tmp_path):
    class SessionWithoutVnc:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    # 1. navigate_in_dialog(desktop=True) -> file_dialog_desktop timeout captures screenshot.png
    clock1 = FakeClock()
    static_open = _open_dialog_snap(title="Open", open_enabled=True, desktop_enabled=True, nonce="o1")
    driver1 = StrictUiDriverFake(
        lambda timeout=5.0: static_open,
        vnc=FakeVnc(),
        session=SessionWithoutVnc(),
        artifacts_dir=tmp_path / "desktop",
    )
    with pytest.raises(waits.WaitTimeoutError) as c1:
        file_dialog.navigate_in_dialog(
            driver1, (), desktop=True, timeout=0.6, poll=0.2, clock=clock1, sleep=clock1.sleep
        )
    assert c1.value.bundle is not None
    assert (c1.value.bundle.bundle_dir / "screenshot.png").is_file()

    # 2. open_file -> file_dialog_open_button_enabled timeout captures screenshot.png
    clock2 = FakeClock()
    dimmed_open = _open_dialog_snap(title="Open", open_enabled=False, with_edit=True, nonce="o2")
    driver2 = StrictUiDriverFake(
        lambda timeout=5.0: dimmed_open,
        vnc=FakeVnc(),
        session=SessionWithoutVnc(),
        artifacts_dir=tmp_path / "open_btn",
    )
    with pytest.raises(waits.WaitTimeoutError) as c2:
        file_dialog.open_file(
            driver2, "Notes", confirm_by="click", select_settle=0.0, timeout=0.6, poll=0.2,
            clock=clock2, sleep=clock2.sleep,
        )
    assert c2.value.bundle is not None
    assert (c2.value.bundle.bundle_dir / "screenshot.png").is_file()

    # 3. save_file -> file_dialog_filename_readback timeout captures screenshot.png
    clock3 = FakeClock()
    stale_save = _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="s1")
    snaps3 = [stale_save, stale_save]
    driver3 = StrictUiDriverFake(
        lambda timeout=5.0: snaps3.pop(0) if len(snaps3) > 1 else stale_save,
        vnc=FakeVnc(),
        session=SessionWithoutVnc(),
        artifacts_dir=tmp_path / "readback",
    )
    with pytest.raises(waits.WaitTimeoutError) as c3:
        file_dialog.save_file(
            driver3, "Report", select_settle=0.0, timeout=0.6, poll=0.2,
            clock=clock3, sleep=clock3.sleep,
        )
    assert c3.value.bundle is not None
    assert (c3.value.bundle.bundle_dir / "screenshot.png").is_file()


def test_open_file_selection_text_desktop_climb_up_and_allow_submodal(tmp_path):
    clock = FakeClock()
    submodal_dlg = _save_dialog_snap(title="Choose Options", nonce="sub1")
    snaps = [
        _open_dialog_snap(title="Open", open_enabled=False, desktop_enabled=True, nonce="o1"),   # wait_for_dialog
        _open_dialog_snap(title="Open", open_enabled=False, desktop_enabled=True, nonce="o1"),   # navigate
        _open_dialog_snap(title="Open", open_enabled=False, desktop_enabled=False, nonce="o2"),  # after Desktop
        _open_dialog_snap(title="Open", open_enabled=False, desktop_enabled=False, nonce="o3"),  # after climb_up
        _open_dialog_snap(title="Open", open_enabled=True, desktop_enabled=True, nonce="o4"),    # after folder enter
        _open_dialog_snap(title="Open", open_enabled=True, desktop_enabled=True, nonce="o5"),    # after type selection
        submodal_dlg,                                                                            # expected follow-up modal
    ]
    vnc = FakeVnc()
    driver = FakeDriver(lambda timeout=5.0: snaps.pop(0) if len(snaps) > 1 else snaps[0], vnc=vnc)

    final = file_dialog.open_file(
        driver,
        "sample 30s.aiff",
        path=("Audion",),
        desktop=True,
        desktop_climb_up=2,
        selection_text="samp",
        allow_submodal=lambda _s, fd: fd.title == "Choose Options",
        select_settle=0.1,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert final.front_dialog().title == "Choose Options"
    assert [ev for ev in vnc.events if ev == ("key", "super-up")] == [("key", "super-up"), ("key", "super-up")]
    assert ("type", "samp", file_dialog.ADB_SAFE_KEY_DELAY_S) in vnc.events
    assert ("type", "sample 30s.aiff", file_dialog.ADB_SAFE_KEY_DELAY_S) not in vnc.events

    # An unmatched unexpected crash modal must STILL trip ModalAlertGuard immediately.
    err_modal = _save_dialog_snap(title="Application Error", nonce="err1")
    snaps_err = [
        _open_dialog_snap(title="Open", open_enabled=True, nonce="oe1"),
        err_modal,
    ]
    drv_err = FakeDriver(lambda timeout=5.0: snaps_err.pop(0) if len(snaps_err) > 1 else snaps_err[0], vnc=FakeVnc())
    with pytest.raises(guards.GuardTrippedError) as caught:
        file_dialog.open_file(
            drv_err,
            "sample 30s.aiff",
            allow_submodal=lambda _s, fd: fd.title == "Choose Options",
            select_settle=0.0,
            timeout=2.0,
            artifacts_dir=tmp_path / "err",
            clock=FakeClock(),
            sleep=lambda _s: None,
        )
    assert caught.value.primary.guard == "modal_alert"

    # Negative desktop_climb_up raises ValueError even when desktop=False and path=().
    with pytest.raises(ValueError, match="desktop_climb_up"):
        file_dialog.open_file(driver, "sample.aiff", desktop_climb_up=-1)
    with pytest.raises(ValueError, match="desktop_climb_up"):
        file_dialog.save_file(driver, "out.mp3", desktop_climb_up=-1)

    # save_file forwards desktop_climb_up=1 cleanly to navigate_in_dialog.
    save_snaps = [
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="sv1"),
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="sv1"),
        _save_dialog_snap(title="Save", edit_text="untitled", focused=True, nonce="sv2"),
        _save_dialog_snap(title="Save", edit_text="out.mp3", focused=True, nonce="sv3"),
        _doc_snap("out.mp3", nonce="svd1"),
        _doc_snap("out.mp3", nonce="svd2"),
    ]
    save_vnc = FakeVnc()
    save_drv = FakeDriver(lambda timeout=5.0: save_snaps.pop(0) if len(save_snaps) > 1 else save_snaps[0], vnc=save_vnc)
    file_dialog.save_file(
        save_drv,
        "out.mp3",
        desktop_climb_up=1,
        select_settle=0.0,
        target_title="out.mp3",
        artifacts_dir=tmp_path / "saveclimb",
        clock=FakeClock(),
        sleep=lambda _s: None,
    )
    assert ("key", "super-up") in save_vnc.events
