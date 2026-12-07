"""Offline unit tests for ``sse2e.app_ui`` and ``sse2e.menus.wait_for_menu_ready``."""
from __future__ import annotations

from typing import Any

import pytest

from sse2e import app_ui, guards, menus, modal_alert, uidump, waits


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


def _snap(
    windows: list[dict[str, Any]],
    *,
    menu_bar: dict[str, Any] | None = None,
    modal: bool = False,
    front_dialog: bool = False,
) -> uidump.Snapshot:
    return uidump.Snapshot(
        {
            "backend": "A",
            "nonce": "u1",
            "ticks": 100,
            "screen": {"width": 640, "height": 480, "depth": 32},
            "modalActive": modal,
            "frontWindowIsDialogRecord": front_dialog,
            "frontWindowIndex": 0,
            "windows": windows,
            "menuBar": menu_bar
            or {
                "height": 20,
                "lastRight": 200,
                "menus": [
                    {
                        "id": 1,
                        "title": "File",
                        "enabled": True,
                        "items": [{"index": 1, "text": "Open…", "enabled": True}],
                    },
                    {
                        "id": 2,
                        "title": "Tools",
                        "enabled": True,
                        "items": [{"index": 1, "text": "Encode", "enabled": True}],
                    },
                ],
                "submenus": [],
            },
            "dserrCode": {"status": "readable", "valueHex": "0000"},
        }
    )


def _win(title: str, *, is_dialog: bool = False, items: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    return {
        "index": 0,
        "title": title,
        "windowClass": "dialog" if is_dialog else "document",
        "isDialog": is_dialog,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 50, "top": 50, "right": 350, "bottom": 250},
        "structBounds": {"left": 50, "top": 50, "right": 350, "bottom": 250},
        "items": items or [],
    }


def _btn(index: int, text: str) -> dict[str, Any]:
    return {
        "index": index,
        "type": "button",
        "text": text,
        "enabled": True,
        "actionable": True,
        "rect": {"left": 200, "top": 200, "right": 280, "bottom": 222},
    }


class _ScriptedDriver:
    def __init__(self, snaps: list[uidump.Snapshot], *, clock: _FakeClock, artifacts_dir) -> None:
        self._snaps = list(snaps)
        self._clock = clock
        self._sleep = clock.sleep
        self.artifacts_dir = artifacts_dir
        self.session = None
        self.vnc = None
        self._dump_dir = artifacts_dir
        self.clicks: list[tuple[str, str]] = []
        self._log_text = "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    def _read_log(self) -> str:
        return self._log_text

    def _log_fn(self) -> str:
        return self._log_text

    def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = True) -> uidump.Snapshot:
        del timeout, enforce_guards
        item = self._snaps.pop(0) if len(self._snaps) > 1 else self._snaps[0]
        if isinstance(item, BaseException):
            raise item
        return item

    def click_item(self, win: uidump.Window, *, snap=None, settle: float = 0.2, **criteria):
        del snap, settle
        it = uidump.find_item(win, **criteria)
        self.clicks.append((win.title, it.text))
        return it.rect.center

    def wait_for(self, predicate, *, step: str = "wait", timeout: float = 10.0, poll: float = 0.25, guards_pipeline=None):
        deadline = self._clock() + timeout
        while self._clock() < deadline:
            snap = self.snapshot(enforce_guards=False)
            if guards_pipeline is not None:
                guards_pipeline.enforce(
                    guards.GuardContext(step=step, snapshot=snap, log_text=self._log_text),
                    capture_bundle=False,
                )
            res = predicate(snap)
            if res:
                return snap if res is True else res
            self._sleep(poll)
        raise waits.WaitTimeoutError(f"timeout {step}", step=step, timeout=timeout, attempts=1)


