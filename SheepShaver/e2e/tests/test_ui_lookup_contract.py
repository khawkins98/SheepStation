"""Hold the Python and Rust UI lookups to the rules they share (#343).

``driver/lookup.rs`` reads the same cases. It also refuses things Python accepts, such as a
control whose state the engine could not determine; those cases live in the Rust tests.
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from sse2e import menus, uidump  # noqa: E402

CONTRACT = json.loads(
    (Path(__file__).with_name("fixtures") / "ui-lookup-contract-v1" / "cases.json").read_text()
)
REFUSALS = (menus.MenuSelectionError, AssertionError)


class _Mouse:
    """Accepts every gesture. The lookup is over before the first one matters."""

    def __getattr__(self, _name):
        return lambda *_args, **_kwargs: None


class _Chosen(Exception):
    pass


def _menu_row(snap, case) -> dict:
    def review(_png, _menu, item):
        raise _Chosen(item.index - 1)

    mouse = _Mouse()
    mouse.held_menu_review_select = lambda _x, _y, png, look, **_kwargs: look(png)
    args = {"allow_shortcut": False, "snapshot": snap, "vnc": mouse}
    try:
        if "submenu_item" in case:
            menus.select_submenu(None, case["menu"], case["item"], case["submenu_item"],
                                 parent_review=lambda *_args: (21, 73, 129, 84),
                                 submenu_review=review, **args)
        else:
            menus.select_menu(None, case["menu"], case["item"], review=review, **args)
    except _Chosen as chosen:
        return {"row": chosen.args[0]}
    raise AssertionError("no row was looked for")


def _popup_row(snap, case) -> dict:
    # A pop-up's text is the choice it shows.
    criteria = {"text": case["current"]} if "current" in case else {}
    _window, item = menus._find_popup_item(snap, **criteria)
    choice = menus._resolve_popup_choice(item.popup, case["choice"])
    assert choice.enabled
    return {"control": item.index, "row": choice.index - 1}


def _control(snap, case) -> dict:
    window = snap.front_window()
    assert snap.clickable(window)
    return {"control": uidump.find_item(window, text=case["text"], actionable=True).index}


@pytest.mark.parametrize("case", CONTRACT["cases"], ids=lambda c: c["name"])
def test_python_lookup_matches_contract(case, monkeypatch):
    monkeypatch.setattr(menus, "_capture_failure", lambda *_args, **_kwargs: None)
    snap = uidump.Snapshot(CONTRACT["snapshots"][case["snapshot"]])
    find = {"menu_item": _menu_row, "popup": _popup_row, "control": _control}[case["find"]]
    if case["expect"] is None:
        with pytest.raises(REFUSALS) as refused:
            find(snap, case)
        assert "no row was looked for" not in str(refused.value)
    else:
        assert find(snap, case) == case["expect"]


@pytest.mark.parametrize("case", CONTRACT["waits"], ids=lambda c: c["name"])
def test_python_waits_match_contract(case, monkeypatch):
    samples = list(case["samples"])
    if case["find"] == "window_present":
        snap = uidump.Snapshot(CONTRACT["snapshots"][samples[0]])
        assert uidump.window_ready(snap, title=case["title"], visible=True) is case["expect"]
        return

    def snapshot(_dump_dir, **_kwargs):
        name = samples.pop(0)
        if name is None:
            raise TimeoutError("unreadable")
        return uidump.Snapshot(CONTRACT["snapshots"][name])

    monkeypatch.setattr(uidump, "snapshot", snapshot)
    wait = lambda: uidump.wait_window_absent("", case["title"], alive=lambda: bool(samples), poll=0)
    if case["expect"]:
        wait()
    else:
        with pytest.raises(uidump.WindowAbsenceUnproven):
            wait()