def test_find_item_opt_and_menus_ready_helpers(tmp_path):
    win = uidump.Window(_win("Main", items=[_btn(1, "OK")]))
    assert app_ui.find_item_opt(None, text="OK") is None
    assert app_ui.find_item_opt(win, text="Missing") is None
    assert app_ui.find_item_opt(win, text="OK") is not None

    finder_snap = _snap(
        [_win("Desktop")],
        menu_bar={"height": 20, "menus": [{"id": 1, "title": "File", "enabled": True}, {"id": 2, "title": "Special", "enabled": True}]},
    )
    assert not menus.menus_ready(finder_snap, menu_title="File", forbidden_menus=("Special",))
    assert not menus.menus_ready(finder_snap, menu_title="File", require_menus=("Tools",))

    clock = _FakeClock()
    ready_snap = _snap([_win("Main")])
    drv = _ScriptedDriver([finder_snap, ready_snap], clock=clock, artifacts_dir=tmp_path)
    got = menus.wait_for_menu_ready(
        drv, menu_title="Tools", item_text="Encode", forbidden_menus=("Special",), timeout=5.0
    )
    assert got is ready_snap


def test_dismiss_startup_dialogs_handles_known_modal_document_window_and_unexpected_modal(tmp_path):
    clock = _FakeClock()
    known_modal = _snap(
        [
            _win(
                "",
                is_dialog=True,
                items=[
                    _btn(1, "Cancel"),
                    {"index": 2, "type": "staticText", "text": "Internet MP3 links", "rect": {"left": 60, "top": 60, "right": 200, "bottom": 80}},
                ],
            )
        ],
        modal=True,
        front_dialog=True,
    )
    signup_doc = _snap([_win("eList Signup", is_dialog=False, items=[_btn(1, "Cancel")])])
    ready = _snap([_win("Control Window")])
    drv = _ScriptedDriver(
        [uidump.SnapshotUnavailable("transient"), known_modal, signup_doc, ready],
        clock=clock,
        artifacts_dir=tmp_path,
    )

    dismissed = app_ui.dismiss_startup_dialogs(
        drv,
        modal_rules=(modal_alert.KnownModal("inet", "Cancel", ("Internet MP3 links",)),),
        window_dismissers=[("eList Signup", "Cancel")],
        ready_predicate=lambda s: menus.menus_ready(s, menu_title="Tools", item_text="Encode"),
        quiet_seconds=0.5,
        timeout=10.0,
        poll=0.1,
    )
    assert dismissed == ["modal:inet->Cancel", "document:eList Signup->Cancel"]
    assert drv.clicks == [("", "Cancel"), ("eList Signup", "Cancel")]

    unknown_modal = _snap([_win("Alert", is_dialog=True, items=[_btn(1, "OK")])], modal=True, front_dialog=True)
    drv_bad = _ScriptedDriver([unknown_modal], clock=_FakeClock(), artifacts_dir=tmp_path)
    with pytest.raises(guards.GuardTrippedError) as caught:
        app_ui.dismiss_startup_dialogs(drv_bad, timeout=5.0, poll=0.1)
    assert caught.value.primary.guard == "modal_alert"


def test_wait_progress_complete_dispatches_modals_and_requires_settle_samples(tmp_path):
    clock = _FakeClock()
    prog = _snap([_win("Encoding Progress")])
    replace_dlg = _snap([_win("Replace", is_dialog=True, items=[_btn(1, "Replace")])], front_dialog=True)
    done = _snap([_win("Main")])
    drv = _ScriptedDriver([prog, replace_dlg, prog, done, done], clock=clock, artifacts_dir=tmp_path)

    got = app_ui.wait_progress_complete(
        drv,
        progress_title="Encoding Progress",
        done_predicate=lambda s: menus.menus_ready(s, menu_title="Tools", item_text="Encode"),
        expected_modals=((lambda _s, fd: fd.title == "Replace", "Replace"),),
        settle_samples=2,
        timeout=10.0,
        poll=0.1,
    )
    assert got is done
    assert drv.clicks == [("Replace", "Replace")]

    boom_modal = _snap([_win("", is_dialog=True, items=[_btn(1, "OK")])], modal=True, front_dialog=True)
    drv_boom = _ScriptedDriver([boom_modal], clock=_FakeClock(), artifacts_dir=tmp_path)
    with pytest.raises(guards.GuardTrippedError):
        app_ui.wait_progress_complete(
            drv_boom,
            done_predicate=lambda _s: True,
            timeout=5.0,
            poll=0.1,
        )
